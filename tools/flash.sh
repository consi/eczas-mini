#!/bin/sh
# Flash eczas-mini over the native USB port: flash.sh PORT FQBN (run by "make upload",
# which knows the board options).
# The running firmware uses TinyUSB, which esptool cannot auto-reset; the
# 1200-baud line coding makes it reboot into the ROM bootloader first.
set -e
PORT="${1:?usage: flash.sh PORT FQBN (or: make upload)}"
FQBN="${2:?usage: flash.sh PORT FQBN (or: make upload)}"

python3 - "$PORT" <<'EOF'
import os, sys, termios, time
try:
    fd = os.open(sys.argv[1], os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    attrs = termios.tcgetattr(fd)
    attrs[4] = attrs[5] = termios.B1200
    termios.tcsetattr(fd, termios.TCSANOW, attrs)
    time.sleep(0.3)
    os.close(fd)
except OSError:
    pass  # already in download mode or absent
EOF
sleep 2
exec arduino-cli upload --fqbn "$FQBN" -p "$PORT" .
