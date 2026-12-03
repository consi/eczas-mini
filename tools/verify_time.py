#!/usr/bin/env python3
"""On-air verification of eczas-mini against the GUM NTP servers
(tempus1.gum.gov.pl / tempus2.gum.gov.pl - the same official Polish time that
e-Czas broadcasts).

Measures, without trusting the host clock:
  * host <-> tempus offset (best-RTT of several NTP exchanges, refreshed)
  * NMEA sentence arrival delay vs its timestamp
  * PPS (DCD) edge phase vs UTC: mean/std/min/max
  * optionally the radio's own NTP server vs tempus (--radio-ntp IP)

Usage: sudo python3 tools/verify_time.py [--port /dev/ttyACM0] [--duration 120]
                                         [--radio-ntp 192.168.1.50]
Stdlib only.
"""

import argparse
import calendar
import fcntl
import os
import re
import socket
import statistics
import struct
import sys
import termios
import threading
import time

TIOCMGET = 0x5415
TIOCM_CD = 0x040

NTP_PACKET = b"\x23" + 47 * b"\0"


def ntp_query(host, timeout=2.0):
    """One NTP exchange. Returns (offset_s, delay_s): utc = host_time + offset."""
    addr = (socket.gethostbyname(host), 123)
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(timeout)
    t1 = time.time()
    try:
        s.sendto(NTP_PACKET, addr)
        data, _ = s.recvfrom(48)
        t4 = time.time()
    finally:
        s.close()
    if len(data) < 48:
        raise RuntimeError("short NTP reply")
    def ts(off):
        sec, frac = struct.unpack("!II", data[off:off + 8])
        return sec - 2208988800 + frac / 2**32
    t2, t3 = ts(32), ts(40)
    return ((t2 - t1) + (t3 - t4)) / 2, (t4 - t1) - (t3 - t2)


def best_offset(host, tries=8, timeout=2.0, pause=0.05):
    """The exchange with the shortest round trip out of `tries`: (offset_s, delay_s)."""
    best = None
    for _ in range(tries):
        try:
            off, delay = ntp_query(host, timeout)
        except (OSError, RuntimeError):
            continue
        if best is None or delay < best[1]:
            best = (off, delay)
        time.sleep(pause)
    if best is None:
        raise RuntimeError(f"no NTP reply from {host}")
    return best


class TempusRef:
    """Host-clock -> UTC mapping from tempus1/2, refreshed periodically."""

    def __init__(self):
        self.offset = None
        self.src = ""

    def refresh(self):
        errs = []
        for host in ("tempus1.gum.gov.pl", "tempus2.gum.gov.pl"):
            try:
                self.offset = best_offset(host)[0]
                self.src = host
                return
            except RuntimeError as e:
                errs.append(str(e))
        raise RuntimeError("; ".join(errs))

    def start_background(self, period=15.0):
        """Keep the offset fresh from a thread: the DCD poll loop must not block
        (a blocked loop misses 100 ms PPS pulses)."""
        def run():
            while True:
                time.sleep(period)
                try:
                    self.refresh()
                except RuntimeError:
                    pass
        threading.Thread(target=run, daemon=True).start()

    def utc(self, host_time=None):
        if host_time is None:
            host_time = time.time()
        return host_time + self.offset


def open_port(path):
    fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    attrs = termios.tcgetattr(fd)
    attrs[4] = attrs[5] = termios.B115200  # nominal; USB CDC ignores it
    attrs[3] = 0                           # raw-ish: no echo/canonical
    attrs[1] = 0
    termios.tcsetattr(fd, termios.TCSANOW, attrs)
    return fd


def dcd(fd):
    return bool(struct.unpack("I", fcntl.ioctl(fd, TIOCMGET, struct.pack("I", 0)))[0] & TIOCM_CD)


def parse_rmc(line):
    """$GNRMC,hhmmss.ss,A,...,ddmmyy,... -> epoch or None."""
    f = line.split(",")
    if len(f) < 10 or not f[1] or not f[9]:
        return None
    if f[2] != "A":
        return None
    try:
        hh, mm, ss = int(f[1][0:2]), int(f[1][2:4]), int(f[1][4:6])
        dd, mo, yy = int(f[9][0:2]), int(f[9][2:4]), int(f[9][4:6])
        return calendar.timegm((2000 + yy, mo, dd, hh, mm, ss, 0, 0, 0))
    except (ValueError, IndexError):
        return None


