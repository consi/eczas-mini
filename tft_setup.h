// ST7789 170x320 on the ATS-Mini 8-bit parallel bus.
// TFT_eSPI (>= 2.5) picks this file up automatically via __has_include(<tft_setup.h>).
#pragma once

#define USER_SETUP_ID 206
// No library notes at build time. They say "no touch" and "no DMA in parallel mode": both are known for this board.
#define DISABLE_ALL_LIBRARY_WARNINGS

#define ST7789_DRIVER
#define INIT_SEQUENCE_3

#define CGRAM_OFFSET
#define TFT_RGB_ORDER TFT_RGB
#define TFT_INVERSION_ON

#define TFT_PARALLEL_8_BIT

#define TFT_WIDTH  170
#define TFT_HEIGHT 320

#define TFT_CS   6
#define TFT_DC   7
#define TFT_RST  5
#define TFT_WR   8
#define TFT_RD   9

#define TFT_D0  39
#define TFT_D1  40
#define TFT_D2  41
#define TFT_D3  42
#define TFT_D4  45
#define TFT_D5  46
#define TFT_D6  47
#define TFT_D7  48

#define TFT_BACKLIGHT_ON HIGH

// Fonts: the two digit fonts of the library (6, 7) for the clock and the editors;
// all other text uses the generated free fonts (src/Fonts.h).
#define LOAD_FONT6
#define LOAD_FONT7
#define LOAD_GFXFF
