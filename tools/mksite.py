#!/usr/bin/env python3
"""Make the web flasher site (GitHub Pages) in _site/.

The site is web/index.html, the firmware of each release in firmware/<version>/, and
releases.json with the versions, the latest first. The browser cannot download the
assets of a GitHub release (no CORS), thus the site holds a copy of each.

  tools/mksite.py                      all releases of the repository (needs the gh CLI)
  tools/mksite.py --local 0.6.0-test   only the build in build/ as this version (to test the page)

Each release has the assets eczas-mini-<version>.bin (application, also for "make ota"),
eczas-mini-<version>-bootloader.bin, -partitions.bin and -boot_app0.bin.
The script uses only the Python standard library.
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
BUILD = os.path.join(ROOT, "build", "esp32.esp32.esp32s3")
# Site file name -> asset name suffix after "eczas-mini-<version>"
PARTS = {"firmware.bin": ".bin", "bootloader.bin": "-bootloader.bin",
         "partitions.bin": "-partitions.bin", "boot_app0.bin": "-boot_app0.bin"}
# Site file name -> file in the build directory
BUILD_FILES = {"firmware.bin": "eczas-mini.ino.bin", "bootloader.bin": "eczas-mini.ino.bootloader.bin",
               "partitions.bin": "eczas-mini.ino.partitions.bin", "boot_app0.bin": "boot_app0.bin"}


def version_key(v):
    """Sort key: 0.10.0 after 0.9.0. A text part (0.6.0-test) sorts before the plain number."""
    nums = [int(x) for x in re.findall(r"\d+", v.split("-")[0])]
    return (nums, "-" not in v, v)


def gh_json(args):
    return json.loads(subprocess.check_output(["gh"] + args, text=True))


def add_release(out, tag, date):
    """Copy the assets of one release into the site. Return its entry, or None if parts are missing."""
    version = tag[1:] if tag.startswith("v") else tag
    dest = os.path.join(out, "firmware", version)
    with tempfile.TemporaryDirectory() as tmp:
        subprocess.check_call(["gh", "release", "download", tag, "-p", "eczas-mini-*.bin", "-D", tmp])
        os.makedirs(dest, exist_ok=True)
        for site_name, suffix in PARTS.items():
            src = os.path.join(tmp, f"eczas-mini-{version}{suffix}")
            if not os.path.exists(src):
                print(f"{tag}: {os.path.basename(src)} is missing, release skipped", file=sys.stderr)
                shutil.rmtree(dest)
                return None
            shutil.copy(src, os.path.join(dest, site_name))
    return {"version": version, "date": date[:10]}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join(ROOT, "_site"))
    ap.add_argument("--local", metavar="VERSION", help="use the build in build/ as this version, no GitHub")
    a = ap.parse_args()

    shutil.rmtree(a.out, ignore_errors=True)
    shutil.copytree(os.path.join(ROOT, "web"), a.out)
    releases = []
    if a.local:
        dest = os.path.join(a.out, "firmware", a.local)
        os.makedirs(dest)
        for site_name, build_name in BUILD_FILES.items():
            shutil.copy(os.path.join(BUILD, build_name), os.path.join(dest, site_name))
        releases.append({"version": a.local, "date": ""})
    else:
        for r in gh_json(["release", "list", "--limit", "200", "--json", "tagName,publishedAt,isDraft"]):
            if r["isDraft"]:
                continue
            entry = add_release(a.out, r["tagName"], r["publishedAt"] or "")
            if entry:
                releases.append(entry)
    releases.sort(key=lambda r: version_key(r["version"]), reverse=True)
    with open(os.path.join(a.out, "releases.json"), "w") as f:
        json.dump({"releases": releases}, f, indent=1)
    print(f"{a.out}: {len(releases)} release(s): " + ", ".join(r["version"] for r in releases))


if __name__ == "__main__":
    sys.exit(main())
