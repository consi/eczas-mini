"""The UI fonts: what tools/mkfonts.py renders into src/Fonts.h, and what
tools/mkstrings.py measures the translations with."""

TTF = "/usr/share/fonts/liberation/LiberationSans-Regular.ttf"
PPEM = {"small": 11, "medium": 13, "large": 20}  # pixels per em
RANGES = [(0x20, 0x7E), (0xA0, 0x17F), (0x400, 0x45F), (0x490, 0x491)]  # code points the fonts have
