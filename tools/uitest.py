#!/usr/bin/env python3
"""Draw each screen of the UI on the host computer, in each language and rotation.
Report text that goes off the screen, overlaps other text or does not fit its button.
The script saves the pictures in build/ui/<language>/<rotation>/ as PPM files.

    make uitest            (or: python3 -B tools/uitest.py [language codes...])
"""
import os
import subprocess
import sys

from mkstrings import LANGS  # the language index is the position in this list

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


# Build the UI simulator, run it for each language and rotation, and print the problems.
def main():
    want = sys.argv[1:] or LANGS
    os.makedirs(os.path.join(ROOT, "build"), exist_ok=True)
    exe = os.path.join(ROOT, "build", "uisim")
    tft = os.environ.get("TFT_ESPI", os.path.expanduser("~/Arduino/libraries/TFT_eSPI"))
    # Compile the UI code with a mock display. TFT_ESPI gives the path of the display library.
    subprocess.check_call(["g++", "-O1", "-std=gnu++17", "-w", "-DECZAS_DEBUG", "-DUI_HOST",
                           "-Itools/uisim/mock", "-I" + tft, "-o", exe,
                           "src/Ui.cpp", "src/Strings.cpp", "tools/uisim/sim.cpp"], cwd=ROOT)
    bad = 0
    for code in want:
        idx = LANGS.index(code)
        for rot in range(4):
            out = os.path.join(ROOT, "build", "ui", code, str(rot * 90))
            os.makedirs(out, exist_ok=True)
            # Remove the old pictures. Each output line of the simulator is one problem.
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