def ntp_compare(ref, ip, rounds=3):
    """Radio NTP vs tempus. WiFi adds asymmetric delay, so each round keeps the
    exchange with the shortest round trip; both offsets are relative to the host
    clock, so their difference is radio minus tempus."""
    diffs = []
    stamps = []
    for _ in range(rounds):
        try:
            ref.refresh()
            try:
                best = best_offset(ip, tries=12, timeout=1.0, pause=0.2)
            except RuntimeError:
                print(f"radio NTP: no reply from {ip}")
                return 1
            d = (best[0] - ref.offset) * 1000
            diffs.append(d)
            stamps.append(time.monotonic())
            print(f"radio NTP vs tempus: {d:+.2f} ms (best rtt {best[1] * 1000:.1f} ms, +/- half of it)")
        except RuntimeError as e:
            print(f"radio NTP: {e}")
    if diffs:
        print(f"radio NTP vs tempus, median of {len(diffs)}: {statistics.median(diffs):+.2f} ms")
    if len(diffs) >= 6 and stamps[-1] - stamps[0] >= 60:
        # least-squares slope: ms per second = 1000 ppm
        n = len(diffs)
        mx, my = sum(stamps) / n, sum(diffs) / n
        slope = sum((x - mx) * (y - my) for x, y in zip(stamps, diffs)) / sum((x - mx) ** 2 for x in stamps)
        print(f"drift while coasting: {slope * 1000:+.1f} ppm (radio clock {'fast' if slope > 0 else 'slow'}). "
              f"If no frames arrived meanwhile, lower the radio's ppm by this much: "
              f"--set-drift (current ppm from the status line) - ({slope * 1000:+.1f})")
    return 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="/dev/ttyACM0")
    ap.add_argument("--duration", type=float, default=120)
    ap.add_argument("--radio-ntp", help="IP of the radio's NTP server")
    ap.add_argument("--set-cal", type=int, metavar="US",
                    help="set the radio's device calibration (microseconds) over serial and exit")
    ap.add_argument("--set-locator", metavar="LOC",
                    help="set the radio's Maidenhead locator (e.g. JN99MT) over serial and exit")
    ap.add_argument("--set-drift", type=float, metavar="PPM",
                    help="set the radio's crystal drift (ppm) over serial and exit")
    ap.add_argument("--ntp-only", action="store_true",
                    help="skip the serial port: compare only the radio's NTP server (radio on battery, on WiFi)")
    args = ap.parse_args()

    if args.set_cal is not None or args.set_drift is not None or args.set_locator:
        fd = open_port(args.port)
        if args.set_cal is not None:
            os.write(fd, b"C%d\n" % args.set_cal)
        elif args.set_locator:
            os.write(fd, b"L%s\n" % args.set_locator.encode("ascii"))
        else:
            os.write(fd, b"D%.2f\n" % args.set_drift)
        time.sleep(0.6)
        try:
            print(os.read(fd, 4096).decode("ascii", "replace").strip().splitlines()[-1])
        except (BlockingIOError, IndexError):
            print("no reply")
        os.close(fd)
        return 0

    ref = TempusRef()
    ref.refresh()
    ref.start_background()
    print(f"host vs {ref.src}: {ref.offset * 1000:+.2f} ms "
          f"(host clock is {'ahead' if ref.offset < 0 else 'behind'})")

    if args.ntp_only:
        if not args.radio_ntp:
            sys.exit("--ntp-only needs --radio-ntp IP")
        return ntp_compare(ref, args.radio_ntp, rounds=max(3, int(args.duration / 10)))

    fd = open_port(args.port)
    # drop whatever queued up in the tty before we started timing
    t_flush = time.monotonic() + 1.5
    while time.monotonic() < t_flush:
        try:
            os.read(fd, 4096)
        except BlockingIOError:
            time.sleep(0.01)
    print(f"listening on {args.port} for {args.duration:.0f} s ...")

    line = bytearray()
    prev_dcd = dcd(fd)
    edges = []        # utc of DCD rising edges
    nmea = []         # (sentence epoch, arrival utc)
    t_end = time.monotonic() + args.duration
    last_stat = 0.0

    while time.monotonic() < t_end:
        # DCD edge poll (~100 us)
        d = dcd(fd)
        now = time.time()
        if d and not prev_dcd:
            edges.append(ref.utc(now))
        prev_dcd = d

        try:
            chunk = os.read(fd, 256)
        except BlockingIOError:
            chunk = b""
        arr = time.time()
        for b in chunk:
            if b == 0x0A:
                try:
                    text = line.decode("ascii", "replace").strip()
                except Exception:
                    text = ""
                line.clear()
                if text.startswith("$GNRMC"):
                    ep = parse_rmc(text)
                    if ep is not None:
                        nmea.append((ep, ref.utc(arr)))
            elif b != 0x0D:
                line.append(b)
        if not chunk:
            time.sleep(0.0001)

        if time.monotonic() - last_stat > 15:
            last_stat = time.monotonic()
            print(f"  ... {len(edges)} PPS edges, {len(nmea)} RMC sentences "
                  f"(ref {ref.src} {ref.offset * 1000:+.2f} ms)")

    # ask the radio for its status line (state, current tau)
    status = ""
    try:
        os.write(fd, b"s")
        t_s = time.monotonic() + 1.5
        buf = b""
        while time.monotonic() < t_s:
            try:
                buf += os.read(fd, 4096)
            except BlockingIOError:
                time.sleep(0.01)
        for ln in buf.decode("ascii", "replace").splitlines():
            if ln.startswith("# state"):
                status = ln
    except OSError:
        pass
    os.close(fd)

    print("\n===== results =====")
    if status:
        print(status)
    if nmea:
        delays = [(arr - ep) * 1000 for ep, arr in nmea]  # ms after the second
        print(f"NMEA: {len(nmea)} sentences, arrival after the UTC second: "
              f"median {statistics.median(delays):.1f} ms, "
              f"mean {statistics.fmean(delays):.1f} ms, "
              f"std {statistics.pstdev(delays):.1f} ms, "
              f"min {min(delays):.1f}, max {max(delays):.1f}")
    else:
        print("NMEA: no valid RMC sentences received (radio not locked?)")

    if edges:
        phases = [((e % 1.0) * 1e6) for e in edges]  # us within the second
        # cluster around the circular mean (phase can wrap around 0/1 s)
        base = statistics.fmean(phases)
        adj = [p - 1e6 if p - base > 5e5 else p + 1e6 if base - p > 5e5 else p for p in phases]
        if statistics.fmean(adj) > 5e5:   # just before the second: show as negative
            adj = [p - 1e6 for p in adj]
        print(f"PPS (DCD): {len(edges)} edges, phase vs UTC: "
              f"mean {statistics.fmean(adj):.0f} us, "
              f"std {statistics.pstdev(adj):.0f} us, "
              f"min {min(adj):.0f}, max {max(adj):.0f}")
        med = statistics.median(adj)
        print(f"PPS median {med:+.0f} us ({'late' if med > 0 else 'early'}; includes ~0.1-1 ms of USB latency)")
        m = re.search(r"cal=(-?\d+)us", status)
        d = re.search(r"loc=(\w+) dist=(\d+)km", status)
        if m:
            where = f" (locator {d.group(1)}, {d.group(2)} km from the transmitter)" if d else ""
            print(f"calibration hint: device calibration is {int(m.group(1))} us{where}; "
                  f"to centre the PPS set it to about {int(m.group(1)) + int(round(med / 100.0)) * 100} us "
                  f"with --set-cal (only meaningful right after fresh frames, not in holdover)")
        if len(edges) > 2:
            gaps = [b - a for a, b in zip(edges, edges[1:])]
            print(f"PPS intervals: mean {statistics.fmean(gaps):.6f} s, "
                  f"min {min(gaps):.6f}, max {max(gaps):.6f}")
    else:
        print("PPS (DCD): no edges seen (radio not locked, or port not open long enough)")

    if args.radio_ntp:
        ntp_compare(ref, args.radio_ntp, rounds=3)

    ok = bool(edges) and statistics.pstdev(phases) < 5000
    print("\nverdict:", "OK-ish" if ok else "NEEDS ATTENTION")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
