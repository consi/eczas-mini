#!/usr/bin/env python3
"""UI strings: lang/en.json is the master (text + a note for translators),
lang/<code>.json holds {"ID": "translation"} for each other language.

  tools/mkstrings.py            validate everything, write src/Strings.h/.cpp
  tools/mkstrings.py --check pl validate one language only, write nothing

Checks: every ID present, printf placeholders and {tokens} identical to the
English text, only characters the fonts have, and the pixel widths named in
the notes ("max 150 px"; font from the note: small / LARGE, medium otherwise).
Needs Pillow for the width check.
"""
import json
import os
import re
import sys

from fontspec import PPEM, RANGES, TTF

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
LANGS = ["en", "pl", "de", "cs", "sk", "uk", "lt", "lv"]  # order = saved index: append only
SPEC = r"%[-+ 0#]*\d*(?:\.\d+)?l?[dusfc%]|\{[A-Za-z]\}"  # a printf placeholder or a {token}

_fonts = {}


def width(text, size):
    from PIL import ImageFont
    if size not in _fonts:
        _fonts[size] = ImageFont.truetype(TTF, PPEM[size])
    return sum(int(round(_fonts[size].getlength(c))) for c in text)


def specs(text):
    return re.findall(SPEC, text)


def sample(text):
    """Fill placeholders with typical worst-case values for the width check."""
    def rep(m):
        s = m.group(0)
        if s == "%%":
            return "%"
        if s.startswith("{"):
            return {"{W}": "Wednesday", "{w}": "Wed", "{D}": "30", "{M}": "September", "{m}": "Sep", "{Y}": "2026"}[s]
        m2 = re.match(r"%\.(\d+)s", s)
        if m2:
            return ("HomeNetwork-5G-" * 3)[:int(m2.group(1))]
        return {"s": "12 min", "d": "100", "u": "100", "f": "1234", "c": "x"}[s[-1]]
    return re.sub(SPEC, rep, text)


def load(code):
    with open(os.path.join(ROOT, "lang", code + ".json"), encoding="utf-8") as f:
        return json.load(f)


# Hardware and protocol jargon is never translated or transliterated; a
# translation must carry every such term its English master has.
JARGON = ["ADC", "PPS", "NMEA", "NTP", "DHCP", "DNS", "SSID", "USB", "IP", "UTC", "RS", "HOLDOVER",
          "dB", "dBm", "Hz", "kHz", "ppm", "ms", "µs", "bootloader", "firmware", "e-Czas"]


def has_term(term, text):
    flags = re.I if term in ("bootloader", "firmware") else 0
    tail = r"" if term in ("bootloader", "firmware") else r"(?![A-Za-z])"  # allow case endings
    return re.search(r"(?<![A-Za-z])" + re.escape(term) + tail, text, flags) is not None


def check(master, table, day_month=None):
    problems = []
    for sid, m in master.items():
        if sid not in table:
            problems.append(f"{sid}: missing")
            continue
        t = table[sid]
        if not isinstance(t, str) or t == "":
            problems.append(f"{sid}: empty")
            continue
        if sorted(specs(t)) != sorted(specs(m["text"])) or \
                [s for s in specs(t) if s.startswith("%")] != [s for s in specs(m["text"]) if s.startswith("%")]:
            problems.append(f"{sid}: placeholders {specs(t)} differ from English {specs(m['text'])} (same ones, same order)")
        for term in JARGON:
            if has_term(term, m["text"]) and not has_term(term, t) \
                    and not (term == "firmware" and re.search("firmwar|firmv|прошив", t.lower())):
                problems.append(f"{sid}: keep the term \"{term}\" as it is: \"{t}\"")
        bad = [c for c in t if not any(lo <= ord(c) <= hi for lo, hi in RANGES)]
        if bad:
            problems.append(f"{sid}: characters not in the fonts: {' '.join(sorted(set(bad)))} "
                            f"(use ASCII quotes, hyphen and three dots)")
        mx = re.search(r"max (\d+) px", m["note"])
        if mx:
            size = "small" if "small font" in m["note"].lower() or sid.startswith("HINT_") else \
                   "large" if "LARGE" in m["note"] or "Large font" in m["note"] else "medium"
            text = sample(t)
            if sid.startswith("DATE_") and day_month:
                text = day_month(t)
            w = width(text, size)
            if w > int(mx.group(1)):
                problems.append(f"{sid}: {w} px wide, limit {mx.group(1)} px ({size} font): \"{text}\"")
    for sid in table:
        if sid not in master:
            problems.append(f"{sid}: unknown ID")
    return problems


