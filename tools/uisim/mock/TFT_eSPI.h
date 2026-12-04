// Mock of the TFT_eSPI display library for the UI simulator on the PC. It draws into a
// frame buffer in memory. It puts text at the same pixels as TFT_eSPI.cpp does (GFX free fonts
// and the RLE fonts 6 and 7). Thus the pictures and the text widths are the same as on the ats-mini.
#pragma once
#include <stdint.h>
#include <vector>
#include "Arduino.h"

// One character of a GFX font: where its bitmap is and how to put it.
typedef struct {
  uint32_t bitmapOffset;
  uint8_t width, height;
  uint8_t xAdvance;
  int8_t xOffset, yOffset;
} GFXglyph;

// One GFX font: the glyphs for the character codes first to last.
typedef struct {
  uint8_t *bitmap;
  GFXglyph *glyph;
  uint16_t first, last;
  uint8_t yAdvance;
} GFXfont;

// Text datum: the point of the text that x, y gives (T/M = top/middle, L/C/R = left/centre/right).
#define TL_DATUM 0
#define TC_DATUM 1
#define TR_DATUM 2
#define ML_DATUM 3
#define MC_DATUM 4
#define MR_DATUM 5
#define L_BASELINE 9
#define C_BASELINE 10
#define R_BASELINE 11

class TFT_eSPI {
public:
  virtual ~TFT_eSPI() {}
  void begin() {}
  void writecommand(uint8_t) {}
  void setRotation(uint8_t) {}
  int16_t width() const { return w_; }
  int16_t height() const { return h_; }
  void fillScreen(uint16_t c) { fillRect(0, 0, w_, h_, c); }
  void drawPixel(int32_t x, int32_t y, uint16_t c) { if (x >= 0 && y >= 0 && x < w_ && y < h_) fb_[y * w_ + x] = c; }
  uint16_t readPixel(int32_t x, int32_t y) { return x >= 0 && y >= 0 && x < w_ && y < h_ ? fb_[y * w_ + x] : 0; }
  void fillRect(int32_t x, int32_t y, int32_t w, int32_t h, uint16_t c);
  void drawFastHLine(int32_t x, int32_t y, int32_t w, uint16_t c) { fillRect(x, y, w, 1, c); }
  void fillRoundRect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t r, uint16_t c);
  void drawRoundRect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t r, uint16_t c);
  void fillCircle(int32_t x, int32_t y, int32_t r, uint16_t c);
  void drawCircle(int32_t x, int32_t y, int32_t r, uint16_t c);
  void fillTriangle(int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t x2, int32_t y2, uint16_t c);

  void setTextFont(uint8_t f) { font_ = f; gfx_ = nullptr; }
  void setFreeFont(const GFXfont *f);
  void setTextDatum(uint8_t d) { datum_ = d; }
  void setTextColor(uint16_t fg, uint16_t bg) { fg_ = fg; bg_ = bg; }
  int16_t textWidth(const char *s);
  int16_t drawString(const char *s, int32_t x, int32_t y);

  std::vector<uint16_t> fb_; // the frame buffer: w_ * h_ pixels, RGB565, row by row
  int w_ = 0, h_ = 0;

protected:
  uint8_t font_ = 1, datum_ = 0;
  const GFXfont *gfx_ = nullptr;
  int glyphAb_ = 0, glyphBb_ = 0; // largest glyph height above / below the baseline
  uint16_t fg_ = 0xFFFF, bg_ = 0;
};

// The off-screen picture that the UI draws. pushSprite() shows it and starts the text checks.
class TFT_eSprite : public TFT_eSPI {
public:
  explicit TFT_eSprite(TFT_eSPI *) {}
  void setColorDepth(int) {}
  bool createSprite(int w, int h) { w_ = w; h_ = h; fb_.assign((size_t)w * h, 0); return true; }
  void deleteSprite() { fb_.clear(); w_ = h_ = 0; }
  void pushSprite(int, int);
};
