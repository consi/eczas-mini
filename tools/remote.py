#!/usr/bin/env python3
"""Operate the UI of the ats-mini through USB serial and save screenshots.
The firmware must be a debug build (make DEBUG=1 build).

  tools/remote.py [--port /dev/ttyACM0] ACTION...

Actions: +N / -N  turn the knob N detents    e  press    h  hold
         s        print the status line      shot=FILE.png  save a screenshot
         wait=SEC pause

Example: tools/remote.py e +2 e shot=/tmp/menu.png
The ats-mini does not reset when the script opens the port.
The script uses only the Python standard library. It writes the PNG file itself.
"""
import os, select, struct, sys, termios, time, tty, zlib


# Read from the port until cond(data) is true or `timeout` seconds pass. Return the data.
def read_until(fd, cond, timeout):
    buf = b""
    end = time.time() + timeout
    while time.time() < end:
        r, _, _ = select.select([fd], [], [], 0.1)
        if r:
            try:
                buf += os.read(fd, 65536)
            except BlockingIOError:
                pass
            if cond(buf):
                break
    return buf


# Write a PNG file from RGB565 pixels (2 bytes for each pixel, high byte first).
def write_png(path, w, h, rgb565):
    # Change each pixel to 8-bit R, G, B. Each row starts with the filter byte 0 (no filter).
    rows = b""
    for y in range(h):
        row = bytearray([0])
        for x in range(w):
            hi, lo = rgb565[2 * (y * w + x)], rgb565[2 * (y * w + x) + 1]
            c = (hi << 8) | lo
            row += bytes(((c >> 11) * 255 // 31, ((c >> 5) & 63) * 255 // 63, (c & 31) * 255 // 31))
        rows += bytes(row)

    # Make one PNG chunk: length, tag, data, CRC of tag and data.
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    # IHDR gives the size and the format: 8 bits for each channel, colour type 2 (RGB).
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


# Open the port and do each action from the command line in sequence.
def main():
    args = sys.argv[1:]
    port = "/dev/ttyACM0"
    if args and args[0] == "--port":
        port, args = args[1], args[2:]
    fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    # Raw mode has no echo: an echo sends the output of the ats-mini back as commands.
    tty.setraw(fd)
    time.sleep(0.2)
    for a in args:
        # Knob: send one "+" or "-" for each detent.
        if a[0] in "+-" and a[1:].isdigit():
            for _ in range(int(a[1:])):
                os.write(fd, a[0].encode())
                time.sleep(0.03)
        elif a in ("e", "h"):
            os.write(fd, a.encode())
        # Status: send "s", then print the reply line that starts with "# state".
        elif a == "s":
            os.write(fd, b"s")
            out = read_until(fd, lambda b: b"# state" in b and b.endswith(b"\n"), 2)
            for line in out.decode("latin1").splitlines():
                if line.startswith("# state"):
                    print(line)
        elif a.startswith("wait="):
            time.sleep(float(a[5:]))
            continue
        # Screenshot: send "p". The reply is "#SHOT w h", a newline, then w*h*2 pixel bytes.
        elif a.startswith("shot="):
            # Return True when the buffer holds the header and all the pixel bytes.
            def done(b):
                i = b.find(b"#SHOT ")
                if i < 0: return False
                j = b.find(b"\n", i)
                if j < 0: return False
                w, h = map(int, b[i + 6:j].split())
                return len(b) >= j + 1 + w * h * 2
            # Try a maximum of 3 times to get a full reply.
            for attempt in range(3):
                time.sleep(0.3)
                read_until(fd, lambda b: False, 0.2)  # discard NMEA sentences and old data
                os.write(fd, b"p")
                out = read_until(fd, done, 4)
                if done(out):
                    break
            else:
                sys.exit("no screenshot reply")
            i = out.find(b"#SHOT ")
            j = out.find(b"\n", i)
            w, h = map(int, out[i + 6:j].split())
            # The ats-mini sends "#SHOT 0 0" when it has no frame buffer.
            if not w:
                sys.exit("screenshot unavailable (no frame buffer)")
            write_png(a[5:], w, h, out[j + 1:j + 1 + w * h * 2])
            print("saved", a[5:])
            continue
        else:
            sys.exit(f"unknown action {a!r}")
        time.sleep(0.15)  # pause between actions
    os.close(fd)


if __name__ == "__main__":
    main()
