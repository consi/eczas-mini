#!/usr/bin/env python3
"""Measure the device calibration of the ats-mini against tempus1/2.gum.gov.pl.

tempus1 and tempus2 give the official Polish time (GUM), the clock source of e-Czas.
Run this on the Linux computer that has the radio on USB, with gpsd and kernel PPS
(/dev/pps0 in gpsd DEVICES, see docs/chronyd). The radio must be LOCKED for the whole run.

Method. All values are measured with the clock of this computer (host time H). Each
comparison uses values from the same few seconds, thus the host clock cancels.
  1. PPS: gpsd reports the kernel time stamp H of each rising DCD edge and its UTC second k.
  2. NTP to tempus1 and tempus2, each every 16 s: offset UTC - H and round-trip delay.
  3. NTP to the radio over WiFi every 2 s (optional): offset radio - H and delay.
  4. For each tempus sample, a Theil-Sen line through the PPS edges of +/-30 s gives the
     edge phase at that moment. late = (H_edge + offset) - k is the time of the edge after
     the UTC second. It contains the device error and the USB latency.
  5. Only the samples with the 20 % lowest delays count ("lucky packets": queues only add
     delay). The result is their median, with a 95 % interval from a block bootstrap.
     A line late(delay) shows the asymmetry of the queues; its value at the lowest delay
     is a second estimate. The fixed asymmetry of the network path cannot be measured with
     these two servers (same path): its limit is half the lowest delay.
  6. USB latency: the host asks for the DCD notification each 1 ms, thus the latency is
     about 0..1 ms, mean 0.5 ms (--usb-latency-us). Device error = late - USB latency.
     New calibration = current calibration + device error. chronyd PPS offset = USB latency.
  7. Radio NTP - PPS (no tempus) gives the bias of the radio NTP server plus the USB latency.
  8. --extra servers (for example the NTP servers of the internet provider, with a shorter
     path) get the same analysis as a cross-check. They are not part of the tempus result.
  9. Consensus: with tempus and 2 or more other server groups (servers of one domain are one
     group, for example ptbtime1/2/3.ptb.de), the median over the groups gives a second result.
     The asymmetry of each path is different, thus the median removes much of it. An asymmetry
     that all paths share (the link of this computer) stays; its limit is half the lowest delay.
     --no-tempus collects only them, in a second run next to the main run; --analyze takes
     the CSV files of both runs.

Loop (--loop): each --every seconds, the samples since the last change (after --settle s) give
the device error. If it is larger than 2 times its 95 % half-width and 100 us, the script sends
the new calibration to the radio (serial command C<us> on --port, next to gpsd) and starts a new
segment. Else the segment grows and the estimate gets more precise. The radio firmware (0.6.1
and later) moves its clock at once when the calibration changes.

  sudo python3 tools/calibrate.py --cal -1203 --duration 7200 --radio-ntp 172.21.25.21 --csv cal.csv
  sudo python3 tools/calibrate.py --loop --cal -1203 --duration 14400 --csv loop.csv
  python3 tools/calibrate.py --analyze cal.csv extra.csv --cal -1203
Only the Python standard library.
"""
import argparse
import csv
import json
import os
import random
import socket
import statistics
import struct
import sys
import threading
import time

TEMPUS = ("tempus1.gum.gov.pl", "tempus2.gum.gov.pl")
NTP_DELTA = 2208988800  # seconds from 1900 to 1970


def now():
    return time.time_ns() / 1e9


