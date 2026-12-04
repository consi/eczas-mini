"""The definition of the UI fonts. tools/mkfonts.py makes src/Fonts.h from it.
tools/mkstrings.py uses it to measure the width of the translations."""

TTF = "/usr/share/fonts/liberation/LiberationSans-Regular.ttf"
PPEM = {"small": 11, "medium": 13, "large": 20}  # font size in pixels for each em
RANGES = [(0x20, 0x7E), (0xA0, 0x17F), (0x400, 0x45F), (0x490, 0x491)]  # Unicode ranges that the fonts have
