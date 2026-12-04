#!/usr/bin/env python3
"""Compare the time outputs of the ats-mini with the GUM NTP servers.
The servers tempus1.gum.gov.pl and tempus2.gum.gov.pl give the official Polish
time. e-Czas transmits the same time.

The script does not trust the host clock. It measures:
  * the offset between the host clock and tempus (refreshed during the run)
  * the delay between the time in each NMEA sentence and its arrival
  * the phase of each PPS edge against UTC: mean, std, min, max
    (PPS: one pulse each second, sent on the DCD line of the USB serial port)
  * optionally the NTP server of the ats-mini against tempus (--radio-ntp IP)

Usage: sudo python3 tools/verify_time.py [--port /dev/ttyACM0] [--duration 120]
                                         [--radio-ntp 192.168.1.50]
The script uses only the Python standard library.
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

# Linux ioctl number that reads the modem status lines, and the bit of the DCD line.
TIOCMGET = 0x5415
TIOCM_CD = 0x040

# A 48-byte NTP request. The first byte 0x23 means version 4, client mode.
NTP_PACKET = b"\x23" + 47 * b"\0"


def ntp_query(host, timeout=2.0):
    """Do one NTP exchange. Return (offset_s, delay_s). UTC = host time + offset_s.
    delay_s is the round trip time in the network."""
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
    # Read an NTP timestamp (32-bit seconds, 32-bit fraction) as Unix time.
    # 2208988800 is the number of seconds from 1900 to 1970.
    def ts(off):
        sec, frac = struct.unpack("!II", data[off:off + 8])
        return sec - 2208988800 + frac / 2**32
    # t1: the host sends. t2: the server receives. t3: the server sends. t4: the host receives.
    t2, t3 = ts(32), ts(40)
    return ((t2 - t1) + (t3 - t4)) / 2, (t4 - t1) - (t3 - t2)


def best_offset(host, tries=8, timeout=2.0, pause=0.05):
    """Do `tries` NTP exchanges. Return (offset_s, delay_s) of the one with the shortest
    round trip. That exchange has the smallest error from network delay."""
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
    """Convert host time to UTC with an offset from tempus1 or tempus2."""

    def __init__(self):
        self.offset = None
        self.src = ""

    # Measure the offset again. Use tempus1. If tempus1 does not reply, use tempus2.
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
        """Refresh the offset from a thread, one time each `period` seconds.
        The DCD poll loop must not stop: a PPS pulse is only 100 ms long."""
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


# Open the serial port in raw mode and without blocking. Return the file descriptor.
# Raw mode has no echo: an echo sends the output of the ats-mini back as commands.
def open_port(path):
    fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    attrs = termios.tcgetattr(fd)
    attrs[4] = attrs[5] = termios.B115200  # USB serial ignores the speed
    attrs[3] = 0                           # local flags: no echo, no line mode
    attrs[1] = 0                           # output flags: send bytes unchanged
    termios.tcsetattr(fd, termios.TCSANOW, attrs)
    return fd


# Return True when the DCD line is active.
def dcd(fd):
    return bool(struct.unpack("I", fcntl.ioctl(fd, TIOCMGET, struct.pack("I", 0)))[0] & TIOCM_CD)


def parse_rmc(line):
    """Read the time of "$GNRMC,hhmmss.ss,A,...,ddmmyy,..." as Unix seconds.
    Return None when the sentence is bad or its status is not "A" (valid)."""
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
    """Compare the NTP server of the ats-mini with tempus and print the results.
    WiFi delay is not equal in the two directions. Thus each round uses the exchange
    with the shortest round trip. The two offsets are relative to the host clock.
    Their difference is the ats-mini time minus the tempus time."""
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
        # Find the drift: fit a line to the differences with least squares.
        # The slope is in ms per second. 1 ms per second = 1000 ppm (parts per million).
        n = len(diffs)
        mx, my = sum(stamps) / n, sum(diffs) / n
        slope = sum((x - mx) * (y - my) for x, y in zip(stamps, diffs)) / sum((x - mx) ** 2 for x in stamps)
        print(f"drift while coasting: {slope * 1000:+.1f} ppm (radio clock {'fast' if slope > 0 else 'slow'}). "
              f"If no frames arrived meanwhile, lower the radio's ppm by this much: "
              f"--set-drift (current ppm from the status line) - ({slope * 1000:+.1f})")
    return 0


# Run the measurement and print the results. Return 0 when the PPS is stable, 1 when it is not.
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

    # Setting mode: send one command (C, L or D), print the last reply line, then stop.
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

    # Get the UTC reference from tempus.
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
    # For 1.5 s, discard the old data in the port. Its arrival times are not valid.
    t_flush = time.monotonic() + 1.5
    while time.monotonic() < t_flush:
        try:
            os.read(fd, 4096)
        except BlockingIOError:
            time.sleep(0.01)
    print(f"listening on {args.port} for {args.duration:.0f} s ...")

    line = bytearray()
    prev_dcd = dcd(fd)
    edges = []        # UTC of each DCD rising edge
    nmea = []         # (time in the sentence, UTC of its arrival)
    t_end = time.monotonic() + args.duration
    last_stat = 0.0

    while time.monotonic() < t_end:
        # Poll the DCD line about each 100 us. Record the UTC of each rising edge.
        d = dcd(fd)
        now = time.time()
        if d and not prev_dcd:
            edges.append(ref.utc(now))
        prev_dcd = d

        # Read the serial data. Record each valid $GNRMC sentence with its arrival time.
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

        # Print the progress each 15 s.
        if time.monotonic() - last_stat > 15:
            last_stat = time.monotonic()
            print(f"  ... {len(edges)} PPS edges, {len(nmea)} RMC sentences "
                  f"(ref {ref.src} {ref.offset * 1000:+.2f} ms)")

    # Send "s" to get the status line of the ats-mini. The line starts with "# state".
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
        delays = [(arr - ep) * 1000 for ep, arr in nmea]  # ms after the UTC second
        print(f"NMEA: {len(nmea)} sentences, arrival after the UTC second: "
              f"median {statistics.median(delays):.1f} ms, "
              f"mean {statistics.fmean(delays):.1f} ms, "
              f"std {statistics.pstdev(delays):.1f} ms, "
              f"min {min(delays):.1f}, max {max(delays):.1f}")
    else:
        print("NMEA: no valid RMC sentences received (radio not locked?)")

    if edges:
        phases = [((e % 1.0) * 1e6) for e in edges]  # us after the start of the second
        # A phase near 0 s can show as a phase near 1 s. Move each phase that is
        # more than 0.5 s from the mean by one second, to keep the phases together.
        base = statistics.fmean(phases)
        adj = [p - 1e6 if p - base > 5e5 else p + 1e6 if base - p > 5e5 else p for p in phases]
        if statistics.fmean(adj) > 5e5:   # the edges are before the second: show negative values
            adj = [p - 1e6 for p in adj]
        print(f"PPS (DCD): {len(edges)} edges, phase vs UTC: "
              f"mean {statistics.fmean(adj):.0f} us, "
              f"std {statistics.pstdev(adj):.0f} us, "
              f"min {min(adj):.0f}, max {max(adj):.0f}")
        med = statistics.median(adj)
        print(f"PPS median {med:+.0f} us ({'late' if med > 0 else 'early'}; includes ~0.1-1 ms of USB latency)")
        # Give a new calibration value: the current value plus the median, rounded to 100 us.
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

    # The result is good when PPS edges arrived and the std of their phase is below 5000 us.
    ok = bool(edges) and statistics.pstdev(phases) < 5000
    print("\nverdict:", "OK-ish" if ok else "NEEDS ATTENTION")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