def longest_date(table):
    def f(fmt):
        size = "medium"
        best = ""
        for d in range(7):
            for mo in range(12):
                s = fmt.replace("{W}", table.get(f"DAY_{d}", "")).replace("{w}", table.get(f"DAYS_{d}", ""))
                s = s.replace("{M}", table.get(f"MON_{mo}", "")).replace("{m}", table.get(f"MONS_{mo}", ""))
                s = s.replace("{D}", "30").replace("{Y}", "2026")
                if width(s, size) > width(best, size):
                    best = s
        return best
    return f


def cstr(s):
    out = []
    for b in s.encode("utf-8"):
        c = chr(b)
        if c in '"\\':
            out.append("\\" + c)
        elif 32 <= b < 127:
            out.append(c)
        else:
            out.append("\\%03o" % b)
    return '"' + "".join(out) + '"'


def main():
    master = load("en")
    only = sys.argv[2] if len(sys.argv) > 2 and sys.argv[1] == "--check" else None
    tables, failed = {}, False
    for code in ([only] if only else LANGS):
        path = os.path.join(ROOT, "lang", code + ".json")
        if not os.path.exists(path):
            print(f"{code}: no lang/{code}.json yet (English is used)")
            tables[code] = {}
            continue
        raw = load(code)
        table = {k: v["text"] for k, v in raw.items()} if code == "en" else raw
        problems = check(master, table, longest_date(table))
        for p in problems:
            print(f"{code}: {p}")
        failed = failed or bool(problems)
        if not problems:
            print(f"{code}: ok ({len(table)} strings)")
        tables[code] = table
    if only:
        return 1 if failed else 0

    ids = list(master.keys())
    h = ["// Generated by tools/mkstrings.py from lang/*.json - do not edit.", "#pragma once", "",
         "#include <stdint.h>", "", "enum Str : uint16_t {"]
    h += [f"  S_{i}," for i in ids]
    h += ["  S_COUNT", "};", "", f"constexpr int kLangCount = {len(LANGS)};", "",
          "// Text of a string in the current language (UTF-8).",
          "const char *T(Str id);", "inline const char *T(int id) { return T((Str)id); }",
          "const char *langName(int lang); // in that language", "void setLanguage(int lang);", "int language();", ""]
    c = ["// Generated by tools/mkstrings.py from lang/*.json - do not edit.", "#include <stdint.h>",
         '#include "Strings.h"', "", "namespace {", ""]
    for code in LANGS:
        c.append(f"const char *const k_{code}[S_COUNT] = {{")
        for i in ids:
            c.append(f"  {cstr(tables[code].get(i, master[i]['text']))},")
        c.append("};")
        c.append("")
    c += ["const char *const *const kTables[kLangCount] = {" + ", ".join(f"k_{x}" for x in LANGS) + "};",
          "int cur = 0;", "", "} // namespace", "",
          "const char *T(Str id) { return kTables[cur][id < S_COUNT ? id : 0]; }",
          "const char *langName(int lang) { return kTables[lang >= 0 && lang < kLangCount ? lang : 0][S_LANG_NAME]; }",
          "void setLanguage(int lang) { cur = lang >= 0 && lang < kLangCount ? lang : 0; }",
          "int language() { return cur; }", ""]
    with open(os.path.join(ROOT, "src", "Strings.h"), "w") as f:
        f.write("\n".join(h))
    with open(os.path.join(ROOT, "src", "Strings.cpp"), "w") as f:
        f.write("\n".join(c))
    print("wrote src/Strings.h, src/Strings.cpp")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
