#!/usr/bin/env python3
"""Render every screen of the UI on the host in every language and rotation
and report text that leaves the screen, overlaps other text or does not fit its
button. Pictures go to build/ui/<language>/<rotation>/ (PPM).

    make uitest            (or: python3 -B tools/uitest.py [language codes...])
"""
import os
import subprocess
import sys

from mkstrings import LANGS  # index order of src/Strings.h

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def main():
    want = sys.argv[1:] or LANGS
    os.makedirs(os.path.join(ROOT, "build"), exist_ok=True)
    exe = os.path.join(ROOT, "build", "uisim")
    tft = os.environ.get("TFT_ESPI", os.path.expanduser("~/Arduino/libraries/TFT_eSPI"))
    subprocess.check_call(["g++", "-O1", "-std=gnu++17", "-w", "-DECZAS_DEBUG", "-DUI_HOST",
                           "-Itools/uisim/mock", "-I" + tft, "-o", exe,
                           "src/Ui.cpp", "src/Strings.cpp", "tools/uisim/sim.cpp"], cwd=ROOT)
    bad = 0
    for code in want:
        idx = LANGS.index(code)
        for rot in range(4):
            out = os.path.join(ROOT, "build", "ui", code, str(rot * 90))
            os.makedirs(out, exist_ok=True)
            for f in os.listdir(out):
                os.remove(os.path.join(out, f))
            r = subprocess.run([exe, str(idx), str(rot), out], capture_output=True, text=True)
            lines = [l for l in r.stdout.splitlines() if l]
            print(f"{code} {rot * 90:3d}: {len(os.listdir(out))} screens, {len(lines)} problems")
            for l in lines:
                print("   ", l)
            bad += len(lines)
    print("UI TEST", "FAILED" if bad else "PASSED")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