def ntp_query(host, timeout=1.5, max_stratum=15):
    """One NTP exchange. Returns (host time of the middle, server - host offset, delay) or None.
    A reply with a stratum above max_stratum (the server is not synchronized well) gives None."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(timeout)
    try:
        t1 = now()
        s.sendto(b"\x23" + 47 * b"\0", (host, 123))
        d, _ = s.recvfrom(256)
        t4 = now()
    except OSError:
        return None
    finally:
        s.close()
    if len(d) < 48 or d[1] == 0 or d[1] > max_stratum:  # stratum 0: kiss-o'-death (RATE, INIT)
        return None
    ts = lambda o: struct.unpack("!I", d[o:o + 4])[0] - NTP_DELTA + struct.unpack("!I", d[o + 4:o + 8])[0] / 2 ** 32
    t2, t3 = ts(32), ts(40)
    return ((t1 + t4) / 2, ((t2 - t1) + (t3 - t4)) / 2, (t4 - t1) - (t3 - t2))


class Sink:
    """The samples in memory and, line by line, in the CSV file (flushed at once)."""

    def __init__(self, path):
        self.rows = []
        self.lock = threading.Lock()
        self.f = open(path, "a", newline="") if path else None
        self.w = csv.writer(self.f) if self.f else None

    def append(self, row):
        with self.lock:
            self.rows.append(row)
            if self.w:
                self.w.writerow(row)
                self.f.flush()

    def snapshot(self):
        with self.lock:
            return list(self.rows)


def collect(args, out, loop=None):
    """Collect PPS edges and NTP samples for args.duration seconds into `out` (a Sink).
    `loop` is called each minute with the sink, in the main thread."""
    stop = time.monotonic() + args.duration
    lock = threading.Lock()

    def pps_reader():
        # gpsd restarts when the radio comes back on USB: then connect again.
        s, buf = None, b""
        while time.monotonic() < stop:
            if s is None:
                try:
                    s = socket.create_connection(("127.0.0.1", 2947), timeout=2)
                    s.sendall(b'?WATCH={"enable":true,"json":true,"pps":true};\n')
                    buf = b""
                except OSError:
                    s = None
                    time.sleep(2)
                    continue
            try:
                chunk = s.recv(65536)
            except socket.timeout:
                continue
            except OSError:
                chunk = b""
            if not chunk:  # gpsd closed the connection
                s.close()
                s = None
                time.sleep(2)
                continue
            buf += chunk
            *lines, buf = buf.split(b"\n")
            for ln in lines:
                if b'"PPS"' not in ln:
                    continue
                d = json.loads(ln)
                if d.get("device") != args.pps_device:
                    continue
                out.append(("pps", d["clock_sec"] + d["clock_nsec"] / 1e9, d["real_sec"], 0.0))

    def ntp_poller():
        t0 = time.monotonic()
        n = 0
        while time.monotonic() < stop:
            # Each tempus server every 16 s, 8 s apart. The radio every 2 s.
            # The extra servers use the other slots: each of up to 6 extras every 16 s.
            slot = n % 8
            hosts = []
            if args.radio_ntp:
                hosts.append(("radio", args.radio_ntp))
            if slot == 0 and not args.no_tempus:
                hosts.append(("tempus1", TEMPUS[0]))
            elif slot == 4 and not args.no_tempus:
                hosts.append(("tempus2", TEMPUS[1]))
            free = [1, 2, 3, 5, 6, 7]
            for i, h in enumerate(args.extra):
                if slot == free[i % len(free)]:
                    hosts.append((h, h))
            for name, h in hosts:
                r = ntp_query(h, max_stratum=args.max_stratum if name in args.extra else 15)
                if r:
                    out.append((name,) + r)
            n += 1
            time.sleep(max(0.0, t0 + 2 * n - time.monotonic()))

    threads = [threading.Thread(target=pps_reader, daemon=True), threading.Thread(target=ntp_poller, daemon=True)]
    for t in threads:
        t.start()
    while time.monotonic() < stop:
        time.sleep(60)
        rows = out.snapshot()
        c = {k: sum(1 for r in rows if r[0] == k) for k in ("pps", "tempus1", "tempus2", "radio", *args.extra)}
        left = stop - time.monotonic()
        print(f"  {left / 60:5.1f} min left: " + ", ".join(f"{k} {v}" for k, v in c.items()), flush=True)
        if loop:
            loop(out)
    for t in threads:
        t.join(timeout=5)


def theil_sen(xs, ys):
    """Robust line: median of the pairwise slopes, then the median intercept."""
    slopes = [(ys[j] - ys[i]) / (xs[j] - xs[i]) for i in range(len(xs)) for j in range(i + 1, len(xs)) if xs[j] != xs[i]]
    b = statistics.median(slopes)
    a = statistics.median([y - b * x for x, y in zip(xs, ys)])
    return a, b


def edge_phase(edges, t, half=30.0):
    """Phase (H_edge - k) of the PPS edges at host time t, from a Theil-Sen line of +/- half s."""
    near = [(h, h - k) for h, k in edges if abs(h - t) <= half]
    if len(near) < half:  # need most of the edges
        return None
    x0 = near[0][0]
    a, b = theil_sen([h - x0 for h, _ in near], [p for _, p in near])
    return a + b * (t - x0)


def bootstrap_ci(times, vals, block=600.0, n=2000, seed=1):
    """95 % interval of the median, with blocks of `block` s (the samples of a block move together)."""
    blocks = {}
    for t, v in zip(times, vals):
        blocks.setdefault(int(t // block), []).append(v)
    groups = list(blocks.values())
    rnd = random.Random(seed)
    meds = []
    for _ in range(n):
        pick = [v for _ in groups for v in rnd.choice(groups)]
        meds.append(statistics.median(pick))
    meds.sort()
    return meds[int(0.025 * n)], meds[int(0.975 * n)]


def send_cal(port, us):
    """Send C<us> to the radio. The leading line end makes sure that the command starts a line."""
    fd = os.open(port, os.O_WRONLY | os.O_NOCTTY | os.O_NONBLOCK)
    try:
        os.write(fd, b"\nC%d\n" % us)
    finally:
        os.close(fd)


def segment_late(rows, since, lucky_ms, names):
    """PPS lateness vs UTC from the samples after host time `since`, per server name.
    A sample counts if its delay is within lucky_ms of the lowest delay of that server."""
    edges = sorted((h, k) for n, h, k, _ in rows if n == "pps" and h >= since)
    out = {}
    for name in names:
        all_d = [d for n, _, _, d in rows if n == name]
        if not all_d:
            continue
        limit = min(all_d) + lucky_ms / 1e3
        vals = []
        for n, t, off, dly in rows:
            if n == name and t >= since + 30 and dly <= limit:
                ph = edge_phase(edges, t)
                if ph is not None:
                    vals.append((t, ph + off))
        out[name] = vals
    return out


class Loop:
    def __init__(self, args):
        self.args = args
        self.cal = args.cal
        self.since = now() + args.settle
        self.last_check = 0.0

    def __call__(self, sink):
        a = self.args
        if now() - self.last_check < a.every or now() < self.since + a.every:
            return
        self.last_check = now()
        rows = sink.snapshot()
        seg = segment_late(rows, self.since, a.lucky_ms, ("tempus1", "tempus2", *a.extra))
        tv = [(t, v) for k in ("tempus1", "tempus2") for t, v in seg.get(k, [])]
        if len(tv) < 10:
            print(f"  loop: {len(tv)} tempus samples in the segment, waiting", flush=True)
            return
        late = statistics.median(v for _, v in tv)
        lo, hi = bootstrap_ci([t for t, _ in tv], [v for _, v in tv], block=120.0, n=1000)
        half = (hi - lo) / 2
        dev = late - a.usb_latency_us / 1e6
        cross = ", ".join(f"{k} {statistics.median(v for _, v in seg[k]) * 1e6 - late * 1e6:+.0f} us"
                          for k in a.extra if seg.get(k))
        mins = (now() - self.since) / 60
        print(f"  loop: cal {self.cal} us, segment {mins:.0f} min, {len(tv)} tempus samples: "
              f"PPS late {late * 1e6:+.0f} us +/- {half * 1e6:.0f}, device {dev * 1e6:+.0f} us"
              + (f"; cross-check vs tempus: {cross}" if cross else ""), flush=True)
        if abs(dev) > max(2 * half, 100e-6):
            new = int(round((self.cal + dev * 1e6) / 10.0)) * 10
            send_cal(a.port, new)
            sink.append(("cal", now(), float(new), float(self.cal)))
            print(f"  loop: cal {self.cal} -> {new} us", flush=True)
            self.cal = new
            self.since = now() + a.settle


def group_of(name):
    """Path group of a server: tempus1/2 are GUM, a host name gives its domain, an IP itself."""
    if name in ("tempus1", "tempus2"):
        return "gum.gov.pl"
    parts = name.split(".")
    if all(x.isdigit() for x in parts):
        return name
    return ".".join(parts[-3:]) if parts[-1] == "pl" and parts[-2] in ("gov", "com") else ".".join(parts[-2:])


def analyze(rows, args):
    edges = sorted((h, k) for name, h, k, _ in rows if name == "pps")
    if len(edges) < 100:
        sys.exit(f"only {len(edges)} PPS edges: is the radio locked, and is {args.pps_device} in gpsd DEVICES?")
    print(f"\nPPS edges: {len(edges)}, from {time.strftime('%H:%M', time.localtime(edges[0][0]))} "
          f"to {time.strftime('%H:%M', time.localtime(edges[-1][0]))}")
    gaps = [b[0] - a[0] for a, b in zip(edges, edges[1:]) if b[1] - a[1] == 1]
    print(f"PPS interval jitter (host): std {statistics.pstdev(gaps) * 1e6:.0f} us")

    results = {}
    lucky_by = {}
    extras = sorted({r[0] for r in rows} - {"pps", "radio", "cal", "tempus1", "tempus2"})
    for name in ("tempus1", "tempus2", *extras):
        if name in extras and name == extras[0]:
            print("cross-check servers (not in the result):")
        samples = [(t, off, dly) for n, t, off, dly in rows if n == name]
        late = []
        for t, off, dly in samples:
            ph = edge_phase(edges, t)
            if ph is not None:
                late.append((t, ph + off, dly))  # (H_edge + UTC-H) - k = edge time after the UTC second
        if len(late) < 20:
            print(f"{name}: only {len(late)} usable samples")
            continue
        dmin = min(d for _, _, d in late)
        q20 = sorted(d for _, _, d in late)[len(late) // 5]
        lucky = [(t, l, d) for t, l, d in late if d <= q20]
        lucky_by[name] = lucky
        med = statistics.median(l for _, l, _ in lucky)
        lo, hi = bootstrap_ci([t for t, _, _ in lucky], [l for _, l, _ in lucky])
        a, b = theil_sen([d for _, _, d in late], [l for _, l, _ in late])
        at_min = a + b * dmin
        results[name] = (med, lo, hi, at_min, dmin, len(lucky), len(late))
        print(f"{name}: {len(late)} samples, lowest delay {dmin * 1e3:.2f} ms, kept {len(lucky)} (delay <= {q20 * 1e3:.2f} ms)")
        print(f"   PPS late vs UTC: median {med * 1e6:+.0f} us, 95 % [{lo * 1e6:+.0f}, {hi * 1e6:+.0f}] us; "
              f"wedge line at the lowest delay {at_min * 1e6:+.0f} us (slope {b:+.3f})")

    tempus = {k: v for k, v in results.items() if k in ("tempus1", "tempus2")}
    if not tempus:
        sys.exit("no tempus results")
    if len(tempus) == 2:
        d12 = tempus["tempus1"][0] - tempus["tempus2"][0]
        print(f"tempus1 - tempus2: {d12 * 1e6:+.0f} us")
    # The result: tempus only. The median of the two server results.
    allmed = statistics.median([r[0] for r in tempus.values()])
    lo = min(r[1] for r in tempus.values())
    hi = max(r[2] for r in tempus.values())
    path = min(r[4] for r in tempus.values()) / 2
    # Frequency: the trend of the PPS lateness over the run is the frequency error that the
    # drift fit of the radio leaves. Positive: the radio clock is slow (its edges come later and
    # later), thus its ppm is too small by the trend: true ppm = ppm + trend.
    trend = [(t, l) for name in ("tempus1", "tempus2") for t, l, d in lucky_by.get(name, [])]
    freq = None
    if len(trend) >= 20 and trend[-1][0] - trend[0][0] > 1800:
        trend.sort()
        step = max(1, len(trend) // 300)  # Theil-Sen is O(n^2): at most about 300 points
        _, slope = theil_sen([t - trend[0][0] for t, _ in trend[::step]], [l for _, l in trend[::step]])
        freq = slope
    for name in extras:
        if name in results:
            print(f"cross-check {name} - tempus: {(results[name][0] - allmed) * 1e6:+.0f} us "
                  f"(its path limit +/- {results[name][4] / 2 * 1e3:.1f} ms)")

    radio = [(t, off, dly) for n, t, off, dly in rows if n == "radio"]
    if radio:
        diffs = []
        for t, off, dly in radio:
            ph = edge_phase(edges, t)
            if ph is not None:
                diffs.append((ph + off, dly))  # (H_edge + radio-H) - k: radio NTP time of the PPS edge
        if diffs:
            q20 = sorted(d for _, d in diffs)[len(diffs) // 5]
            m = statistics.median(v for v, d in diffs if d <= q20)
            print(f"radio NTP vs PPS: {len(diffs)} samples, lowest delay {min(d for _, d in diffs) * 1e3:.2f} ms, "
                  f"median of lucky {m * 1e6:+.0f} us (= radio NTP bias + USB latency)")

    usb = args.usb_latency_us / 1e6
    dev = allmed - usb
    print("\n===== result =====")
    print(f"PPS late vs UTC: {allmed * 1e6:+.0f} us (95 % statistical [{lo * 1e6:+.0f}, {hi * 1e6:+.0f}] us)")
    print(f"limit from the network path asymmetry (not measurable here): +/- {path * 1e3:.1f} ms")
    print(f"USB latency (model): {usb * 1e6:.0f} us  ->  device late by {dev * 1e6:+.0f} us")
    if args.cal is not None:
        new = args.cal + dev * 1e6
        print(f"device calibration: {args.cal} us -> {int(round(new / 10.0)) * 10} us   (serial command C<us>)")

    # Consensus over the path groups: the median of the group medians and of the group wedge values.
    groups = {}
    for name, r in results.items():
        groups.setdefault(group_of(name), []).append(r)
    if len(groups) >= 3:
        g_med = {g: statistics.median(r[0] for r in v) for g, v in groups.items()}
        g_wedge = {g: statistics.median(r[3] for r in v) for g, v in groups.items()}
        c_med = statistics.median(g_med.values())
        c_wedge = statistics.median(g_wedge.values())
        c = (c_med + c_wedge) / 2
        shared = min(r[4] for r in results.values()) / 2
        print(f"\n===== consensus of {len(groups)} path groups =====")
        for g in sorted(g_med, key=g_med.get):
            print(f"   {g:22s} median {g_med[g] * 1e6:+7.0f} us, wedge {g_wedge[g] * 1e6:+7.0f} us")
        print(f"PPS late vs UTC: median {c_med * 1e6:+.0f} us, wedge {c_wedge * 1e6:+.0f} us -> {c * 1e6:+.0f} us")
        print(f"limit from an asymmetry that all paths share (link of this computer): +/- {shared * 1e3:.1f} ms")
        cdev = c - usb
        print(f"device late by {cdev * 1e6:+.0f} us (consensus) against {dev * 1e6:+.0f} us (tempus)")
        if args.cal is not None:
            new = args.cal + cdev * 1e6
            print(f"device calibration (consensus): {args.cal} us -> {int(round(new / 10.0)) * 10} us")
    print(f"chronyd: PPS refclock offset {usb:.4f} (after the new calibration)")
    if freq is not None:
        span = (trend[-1][0] - trend[0][0]) / 3600
        print(f"frequency: the PPS lateness changes by {freq * 1e9:+.1f} ns/s ({freq * 1e9:+.1f} ppb) over {span:.1f} h. "
              f"The radio clock runs {'slow' if freq > 0 else 'fast'} by {abs(freq) * 1e6:.4f} ppm against tempus.")
        if abs(freq) > 0.05e-6:
            print(f"   crystal drift: status ppm= plus {freq * 1e6:+.3f} ppm (serial command D<ppm>); "
                  f"the radio fit corrects this while locked, D matters for holdover")
        else:
            print("   the drift fit of the radio is good (less than 0.05 ppm): no D change necessary")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--duration", type=float, default=7200, help="seconds (default 7200)")
    ap.add_argument("--radio-ntp", help="IP of the radio NTP server (optional cross-check)")
    ap.add_argument("--pps-device", default="/dev/pps0", help="gpsd device with the kernel PPS")
    ap.add_argument("--cal", type=int, help="current device calibration in us (status line cal=)")
    ap.add_argument("--usb-latency-us", type=float, default=500.0)
    ap.add_argument("--loop", action="store_true", help="correct the calibration during the run (needs --cal)")
    ap.add_argument("--every", type=float, default=300, help="loop: seconds between checks (default 300)")
    ap.add_argument("--settle", type=float, default=60, help="loop: seconds to skip after a change (default 60)")
    ap.add_argument("--lucky-ms", type=float, default=1.0, help="loop: keep samples within this of the lowest delay")
    ap.add_argument("--port", default="/dev/gps0", help="loop: serial port of the radio")
    ap.add_argument("--extra", default="", help="comma-separated NTP servers for a cross-check (not in the result)")
    ap.add_argument("--max-stratum", type=int, default=15,
                    help="--extra servers: ignore replies with a higher stratum (1: only reference clocks)")
    ap.add_argument("--no-tempus", action="store_true", help="do not ask tempus (a second run next to the main run)")
    ap.add_argument("--csv", help="save the raw samples to this file")
    ap.add_argument("--analyze", metavar="CSV", nargs="+", help="analyze saved files, no measurement")
    args = ap.parse_args()
    args.extra = [h for h in args.extra.split(",") if h]
    if len(args.extra) > 6:
        sys.exit("at most 6 --extra servers")

    if args.loop and args.cal is None:
        sys.exit("--loop needs --cal (the current device calibration)")
    if args.analyze:
        rows = []
        for path in args.analyze:
            with open(path) as f:
                rows += [(r[0], float(r[1]), float(r[2]), float(r[3])) for r in csv.reader(f) if len(r) == 4]
        # After a calibration change ("cal" row), only the samples of the last segment count.
        changes = [r[1] for r in rows if r[0] == "cal"]
        if changes:
            start = max(changes) + args.settle
            args.cal = int([r for r in rows if r[0] == "cal" and r[1] == max(changes)][0][2])
            rows = [r for r in rows if r[1] >= start]
            print(f"last calibration change at {time.strftime('%H:%M', time.localtime(max(changes)))}: "
                  f"cal {args.cal} us, analysis of the samples after it")
        # Two runs both record the PPS edges: keep each second once.
        seen = set()
        rows = [r for r in rows if r[0] != "pps" or (r[2] not in seen and not seen.add(r[2]))]
    else:
        sink = Sink(args.csv)
        print(f"measuring for {args.duration / 60:.0f} min ..." + (f" (samples in {args.csv})" if args.csv else ""), flush=True)
        loop = Loop(args) if args.loop else None
        collect(args, sink, loop)
        rows = sink.snapshot()
        if loop:
            # The final analysis uses the last segment (the current calibration). If the loop changed
            # the calibration less than 20 minutes before the end, that segment is too short:
            # then analyze the segment before the change, with its calibration.
            changes = sorted(r for r in rows if r[0] == "cal")
            if changes and now() - changes[-1][1] < 1200:
                start = changes[-2][1] + args.settle if len(changes) > 1 else 0.0
                args.cal = int(changes[-1][3])
                print(f"the last change is less than 20 min old: analysis of the segment before it (cal {args.cal} us)")
                rows = [r for r in rows if r[0] != "cal" and start <= r[1] < changes[-1][1]]
            else:
                rows = [r for r in rows if r[0] == "cal" or r[1] >= loop.since]
                args.cal = loop.cal
    analyze(rows, args)


if __name__ == "__main__":
    sys.exit(main())
