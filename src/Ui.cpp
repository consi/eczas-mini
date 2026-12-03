#include "Ui.h"
#include "Alarm.h"
#include "Battery.h"
#include "Board.h"
#include "Capture.h"
#include "Discipline.h"
#include "Eczas.h"
#include "Fonts.h"
#include "NtpServer.h"
#include "Prefs.h"
#include "Radio.h"
#include "SerialOut.h"
#include "Strings.h"
#include "UiPages.h"
#include "WifiMgr.h"

#include <Arduino.h>
#include <TFT_eSPI.h>
#include <WiFi.h>
#include <esp_timer.h>
#include "esp32-hal-tinyusb.h"
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The only inputs are the knob (turn) and its button (press, hold). Every screen
// follows the same rules and prints them on its bottom line:
//   turn  = move the highlight / change the value
//   press = select / confirm
//   hold  = back / cancel
// Lists also start with a T(S_BACK) row, so nothing depends on the hold gesture.

#ifdef UI_HOST
void uiTextHook(const char *s, int x, int y, int w, int h); // host renderer: overlap / overflow check
void uiFitHook(const char *s, int w, int maxW);
#endif

namespace ui {
namespace {

#define ECZAS_VERSION "0.4.1"

TFT_eSPI tft;
TFT_eSprite spr(&tft);
TFT_eSPI *g = &tft; // the full-screen sprite when it could be allocated (no flicker)

// Menus and editors are always landscape, 320x170. The home screen follows the
// rotation setting and has a portrait layout too.
constexpr int kW = 320, kH = 170;

// ---------------- colour schemes ----------------
// Well-known editor palettes mapped onto the roles this UI needs. The names are
// proper names and are not translated. Index 0 is the original look; new
// schemes are appended (the index is stored in NVS as "theme").
constexpr uint16_t rgb(uint32_t c) { return (uint16_t)(((c >> 8) & 0xF800) | ((c >> 5) & 0x07E0) | ((c >> 3) & 0x001F)); }
struct Theme {
  const char *name;
  uint32_t bg, fg, accent, dim, faint, sel; // background, text, titles/clock/highlight, secondary text, inactive marks, selected row
  uint32_t ok, bad, warn, mid;              // green / red / yellow / orange of the sync state
  uint32_t on;                              // text on top of accent and state colours
};
const Theme kThemes[] = {
  {"Amber",           0x000000, 0xFFFFFF, 0xFFA000, 0x808080, 0x3C3C3C, 0x2A2A2A, 0x00FF00, 0xFF0000, 0xFFFF00, 0xFF8C00, 0x000000},
  {"Monokai",         0x272822, 0xF8F8F2, 0x66D9EF, 0x8F8A75, 0x49483E, 0x3E3D32, 0xA6E22E, 0xF92672, 0xE6DB74, 0xFD971F, 0x272822},
  {"Solarized Dark",  0x002B36, 0xEEE8D5, 0x2AA198, 0x839496, 0x1C4F5C, 0x073642, 0x859900, 0xDC322F, 0xB58900, 0xCB4B16, 0x002B36},
  {"Dracula",         0x282A36, 0xF8F8F2, 0xBD93F9, 0x7C8CBF, 0x44475A, 0x383A4A, 0x50FA7B, 0xFF5555, 0xF1FA8C, 0xFFB86C, 0x282A36},
  {"Darcula",         0x2B2B2B, 0xD0D8E0, 0xCC7832, 0x8A8A8A, 0x4E5254, 0x3C3F41, 0x7FA86B, 0xFF6B68, 0xFFC66D, 0xD9903F, 0x2B2B2B},
  {"Nord",            0x2E3440, 0xECEFF4, 0x88C0D0, 0x8A94A8, 0x4C566A, 0x3B4252, 0xA3BE8C, 0xBF616A, 0xEBCB8B, 0xD08770, 0x2E3440},
  {"Gruvbox Dark",    0x282828, 0xEBDBB2, 0xFABD2F, 0xA89984, 0x504945, 0x3C3836, 0xB8BB26, 0xFB4934, 0xFABD2F, 0xFE8019, 0x282828},
  {"One Dark",        0x282C34, 0xDCDFE4, 0x61AFEF, 0x7F848E, 0x3E4451, 0x353B45, 0x98C379, 0xE06C75, 0xE5C07B, 0xD19A66, 0x282C34},
  {"Tokyo Night",     0x1A1B26, 0xC0CAF5, 0x7AA2F7, 0x737AA2, 0x3B4261, 0x292E42, 0x9ECE6A, 0xF7768E, 0xE0AF68, 0xFF9E64, 0x1A1B26},
  {"Solarized Light", 0xFDF6E3, 0x073642, 0x268BD2, 0x657B83, 0xCFC8B4, 0xEEE8D5, 0x859900, 0xDC322F, 0xB58900, 0xCB4B16, 0xFDF6E3},
  {"Gruvbox Light",   0xFBF1C7, 0x3C3836, 0x076678, 0x7C6F64, 0xD5C4A1, 0xEBDBB2, 0x79740E, 0x9D0006, 0xB57614, 0xAF3A03, 0xFBF1C7},
  {"GitHub Light",    0xFFFFFF, 0x24292F, 0x0969DA, 0x57606A, 0xD0D7DE, 0xEAEEF2, 0x1A7F37, 0xCF222E, 0x9A6700, 0xBC4C00, 0xFFFFFF},
  {"One Light",       0xFAFAFA, 0x383A42, 0x4078F2, 0x696C77, 0xD4D4D6, 0xE5E5E6, 0x50A14F, 0xE45649, 0xC18401, 0xD75F00, 0xFAFAFA},
  {"Catppuccin Latte", 0xEFF1F5, 0x4C4F69, 0x1E66F5, 0x6C6F85, 0xBCC0CC, 0xDCE0E8, 0x40A02B, 0xD20F39, 0xDF8E1D, 0xFE640B, 0xEFF1F5},
  {"Ayu Light",       0xFCFCFC, 0x5C6166, 0xFA8D3E, 0x8A9199, 0xD8D8D7, 0xE7EAED, 0x86B300, 0xE65050, 0xF2AE49, 0xFA8D3E, 0x1F2430},
  {"Rose Pine Dawn",  0xFAF4ED, 0x575279, 0x907AA9, 0x797593, 0xDFDAD9, 0xF2E9E1, 0x286983, 0xB4637A, 0xEA9D34, 0xD7827E, 0xFAF4ED},
  {"Everforest Light", 0xFDF6E3, 0x5C6A72, 0x3A94C5, 0x829181, 0xE0DCC7, 0xF0EBD2, 0x8DA101, 0xF85552, 0xDFA000, 0xF57D26, 0xFDF6E3},
};
constexpr int kThemeCount = sizeof(kThemes) / sizeof(kThemes[0]);

// the palette in use (RGB565); set by applyTheme()
uint16_t kBg, kAmber, kDim, kFaint, kSel, kGreen, kRed, kYellow, kOrange, kWhite;
uint16_t kOn, kSoft, kGreenDim; // text on colour; unselected row text; weaker history bar
int themeIdx = 0;

uint32_t mix(uint32_t a, uint32_t b, int pct) { // pct of a, rest of b
  uint32_t r = 0;
  for (int s = 0; s < 24; s += 8) r |= ((((a >> s) & 255) * pct + ((b >> s) & 255) * (100 - pct)) / 100) << s;
  return r;
}

void applyTheme(int i) {
  if (i < 0 || i >= kThemeCount) i = 0;
  themeIdx = i;
  const Theme &t = kThemes[i];
  kBg = rgb(t.bg); kWhite = rgb(t.fg); kAmber = rgb(t.accent); kDim = rgb(t.dim); kFaint = rgb(t.faint); kSel = rgb(t.sel);
  kGreen = rgb(t.ok); kRed = rgb(t.bad); kYellow = rgb(t.warn); kOrange = rgb(t.mid); kOn = rgb(t.on);
  kSoft = rgb(mix(t.fg, t.bg, 80));
  kGreenDim = rgb(mix(t.ok, t.bg, 70));
}

// ---------------- settings owned by the UI ----------------
uint8_t backlight = 200;
uint8_t rotation = 0; // home screen, quarter turns clockwise from the default landscape

// Time zones for the clock display and the alarms (UTC stays the timebase for
// NMEA, PPS and NTP). Named zones carry their daylight-saving rules; the rest
// are fixed offsets. Saved by index: append only.
struct Zone { const char *name; const char *posix; int16_t sid; }; // sid: translated name, -1 = use `name`
const Zone kZones[] = {
  {"UTC", "UTC0", -1},
  {nullptr, "CET-1CEST,M3.5.0,M10.5.0/3", S_Z_CE},
  {nullptr, "GMT0BST,M3.5.0/1,M10.5.0", S_Z_WE},
  {nullptr, "EET-2EEST,M3.5.0/3,M10.5.0/4", S_Z_EE},
  {nullptr, "EST5EDT,M3.2.0,M11.1.0", S_Z_US_E},
  {nullptr, "CST6CDT,M3.2.0,M11.1.0", S_Z_US_C},
  {nullptr, "MST7MDT,M3.2.0,M11.1.0", S_Z_US_M},
  {nullptr, "PST8PDT,M3.2.0,M11.1.0", S_Z_US_P},
  {"UTC-12", "<-12>12", -1}, {"UTC-11", "<-11>11", -1}, {"UTC-10", "<-10>10", -1}, {"UTC-9", "<-09>9", -1},
  {"UTC-8", "<-08>8", -1}, {"UTC-7", "<-07>7", -1}, {"UTC-6", "<-06>6", -1}, {"UTC-5", "<-05>5", -1},
  {"UTC-4", "<-04>4", -1}, {"UTC-3", "<-03>3", -1}, {"UTC-2", "<-02>2", -1}, {"UTC-1", "<-01>1", -1},
  {"UTC+1", "<+01>-1", -1}, {"UTC+2", "<+02>-2", -1}, {"UTC+3", "<+03>-3", -1}, {"UTC+4", "<+04>-4", -1},
  {"UTC+5", "<+05>-5", -1}, {nullptr, "<+0530>-5:30", S_Z_INDIA}, {"UTC+6", "<+06>-6", -1},
  {"UTC+7", "<+07>-7", -1}, {"UTC+8", "<+08>-8", -1}, {"UTC+9", "<+09>-9", -1}, {"UTC+10", "<+10>-10", -1},
  {"UTC+11", "<+11>-11", -1}, {"UTC+12", "<+12>-12", -1}, {"UTC+13", "<+13>-13", -1}, {"UTC+14", "<+14>-14", -1},
};
constexpr int kZoneCount = sizeof(kZones) / sizeof(kZones[0]);
const char *zoneName(int i) { return kZones[i].sid >= 0 ? T(kZones[i].sid) : kZones[i].name; }
int zoneIdx = 0;

void applyZone() {
  setenv("TZ", kZones[zoneIdx].posix, 1);
  tzset();
}

// ---------------- input ----------------
// Quadrature decoder as a state machine (one count per detent, bounce on either
// line only moves between sub-states). Runs in the pin-change interrupt so fast
// turns are not lost while the screen is being drawn.
volatile int32_t encCount = 0;
volatile uint8_t encState = 0;

enum : uint8_t { kStart, kCwFinal, kCwBegin, kCwNext, kCcwBegin, kCcwFinal, kCcwNext, kDirCw = 0x10, kDirCcw = 0x20 };
const DRAM_ATTR uint8_t kEncTable[7][4] = {
  /* start     */ {kStart, kCwBegin, kCcwBegin, kStart},
  /* cw final  */ {kCwNext, kStart, kCwFinal, kStart | kDirCw},
  /* cw begin  */ {kCwNext, kCwBegin, kStart, kStart},
  /* cw next   */ {kCwNext, kCwBegin, kCwFinal, kStart},
  /* ccw begin */ {kCcwNext, kStart, kCcwBegin, kStart},
  /* ccw final */ {kCcwNext, kCcwFinal, kStart, kStart | kDirCcw},
  /* ccw next  */ {kCcwNext, kCcwFinal, kCcwBegin, kStart},
};

void IRAM_ATTR encIsr() {
  uint8_t pins = (uint8_t)((digitalRead(PIN_ENC_A) << 1) | digitalRead(PIN_ENC_B));
  uint8_t s = kEncTable[encState & 0x0F][pins];
  encState = s;
  if (s & kDirCw) encCount = encCount + 1;
  else if (s & kDirCcw) encCount = encCount - 1;
}

struct In {
  int turn = 0;      // detents since the last poll, + = clockwise
  bool fast = false; // the knob is being spun: editors take bigger steps
  bool click = false;
  bool hold = false;
};

#ifdef ECZAS_DEBUG
// Remote control over serial (testing, screenshots): added to the real knob.
volatile int32_t remoteTurn = 0;
volatile bool remoteClick = false, remoteHold = false, shotRequested = false, remoteAlarm = false;
#endif

In pollInput() {
  In in;
  static int32_t lastCount = 0;
  static uint32_t lastTurnMs = 0;
  int32_t c = encCount;
  in.turn = (int)(c - lastCount);
  lastCount = c;
  uint32_t now = millis();
  if (in.turn) {
    in.fast = abs(in.turn) > 1 || now - lastTurnMs < 45;
    lastTurnMs = now;
  }

  // button: active low, 20 ms debounce, hold fires once at 700 ms
  static bool down = false, holdFired = false;
  static uint32_t changeAt = 0, downAt = 0;
  static bool raw = false;
  bool r = digitalRead(PIN_ENC_BTN) == LOW;
  if (r != raw) { raw = r; changeAt = now; }
  if (now - changeAt >= 20 && raw != down) {
    down = raw;
    if (down) { downAt = now; holdFired = false; }
    else if (!holdFired) in.click = true;
  }
  if (down && !holdFired && now - downAt >= 700) { holdFired = true; in.hold = true; }

#ifdef ECZAS_DEBUG
  if (remoteTurn) { in.turn += remoteTurn; remoteTurn = 0; }
  if (remoteClick) { in.click = true; remoteClick = false; }
  if (remoteAlarm) { remoteAlarm = false; alarmclock::test(); }
  if (remoteHold) { in.hold = true; remoteHold = false; }
#endif
  return in;
}

void flushInput() { // after a blocking operation: drop whatever was turned meanwhile
  pollInput();
}

// ---------------- formatting ----------------
void fmtIp(char *buf, size_t n, uint32_t v) {
  snprintf(buf, n, "%u.%u.%u.%u", (unsigned)(v >> 24), (unsigned)((v >> 16) & 255), (unsigned)((v >> 8) & 255), (unsigned)(v & 255));
}

const char *wifiStateText() {
  switch (wifimgr::state()) {
    case wifimgr::State::Connected: return T(S_WS_CONNECTED);
    case wifimgr::State::Connecting: return T(S_WS_CONNECTING);
    case wifimgr::State::Failed: return T(S_WS_FAILED);
    default: return wifimgr::hasCredentials() ? T(S_WS_IDLE) : T(S_WS_NOTSET);
  }
}

// A list row's value for the WiFi connection: its address, or the state in words.
void wifiValue(char *buf, size_t n) {
  if (wifimgr::state() == wifimgr::State::Connected) fmtIp(buf, n, wifimgr::curIp());
  else snprintf(buf, n, "%s", wifiStateText());
}

int rssiBars(int rssi) { return rssi >= -55 ? 4 : rssi >= -67 ? 3 : rssi >= -78 ? 2 : rssi >= -88 ? 1 : 0; }

// ---------------- drawing primitives ----------------
void present() {
  if (g == &spr) spr.pushSprite(0, 0);
}

// Fonts: 1 = small, 2 = medium, 4 = large are the generated UI fonts (Fonts.h,
// with accents and Cyrillic); 6 and 7 are the display library's digit fonts.
const GFXfont *uiFont(uint8_t font) {
  return font == 1 ? &kSmallFont : font == 2 ? &kMediumFont : font == 4 ? &kLargeFont : nullptr;
}

void setFont(uint8_t font) {
  const GFXfont *f = uiFont(font);
  if (f) g->setFreeFont(f);
  else g->setTextFont(font);
}

int textW(const char *s, uint8_t font) {
  setFont(font);
  return g->textWidth(s);
}

// x, y and datum as for the library fonts: y is the top of the capitals for the
// T* datums and their middle for the M* datums. (The library would position by
// the tallest accented glyph instead, which moves plain text down.)
void text(const char *s, int x, int y, uint8_t font, uint16_t fg, uint16_t bg = kBg, uint8_t datum = TL_DATUM) {
  g->setTextColor(fg, bg);
  const GFXfont *f = uiFont(font);
  if (!f) {
    g->setTextFont(font);
    g->setTextDatum(datum);
    g->drawString(s, x, y);
    return;
  }
  const int cap = font == 1 ? 8 : font == 2 ? 9 : 14;      // height of a capital letter
  const int top = font == 1 ? 0 : font == 2 ? 3 : 4;       // gap above it in the old cell
  bool middle = datum == ML_DATUM || datum == MC_DATUM || datum == MR_DATUM;
  int base = middle ? y + cap / 2 : y + top + cap;
  uint8_t d = datum == TL_DATUM || datum == ML_DATUM ? L_BASELINE
            : datum == TC_DATUM || datum == MC_DATUM ? C_BASELINE : R_BASELINE;
  g->setFreeFont(f);
  g->setTextDatum(d);
  g->drawString(s, x, base);
#ifdef UI_HOST
  int w = g->textWidth(s);
  int left = d == L_BASELINE ? x : d == C_BASELINE ? x - w / 2 : x - w;
  uiTextHook(s, left, base - cap, w, cap + 2);
#endif
}

// Text that must fit a box (button labels): reported by the host renderer.
void fits(const char *s, uint8_t font, int maxW) {
#ifdef UI_HOST
  uiFitHook(s, textW(s, font), maxW);
#else
  (void)s; (void)font; (void)maxW;
#endif
}

// Up to two centred lines, broken at a space.
void textWrapped(const char *s, int cx, int y, int lineH, int maxW, uint8_t font, uint16_t fg, uint16_t bg = kBg) {
  if (textW(s, font) <= maxW) { text(s, cx, y + lineH / 2, font, fg, bg, MC_DATUM); return; }
  char a[128];
  snprintf(a, sizeof(a), "%s", s);
  int cut = -1;
  for (int i = (int)strlen(a) - 1; i > 0; i--) {
    if (a[i] != ' ') continue;
    a[i] = 0;
    bool ok = textW(a, font) <= maxW;
    a[i] = ' ';
    if (ok) { cut = i; break; }
  }
  if (cut < 0) { text(s, cx, y + lineH / 2, font, fg, bg, MC_DATUM); return; }
  a[cut] = 0;
  text(a, cx, y, font, fg, bg, MC_DATUM);
  text(a + cut + 1, cx, y + lineH, font, fg, bg, MC_DATUM);
}

void titleBar(const char *title, const char *right = nullptr) {
  g->fillRect(0, 0, kW, kH, kBg);
  text(title, 6, 1, 2, kAmber);
  if (right) text(right, kW - 6, 1, 2, kDim, kBg, TR_DATUM);
  g->drawFastHLine(0, 19, kW, kFaint);
}

void footer(const char *hint) {
  text(hint, kW / 2, kH - 10, 1, kDim, kBg, TC_DATUM);
}

void button(const char *label, int x, int y, int w, int h, bool sel, bool marked = false) {
  uint16_t bg = sel ? kAmber : kBg;
  g->fillRoundRect(x, y, w, h, 4, bg);
  g->drawRoundRect(x, y, w, h, 4, sel ? kAmber : marked ? kAmber : kFaint);
  text(label, x + w / 2, y + h / 2, 2, sel ? kOn : marked ? kAmber : kWhite, bg, MC_DATUM);
  fits(label, 2, w - 6);
}

// n bars rising to the right, 6 px apart, standing on yBottom; the first `lit` in colour `on`
void drawBars(int x, int yBottom, int n, int lit, uint16_t on) {
  for (int i = 0; i < n; i++) {
    int h = 4 + i * 3;
    g->fillRect(x + i * 6, yBottom - h, 4, h, i < lit ? on : kFaint);
  }
}

// 5 quality bars, 28 px wide, bottom at y+16
void drawQuality(int x, int y, int q) {
  drawBars(x, y + 16, 5, q, q >= 4 ? kGreen : q == 3 ? kYellow : kOrange);
}

// numbers with the language's decimal separator
void fmtDec(char *buf, size_t n, double v, int decimals) {
  snprintf(buf, n, "%.*f", decimals, v);
  char *dot = strchr(buf, '.');
  if (dot) *dot = T(S_DECIMAL)[0];
}

// counters grow for weeks: keep them short
void fmtCount(char *buf, size_t n, uint32_t v) {
  if (v < 100000UL) { snprintf(buf, n, "%lu", (unsigned long)v); return; }
  if (v >= 100000000UL) { snprintf(buf, n, "%luM", (unsigned long)(v / 1000000UL)); return; } // at most "4294M"
  char num[16];
  fmtDec(num, sizeof(num), v < 10000000UL ? v / 1000.0 : v / 1000000.0, 1);
  snprintf(buf, n, "%s%c", num, v < 10000000UL ? 'k' : 'M');
}

void fmtAge(char *buf, size_t n, uint32_t s) {
  if (s < 120) snprintf(buf, n, T(S_AGE_S_FMT), (unsigned long)s);
  else if (s < 7200) snprintf(buf, n, T(S_AGE_MIN_FMT), (unsigned long)(s / 60));
  else if (s < 172800) snprintf(buf, n, T(S_AGE_H_FMT), (unsigned long)(s / 3600));
  else snprintf(buf, n, T(S_AGE_D_FMT), (unsigned long)(s / 86400));
}

void fmtAccuracy(char *buf, size_t n, int32_t us) {
  char num[16];
  if (us < 10000) { fmtDec(num, sizeof(num), us / 1000.0, 1); snprintf(buf, n, T(S_MS_FMT), num); }
  else if (us < 1000000) { snprintf(num, sizeof(num), "%ld", (long)(us / 1000)); snprintf(buf, n, T(S_MS_FMT), num); }
  else { fmtDec(num, sizeof(num), us / 1e6, 1); snprintf(buf, n, T(S_S_FMT), num); }
}

// Date in the language's own order: {W} weekday {D} day {M} month {Y} year,
// lower case letters = the short names.
void fmtDate(char *buf, size_t n, const char *fmt, const struct tm &tm) {
  size_t o = 0;
  buf[0] = 0;
  for (const char *p = fmt; *p && o + 1 < n; p++) {
    if (p[0] == '{' && p[1] && p[2] == '}') {
      char num[8];
      const char *s = "";
      switch (p[1]) {
        case 'W': s = T(S_DAY_0 + tm.tm_wday); break;
        case 'w': s = T(S_DAYS_0 + tm.tm_wday); break;
        case 'M': s = T(S_MON_0 + tm.tm_mon); break;
        case 'm': s = T(S_MONS_0 + tm.tm_mon); break;
        case 'D': snprintf(num, sizeof(num), "%d", tm.tm_mday); s = num; break;
        case 'Y': snprintf(num, sizeof(num), "%d", tm.tm_year + 1900); s = num; break;
      }
      o += (size_t)snprintf(buf + o, n - o, "%s", s);
      if (o >= n) o = n - 1;
      p += 2;
    } else { buf[o++] = *p; buf[o] = 0; }
  }
}

// ---------------- generic list ----------------
// Row 0 is always T(S_BACK); rows 1..n come from the page's row function.
struct Row {
  char label[72];
  char value[64];
  int8_t bars; // -1 = none, 0..4 = signal bars instead of a value
};
typedef void (*RowFn)(int i, Row &r);
struct ListState { int sel = 0, top = 0; };

constexpr int kRowH = 22, kRowsVisible = 6, kListY = 22;

void drawList(const char *title, const char *right, int n, RowFn fn, ListState &ls) {
  int total = n + 1;
  if (ls.sel >= total) ls.sel = total - 1;
  if (ls.sel < ls.top) ls.top = ls.sel;
  if (ls.sel >= ls.top + kRowsVisible) ls.top = ls.sel - kRowsVisible + 1;
  titleBar(title, right);
  for (int v = 0; v < kRowsVisible && ls.top + v < total; v++) {
    int idx = ls.top + v;
    int y = kListY + v * kRowH;
    bool sel = idx == ls.sel;
    uint16_t bg = sel ? kSel : kBg;
    if (sel) {
      g->fillRect(0, y, kW - 6, kRowH - 1, bg);
      g->fillRect(0, y, 3, kRowH - 1, kAmber);
    }
    Row r;
    r.label[0] = r.value[0] = 0;
    r.bars = -1;
    if (idx == 0) strcpy(r.label, T(S_BACK));
    else fn(idx - 1, r);
    text(r.label, 10, y + 3, 2, sel ? kWhite : idx == 0 ? kDim : kSoft, bg);
    if (r.bars >= 0) drawBars(kW - 36, y + 17, 4, r.bars, kGreen);
    int vx = r.bars >= 0 ? kW - 44 : kW - 12;
    if (r.value[0]) text(r.value, vx, y + 3, 2, sel ? kAmber : kDim, bg, TR_DATUM);
  }
  if (total > kRowsVisible) { // scroll bar
    int trackH = kRowsVisible * kRowH;
    int barH = trackH * kRowsVisible / total;
    int barY = kListY + (trackH - barH) * ls.top / (total - kRowsVisible);
    g->fillRect(kW - 3, kListY, 2, trackH, kFaint);
    g->fillRect(kW - 3, barY, 2, barH, kAmber);
  }
  footer(T(S_HINT_LIST));
}

// Returns -1 nothing, -2 back, >= 0 activated row.
int listInput(int n, ListState &ls, const In &in, bool &dirty) {
  int total = n + 1;
  if (in.turn) {
    ls.sel += in.turn;
    if (ls.sel < 0) ls.sel = 0;
    if (ls.sel >= total) ls.sel = total - 1;
    dirty = true;
  }
  if (in.hold) return -2;
  if (in.click) return ls.sel == 0 ? -2 : ls.sel - 1;
  return -1;
}

// ---------------- page stack ----------------
Page stack[8] = {P_HOME};
int depth = 0;
bool dirty = true;

Page page() { return stack[depth]; }
void push(Page p) { if (depth < 7) stack[++depth] = p; dirty = true; }
void pop() { if (depth > 0) depth--; dirty = true; }
void popTo(Page p) { while (depth > 0 && stack[depth] != p) depth--; dirty = true; }

// ---------------- modal editors ----------------
// Each editor has one context: open*() fills it and pushes the page; on OK the
// page is popped first and then `done` runs, so `done` may open the next page.

// --- shared by the field editors (number, IP, time, locator) ---
// While no field is being changed: turn moves over the n fields and buttons,
// hold leaves the page. True when the one under the cursor was pressed.
bool navFields(int &cur, int n, const In &in) {
  if (in.turn) {
    cur += in.turn;
    if (cur < 0) cur = 0;
    if (cur >= n) cur = n - 1;
    dirty = true;
  }
  if (in.hold) { pop(); return false; }
  return in.click;
}

void okCancel(int y, int cur, int okIdx) { // Cancel is the position after OK
  button(T(S_OK), 60, y, 90, 28, cur == okIdx);
  button(T(S_CANCEL), 170, y, 90, 28, cur == okIdx + 1);
}

// One field as a box: double outline when selected, filled while being changed.
void cell(const char *s, int x, int y, int w, int h, bool sel, bool edit) {
  uint16_t bg = edit ? kAmber : kBg;
  g->fillRoundRect(x, y, w, h, 5, bg);
  g->drawRoundRect(x, y, w, h, 5, sel ? kAmber : kFaint);
  if (sel && !edit) g->drawRoundRect(x + 1, y + 1, w - 2, h - 2, 4, kAmber);
  text(s, x + w / 2, y + h / 2 + 1, 4, edit ? kOn : kWhite, bg, MC_DATUM);
}

// Arrows above and below a value that turning now changes: bases at yUp and yDown.
void arrows(int cx, int yUp, int yDown, int len) {
  g->fillTriangle(cx - 6, yUp, cx + 6, yUp, cx, yUp - len, kAmber);
  g->fillTriangle(cx - 6, yDown, cx + 6, yDown, cx, yDown + len, kAmber);
}

// --- confirm ---
struct { const char *title; char line[128]; int sel; void (*yes)(); } cf;

void openConfirm(const char *title, const char *line, void (*yes)()) {
  cf.title = title;
  snprintf(cf.line, sizeof(cf.line), "%s", line);
  cf.sel = 0;
  cf.yes = yes;
  push(P_CONFIRM);
}

void drawConfirm() {
  titleBar(cf.title);
  textWrapped(cf.line, kW / 2, 46, 20, 300, 2, kWhite);
  button(T(S_NO), 50, 92, 90, 30, cf.sel == 0);
  button(T(S_YES), 180, 92, 90, 30, cf.sel == 1);
  footer(T(S_HINT_CONFIRM));
}

void inputConfirm(const In &in) {
  if (in.turn) { cf.sel = in.turn > 0 ? 1 : 0; dirty = true; }
  if (in.hold) { pop(); return; }
  if (in.click) {
    bool yes = cf.sel == 1;
    void (*fn)() = cf.yes;
    pop();
    if (yes && fn) fn();
  }
}

// --- text (on-screen keyboard) ---
const char *const kKeyPages[4] = {
  "abcdefghijklmnopqrstuvwxyz.-_@",
  "ABCDEFGHIJKLMNOPQRSTUVWXYZ.-_@",
  "1234567890!@#$%^&*()-_=+.,:;/?",
  "~`[]{}\\|'\"<>",
};
const char *specialKey(int i) {
  static const char *const fixed[4] = {"abc", "ABC", "123", "#[]"};
  return i < 4 ? fixed[i] : i == 4 ? T(S_KEY_SPACE) : i == 5 ? T(S_KEY_DEL) : T(S_OK);
}
constexpr int kNSpecial = 7;

struct {
  const char *title;
  char buf[65];
  char orig[65];
  int len, minLen, maxLen;
  int pg, key;
  const char *note;      // transient message instead of the hint line
  void (*done)(const char *);
} tx;

void openText(const char *title, const char *initial, int minLen, int maxLen, void (*done)(const char *)) {
  tx.title = title;
  snprintf(tx.buf, sizeof(tx.buf), "%s", initial);
  snprintf(tx.orig, sizeof(tx.orig), "%s", initial);
  tx.len = (int)strlen(tx.buf);
  tx.minLen = minLen;
  tx.maxLen = maxLen > 64 ? 64 : maxLen;
  tx.pg = 0;
  tx.key = 0;
  tx.note = nullptr;
  tx.done = done;
  push(P_TEXT);
}

void drawText() {
  char cnt[16];
  snprintf(cnt, sizeof(cnt), "%d/%d", tx.len, tx.maxLen);
  titleBar(tx.title, cnt);

  // entry field: the tail of the text that fits, then a cursor
  g->drawRoundRect(4, 23, kW - 8, 22, 3, kFaint);
  setFont(2);
  int start = 0;
  while (g->textWidth(tx.buf + start) > kW - 28) start++;
  text(tx.buf + start, 10, 26, 2, kWhite);
  int cx = 10 + textW(tx.buf + start, 2) + 1;
  g->fillRect(cx, 40, 7, 2, kAmber);
  if (start) text("<", 0, 26, 1, kDim);

  // character keys: 10 per row
  const char *chars = kKeyPages[tx.pg];
  int nChars = (int)strlen(chars);
  for (int i = 0; i < nChars; i++) {
    int x = (i % 10) * 32, y = 49 + (i / 10) * 27;
    bool sel = i == tx.key;
    if (sel) g->fillRoundRect(x + 1, y, 30, 25, 4, kAmber);
    else g->drawRoundRect(x + 1, y, 30, 25, 4, kFaint);
    char c[2] = {chars[i], 0};
    text(c, x + 16, y + 13, 2, sel ? kOn : kWhite, sel ? kAmber : kBg, MC_DATUM);
  }
  // special keys
  static const int sx[kNSpecial + 1] = {0, 40, 80, 120, 160, 222, 270, 320};
  for (int i = 0; i < kNSpecial; i++) {
    bool sel = tx.key == nChars + i;
    button(specialKey(i), sx[i] + 1, 131, sx[i + 1] - sx[i] - 2, 24, sel, i == tx.pg);
  }
  if (tx.note) text(tx.note, kW / 2, kH - 10, 1, kRed, kBg, TC_DATUM);
  else footer(T(S_HINT_TEXT));
}

void textCancelYes() { popTo(P_TEXT); pop(); }

void inputText(const In &in) {
  int nChars = (int)strlen(kKeyPages[tx.pg]);
  int n = nChars + kNSpecial;
  if (in.turn) {
    tx.key = ((tx.key + in.turn) % n + n) % n;
    tx.note = nullptr;
    dirty = true;
  }
  if (in.hold) {
    if (strcmp(tx.buf, tx.orig) != 0) openConfirm(T(S_DISCARD_T), T(S_DISCARD_Q), textCancelYes);
    else pop();
    return;
  }
  if (!in.click) return;
  dirty = true;
  tx.note = nullptr;
  if (tx.key < nChars) {
    if (tx.len < tx.maxLen) { tx.buf[tx.len++] = kKeyPages[tx.pg][tx.key]; tx.buf[tx.len] = 0; }
    else tx.note = T(S_MAXLEN);
    return;
  }
  int sp = tx.key - nChars;
  if (sp < 4) { // switch character page, stay on the same page key
    tx.pg = sp;
    tx.key = (int)strlen(kKeyPages[tx.pg]) + sp;
  } else if (sp == 4) {
    if (tx.len < tx.maxLen) { tx.buf[tx.len++] = ' '; tx.buf[tx.len] = 0; }
  } else if (sp == 5) {
    if (tx.len > 0) tx.buf[--tx.len] = 0;
  } else {
    if (tx.len < tx.minLen) {
      static char msg[96];
      snprintf(msg, sizeof(msg), T(S_MINLEN_FMT), tx.minLen);
      tx.note = msg;
      return;
    }
    static char result[65];
    strcpy(result, tx.buf);
    void (*fn)(const char *) = tx.done;
    pop();
    if (fn) fn(result);
  }
}

// --- number, digit by digit ---
// Turn picks a digit (or OK / Cancel); press a digit, then turning adds or
// subtracts that place value, so carries and the sign take care of themselves.
struct {
  const char *title, *unit;
  int32_t v, lo, hi;
  int digits;
  int cur;        // 0..digits-1 = digit (0 = most significant), digits = OK, digits+1 = Cancel
  bool editing;
  void (*done)(int32_t);
} nm;

void openNumber(const char *title, const char *unit, int32_t v, int32_t lo, int32_t hi, void (*done)(int32_t)) {
  nm.title = title;
  nm.unit = unit;
  nm.v = v;
  nm.lo = lo;
  nm.hi = hi;
  int32_t m = abs(lo) > abs(hi) ? abs(lo) : abs(hi);
  nm.digits = 1;
  while (m >= 10) { m /= 10; nm.digits++; }
  nm.cur = nm.digits > 2 ? nm.digits - 3 : 0; // start on the hundreds
  nm.editing = false;
  nm.done = done;
  push(P_NUM);
}

int32_t placeValue(int digitIdx) {
  int32_t p = 1;
  for (int i = nm.digits - 1; i > digitIdx; i--) p *= 10;
  return p;
}

void drawNumber() {
  char range[40];
  snprintf(range, sizeof(range), "%ld .. %ld", (long)nm.lo, (long)nm.hi);
  titleBar(nm.title, range);

  const int cellW = 34;
  int cells = nm.digits + 1; // sign + digits
  int unitW = textW(nm.unit, 4) + 8;
  int x0 = (kW - cells * cellW - unitW) / 2;
  int32_t a = abs(nm.v);
  if (nm.v < 0) text("-", x0 + cellW / 2, 58, 6, kWhite, kBg, MC_DATUM);
  for (int i = 0; i < nm.digits; i++) {
    int d = (int)((a / placeValue(i)) % 10);
    char c[2] = {(char)('0' + d), 0};
    int x = x0 + (i + 1) * cellW;
    bool sel = nm.cur == i;
    bool edit = sel && nm.editing;
    text(c, x + cellW / 2, 58, 6, edit ? kAmber : kWhite, kBg, MC_DATUM);
    if (sel) g->fillRect(x + 3, 86, cellW - 6, 3, kAmber);
    if (edit) arrows(x + cellW / 2, 30, 93, 7); // this digit is live
  }
  text(nm.unit, x0 + cells * cellW + 8, 62, 4, kDim, kBg, ML_DATUM);

  okCancel(110, nm.cur, nm.digits);
  footer(nm.editing ? T(S_HINT_NUM_EDIT) : T(S_HINT_NUM));
}

void inputNumber(const In &in) {
  if (nm.editing) {
    if (in.turn) {
      int64_t v = (int64_t)nm.v + (int64_t)in.turn * placeValue(nm.cur);
      if (v < nm.lo) v = nm.lo;
      if (v > nm.hi) v = nm.hi;
      nm.v = (int32_t)v;
      dirty = true;
    }
    if (in.click || in.hold) { nm.editing = false; dirty = true; }
    return;
  }
  if (!navFields(nm.cur, nm.digits + 2, in)) return;
  if (nm.cur < nm.digits) { nm.editing = true; dirty = true; }
  else if (nm.cur == nm.digits) {
    int32_t v = nm.v;
    void (*fn)(int32_t) = nm.done;
    pop();
    if (fn) fn(v);
  } else pop();
}

// --- slider (small ranges, applied live) ---
struct {
  const char *title;
  int32_t v, orig, lo, hi, step;
  void (*live)(int32_t);           // applied while turning (and on cancel, with the old value)
  void (*done)(int32_t);           // persist
  void (*extra)(char *buf, size_t n); // optional live read-out under the bar
} sl;

void openSlider(const char *title, int32_t v, int32_t lo, int32_t hi, int32_t step, void (*live)(int32_t),
                void (*done)(int32_t), void (*extra)(char *, size_t) = nullptr) {
  sl.title = title;
  sl.v = sl.orig = v;
  sl.lo = lo;
  sl.hi = hi;
  sl.step = step;
  sl.live = live;
  sl.done = done;
  sl.extra = extra;
  push(P_SLIDER);
}

void drawSlider() {
  titleBar(sl.title);
  char v[16];
  snprintf(v, sizeof(v), "%ld", (long)sl.v);
  text(v, kW / 2, 56, 6, kWhite, kBg, MC_DATUM);
  const int bx = 30, bw = 260;
  g->drawRoundRect(bx, 92, bw, 12, 3, kDim);
  int fill = (int)((int64_t)(bw - 4) * (sl.v - sl.lo) / (sl.hi - sl.lo));
  g->fillRoundRect(bx + 2, 94, fill, 8, 2, kAmber);
  char lo[12], hi[12];
  snprintf(lo, sizeof(lo), "%ld", (long)sl.lo);
  snprintf(hi, sizeof(hi), "%ld", (long)sl.hi);
  text(lo, bx, 108, 1, kDim);
  text(hi, bx + bw, 108, 1, kDim, kBg, TR_DATUM);
  if (sl.extra) {
    char e[96];
    sl.extra(e, sizeof(e));
    text(e, kW / 2, 130, 2, kDim, kBg, MC_DATUM);
  }
  footer(T(S_HINT_SLIDER));
}

void inputSlider(const In &in) {
  if (in.turn) {
    int32_t v = sl.v + in.turn * sl.step * (in.fast ? 3 : 1);
    if (v < sl.lo) v = sl.lo;
    if (v > sl.hi) v = sl.hi;
    if (v != sl.v) { sl.v = v; if (sl.live) sl.live(v); }
    dirty = true;
  }
  if (in.hold) {
    if (sl.live && sl.v != sl.orig) sl.live(sl.orig);
    pop();
    return;
  }
  if (in.click) {
    int32_t v = sl.v;
    void (*fn)(int32_t) = sl.done;
    pop();
    if (fn) fn(v);
  }
}

// --- IPv4 address, octet by octet ---
struct {
  const char *title;
  uint8_t o[4];
  int cur;       // 0..3 octet, 4 OK, 5 Cancel
  bool editing;
  void (*done)(uint32_t);
} ipe;

void openIp(const char *title, uint32_t v, void (*done)(uint32_t)) {
  ipe.title = title;
  for (int i = 0; i < 4; i++) ipe.o[i] = (uint8_t)(v >> (24 - 8 * i));
  ipe.cur = 0;
  ipe.editing = false;
  ipe.done = done;
  push(P_IP);
}

void drawIp() {
  titleBar(ipe.title);
  const int w = 62, gap = 12, x0 = (kW - 4 * w - 3 * gap) / 2, y = 40, h = 38;
  for (int i = 0; i < 4; i++) {
    int x = x0 + i * (w + gap);
    char c[6];
    snprintf(c, sizeof(c), "%u", ipe.o[i]);
    cell(c, x, y, w, h, ipe.cur == i, ipe.cur == i && ipe.editing);
    if (i < 3) g->fillCircle(x + w + gap / 2, y + h - 8, 2, kDim);
  }
  okCancel(100, ipe.cur, 4);
  footer(ipe.editing ? T(S_HINT_IP_EDIT) : T(S_HINT_FIELD));
}

void inputIp(const In &in) {
  if (ipe.editing) {
    if (in.turn) {
      int v = ipe.o[ipe.cur] + in.turn * (in.fast ? 10 : 1);
      if (v < 0) v = 0;
      if (v > 255) v = 255;
      ipe.o[ipe.cur] = (uint8_t)v;
      dirty = true;
    }
    if (in.click || in.hold) { // move on to the next field: four octets in a row is the usual job
      ipe.editing = false;
      if (in.click) ipe.cur++;
      dirty = true;
    }
    return;
  }
  if (!navFields(ipe.cur, 6, in)) return;
  if (ipe.cur < 4) { ipe.editing = true; dirty = true; }
  else if (ipe.cur == 4) {
    uint32_t v = ((uint32_t)ipe.o[0] << 24) | ((uint32_t)ipe.o[1] << 16) | ((uint32_t)ipe.o[2] << 8) | ipe.o[3];
    void (*fn)(uint32_t) = ipe.done;
    pop();
    if (fn) fn(v);
  } else pop();
}

// --- time of day, hours then minutes ---
struct {
  const char *title;
  int f[2];      // hour, minute
  int cur;       // 0 hour, 1 minute, 2 OK, 3 Cancel
  bool editing;
  void (*done)(int hour, int minute);
} te;

void openTime(const char *title, int hour, int minute, void (*done)(int, int)) {
  te.title = title;
  te.f[0] = hour;
  te.f[1] = minute;
  te.cur = 0;
  te.editing = true; // straight into the hours: that is what the user came for
  te.done = done;
  push(P_TIME);
}

void drawTime() {
  titleBar(te.title);
  for (int i = 0; i < 2; i++) {
    int x = i == 0 ? 78 : 176, w = 70, y = 28, h = 62;
    bool sel = te.cur == i, edit = sel && te.editing;
    g->drawRoundRect(x, y, w, h, 6, sel ? kAmber : kFaint);
    if (sel) g->drawRoundRect(x + 1, y + 1, w - 2, h - 2, 5, kAmber);
    char c[4];
    snprintf(c, sizeof(c), "%02d", te.f[i]);
    text(c, x + w / 2, y + h / 2 + 1, 6, edit ? kAmber : kWhite, kBg, MC_DATUM);
    if (edit) arrows(x + w / 2, y - 2, y + h + 2, 6);
  }
  g->fillCircle(162, 50, 3, kDim);
  g->fillCircle(162, 68, 3, kDim);
  okCancel(110, te.cur, 2);
  footer(te.editing ? T(S_HINT_NEXT) : T(S_HINT_FIELD));
}

void inputTime(const In &in) {
  if (te.editing) {
    if (in.turn) {
      int mod = te.cur == 0 ? 24 : 60;
      te.f[te.cur] = ((te.f[te.cur] + in.turn * (in.fast && te.cur == 1 ? 5 : 1)) % mod + mod) % mod;
      dirty = true;
    }
    if (in.click) { // hours -> minutes -> OK
      te.cur++;
      te.editing = te.cur == 1;
      dirty = true;
    } else if (in.hold) { te.editing = false; dirty = true; }
    return;
  }
  if (!navFields(te.cur, 4, in)) return;
  if (te.cur < 2) { te.editing = true; dirty = true; }
  else if (te.cur == 2) {
    int h = te.f[0], m = te.f[1];
    void (*fn)(int, int) = te.done;
    pop();
    if (fn) fn(h, m);
  } else pop();
}

// --- Maidenhead locator, character by character ---
// Each cell only offers what is allowed there (A-R, 0-9, A-X), so the result
// is always a valid locator.
struct {
  char c[7];
  int cur;       // 0..5 character, 6 OK, 7 Cancel
  bool editing;
} le;

void openLocator() {
  snprintf(le.c, sizeof(le.c), "%s", eczas::locator());
  le.cur = 0;
  le.editing = false;
  push(P_LOC);
}

void locRange(int i, char &lo, int &n) {
  if (i < 2) { lo = 'A'; n = 18; }
  else if (i < 4) { lo = '0'; n = 10; }
  else { lo = 'A'; n = 24; }
}

void drawLocator() {
  titleBar(T(S_LOC_T), T(S_LOC_SUB));
  const int w = 40, gap = 6, x0 = (kW - 6 * w - 5 * gap - 12) / 2, y = 30, h = 40;
  for (int i = 0; i < 6; i++) {
    int x = x0 + i * (w + gap) + (i >= 2 ? 6 : 0) + (i >= 4 ? 6 : 0);
    char s[2] = {le.c[i], 0};
    cell(s, x, y, w, h, le.cur == i, le.cur == i && le.editing);
  }
  char info[128];
  float km = eczas::locatorDistanceKm(le.c);
  snprintf(info, sizeof(info), T(S_LOC_DIST_FMT), km);
  text(info, kW / 2, 82, 1, kDim, kBg, TC_DATUM);
  snprintf(info, sizeof(info), T(S_LOC_TIME_FMT), km / eczas::kKmPerUs);
  text(info, kW / 2, 94, 1, kDim, kBg, TC_DATUM);
  okCancel(112, le.cur, 6);
  footer(le.editing ? T(S_HINT_NEXT) : T(S_HINT_FIELD));
}

void inputLocator(const In &in) {
  if (le.editing) {
    if (in.turn) {
      char lo;
      int n;
      locRange(le.cur, lo, n);
      le.c[le.cur] = (char)(lo + (((le.c[le.cur] - lo + in.turn) % n) + n) % n);
      dirty = true;
    }
    if (in.click) { le.cur++; le.editing = le.cur < 6; dirty = true; }
    else if (in.hold) { le.editing = false; dirty = true; }
    return;
  }
  if (!navFields(le.cur, 8, in)) return;
  if (le.cur < 6) { le.editing = true; dirty = true; }
  else {
    if (le.cur == 6) eczas::setLocator(le.c);
    pop();
  }
}

// ---------------- clock ----------------
int64_t utcNowUs() {
  uint64_t now = (uint64_t)esp_timer_get_time();
  return (int64_t)now + discipline::offsetAtUs(now);
}

// Local time in the chosen zone; false while the clock is not set.
bool localNow(struct tm &tm) {
  if (discipline::state() != discipline::State::Locked) return false;
  time_t t = (time_t)(utcNowUs() / 1000000LL);
  localtime_r(&t, &tm);
  return true;
}

// ---------------- settings actions ----------------
void applyBacklight(int32_t v) { backlight = (uint8_t)v; ledcWrite(PIN_LCD_BL, backlight); }
void saveBacklight(int32_t v) { applyBacklight(v); prefs::putInt("bl", v); }

void applyVolume(int32_t v) { radio::setVolume((uint8_t)v); }
void saveVolume(int32_t v) { applyVolume(v); prefs::putInt("adcvol", v); }
void volumeExtra(char *buf, size_t n) {
  capture::Stats cs = capture::stats();
  int span = cs.rawMax - cs.rawMin;
  int o = snprintf(buf, n, T(S_ADC_SWING_FMT), span);
  if ((cs.rawMax > 4000 || (cs.rawMin < 60 && span > 0)) && o > 0 && (size_t)o < n) snprintf(buf + o, n - o, "  %s", T(S_CLIPPING));
}

void saveCal(int32_t v) { eczas::setCalUs(v); }
void doRestart() { ESP.restart(); }

// Reboot into the ROM USB bootloader, for flashing with no BOOT button and even
// if the firmware's own USB port is not working.
void doBootloader() { usb_persist_restart(RESTART_BOOTLOADER); }

// ---------------- WiFi pages ----------------
wifimgr::ScanResult scanList[20];
int scanCount = 0;
ListState scanLs, wifiLs, menuLs;
char pendingSsid[33];

void pskDone(const char *psk) {
  wifimgr::setCredentials(pendingSsid, psk);
  popTo(P_WIFI);
  wifiLs.sel = 1; // the status row: watch it connect
}

void askPassword(const char *ssid) {
  snprintf(pendingSsid, sizeof(pendingSsid), "%s", ssid);
  static char title[96];
  snprintf(title, sizeof(title), T(S_PASSWORD_FMT), ssid);
  openText(title, "", 8, 63, pskDone);
}

void ssidDone(const char *ssid) {
  snprintf(pendingSsid, sizeof(pendingSsid), "%s", ssid);
  static char q[128];
  snprintf(q, sizeof(q), T(S_HIDDEN_Q_FMT), ssid);
  openConfirm(T(S_HIDDEN_T), q, [] { askPassword(pendingSsid); });
  // Yes goes on to the password and is the likely answer: start on it. No
  // returns to the list of networks.
  cf.sel = 1;
}

void runScan() {
  titleBar(T(S_WIFI_NETS));
  text(T(S_SCANNING), kW / 2, 80, 4, kDim, kBg, MC_DATUM);
  present();
  scanCount = wifimgr::scan(scanList, 20);
  scanLs = ListState();
  if (scanCount) scanLs.sel = 1;
  flushInput();
  dirty = true;
}

void scanRow(int i, Row &r) {
  if (i < scanCount) {
    snprintf(r.label, sizeof(r.label), "%.28s", scanList[i].ssid);
    r.bars = (int8_t)rssiBars(scanList[i].rssi);
    if (scanList[i].open) strcpy(r.value, T(S_OPEN));
  } else if (i == scanCount) strcpy(r.label, T(S_SCAN_AGAIN));
  else strcpy(r.label, T(S_HIDDEN_ROW));
}

void inputScan(const In &in) {
  int a = listInput(scanCount + 2, scanLs, in, dirty);
  if (a == -2) { pop(); return; }
  if (a < 0) return;
  if (a < scanCount) {
    if (scanList[a].open) {
      wifimgr::setCredentials(scanList[a].ssid, "");
      popTo(P_WIFI);
      wifiLs.sel = 1;
    } else askPassword(scanList[a].ssid);
  } else if (a == scanCount) runScan();
  else openText(T(S_SSID_T), "", 1, 32, ssidDone);
}

// WiFi menu rows; the address rows exist only in static mode.
WRow wifiRows[12];
int wifiRowCount = 0;

void buildWifiRows() {
  wifimgr::IpConfig c = wifimgr::ipConfig();
  int n = 0;
  wifiRows[n++] = W_STATUS;
  wifiRows[n++] = W_NETWORK;
  if (wifimgr::hasCredentials()) wifiRows[n++] = W_PASSWORD;
  wifiRows[n++] = W_MODE;
  if (!c.dhcp) { wifiRows[n++] = W_IP; wifiRows[n++] = W_MASK; wifiRows[n++] = W_GW; wifiRows[n++] = W_DNS; }
  wifiRows[n++] = W_PSAVE;
  if (wifimgr::hasCredentials()) wifiRows[n++] = W_FORGET;
  wifiRowCount = n;
}

void wifiRow(int i, Row &r) {
  wifimgr::IpConfig c = wifimgr::ipConfig();
  switch (wifiRows[i]) {
    case W_STATUS:
      strcpy(r.label, T(S_STATUS));
      wifiValue(r.value, sizeof(r.value));
      break;
    case W_NETWORK:
      strcpy(r.label, T(S_NETWORK));
      snprintf(r.value, sizeof(r.value), "%.22s", wifimgr::hasCredentials() ? wifimgr::ssid() : T(S_CHOOSE));
      break;
    case W_PASSWORD: strcpy(r.label, T(S_CHANGE_PW)); break;
    case W_MODE:
      strcpy(r.label, T(S_ADDRESS));
      strcpy(r.value, c.dhcp ? T(S_DHCP_AUTO) : T(S_STATIC));
      break;
    case W_IP: snprintf(r.label, sizeof(r.label), "  %s", T(S_IP)); fmtIp(r.value, sizeof(r.value), c.ip); break;
    case W_MASK: snprintf(r.label, sizeof(r.label), "  %s", T(S_MASK)); fmtIp(r.value, sizeof(r.value), c.mask); break;
    case W_GW: snprintf(r.label, sizeof(r.label), "  %s", T(S_GW)); fmtIp(r.value, sizeof(r.value), c.gw); break;
    case W_DNS: snprintf(r.label, sizeof(r.label), "  %s", T(S_DNS)); fmtIp(r.value, sizeof(r.value), c.dns); break;
    case W_PSAVE:
      strcpy(r.label, T(S_PSAVE));
      strcpy(r.value, wifimgr::powerSave() ? T(S_PSAVE_ON) : T(S_PSAVE_OFF));
      break;
    case W_FORGET: strcpy(r.label, T(S_FORGET)); break;
  }
}

void setCfgField(int which, uint32_t v) {
  wifimgr::IpConfig c = wifimgr::ipConfig();
  if (which == 0) c.ip = v;
  else if (which == 1) c.mask = v;
  else if (which == 2) c.gw = v;
  else c.dns = v;
  wifimgr::setIpConfig(c);
}

int infoPage = 0;

void inputWifi(const In &in) {
  buildWifiRows();
  int a = listInput(wifiRowCount, wifiLs, in, dirty);
  if (a == -2) { pop(); return; }
  if (a < 0) return;
  wifimgr::IpConfig c = wifimgr::ipConfig();
  switch (wifiRows[a]) {
    case W_STATUS: infoPage = 2; push(P_INFO); break;
    case W_NETWORK: push(P_SCAN); runScan(); break;
    case W_PASSWORD: askPassword(wifimgr::ssid()); break;
    case W_MODE:
      if (c.dhcp) { // going static: start from what DHCP handed out, if anything
        if (wifimgr::curIp()) { c.ip = wifimgr::curIp(); c.mask = wifimgr::curMask(); c.gw = wifimgr::curGw(); c.dns = wifimgr::curDns(); }
        c.dhcp = false;
      } else c.dhcp = true;
      wifimgr::setIpConfig(c);
      dirty = true;
      break;
    case W_IP: openIp(T(S_IP), c.ip, [](uint32_t v) { setCfgField(0, v); }); break;
    case W_MASK: openIp(T(S_MASK), c.mask, [](uint32_t v) { setCfgField(1, v); }); break;
    case W_GW: openIp(T(S_GW), c.gw, [](uint32_t v) { setCfgField(2, v); }); break;
    case W_DNS: openIp(T(S_DNS), c.dns, [](uint32_t v) { setCfgField(3, v); }); break;
    case W_PSAVE: wifimgr::setPowerSave(!wifimgr::powerSave()); dirty = true; break;
    case W_FORGET: {
      static char q[128];
      snprintf(q, sizeof(q), T(S_FORGET_Q_FMT), wifimgr::ssid());
      openConfirm(T(S_WIFI_T), q, [] { wifimgr::forget(); wifiLs.sel = 0; });
      break;
    }
  }
}

// ---------------- time zone ----------------
ListState zoneLs;

void zoneRow(int i, Row &r) {
  snprintf(r.label, sizeof(r.label), "%s", zoneName(i));
  if (i == zoneIdx) strcpy(r.value, T(S_SELECTED));
}

void inputZone(const In &in) {
  int a = listInput(kZoneCount, zoneLs, in, dirty);
  if (a == -2) { pop(); return; }
  if (a < 0) return;
  zoneIdx = a;
  applyZone();
  prefs::putInt("zone", zoneIdx);
  pop();
}

// ---------------- language ----------------
ListState langLs;

void langRow(int i, Row &r) {
  snprintf(r.label, sizeof(r.label), "%s", langName(i)); // each in its own language
  if (i == language()) strcpy(r.value, T(S_SELECTED));
}

void inputLang(const In &in) {
  int a = listInput(kLangCount, langLs, in, dirty);
  if (a == -2) { pop(); return; }
  if (a < 0) return;
  setLanguage(a);
  prefs::putInt("lang", a);
  pop();
}

// ---------------- colour scheme ----------------
// Turning previews the scheme on the list itself; press keeps it, back restores.
ListState themeLs;
int themeSaved = 0;

void themeRow(int i, Row &r) {
  snprintf(r.label, sizeof(r.label), "%s", kThemes[i].name);
  if (i == themeSaved) strcpy(r.value, T(S_SELECTED));
}

void inputTheme(const In &in) {
  int a = listInput(kThemeCount, themeLs, in, dirty);
  if (a == -2) { applyTheme(themeSaved); pop(); return; }
  if (in.turn) applyTheme(themeLs.sel >= 1 ? themeLs.sel - 1 : themeSaved);
  if (a < 0) return;
  applyTheme(a);
  themeSaved = a;
  prefs::putInt("theme", a);
  pop();
}

// ---------------- alarms ----------------
ListState alarmsLs, alarmLs;
int alarmEdit = 0;

void alarmsRow(int i, Row &r) {
  if (i == alarmclock::kCount) {
    strcpy(r.label, T(S_SOUND_ROW));
    snprintf(r.value, sizeof(r.value), T(S_VOLUME_FMT), alarmclock::volume());
    return;
  }
  alarmclock::Alarm a = alarmclock::get(i);
  snprintf(r.label, sizeof(r.label), "%02d:%02d   %s", a.hour, a.minute, T(S_REPEAT_0 + a.repeat));
  strcpy(r.value, a.enabled ? T(S_ON) : T(S_OFF));
}

void inputAlarms(const In &in) {
  int a = listInput(alarmclock::kCount + 1, alarmsLs, in, dirty);
  if (a == -2) { pop(); return; }
  if (a < 0) return;
  if (a == alarmclock::kCount) { alarmclock::test(); return; }
  alarmEdit = a;
  alarmLs = ListState();
  alarmLs.sel = 1;
  push(P_ALARM);
}

enum ARow : uint8_t { A_ENABLED, A_TIME, A_REPEAT, A_COUNT };

void alarmRow(int i, Row &r) {
  alarmclock::Alarm a = alarmclock::get(alarmEdit);
  switch (i) {
    case A_ENABLED: strcpy(r.label, T(S_ALARM)); strcpy(r.value, a.enabled ? T(S_ON) : T(S_OFF)); break;
    case A_TIME: strcpy(r.label, T(S_TIME)); snprintf(r.value, sizeof(r.value), "%02d:%02d", a.hour, a.minute); break;
    case A_REPEAT: strcpy(r.label, T(S_REPEAT)); snprintf(r.value, sizeof(r.value), "%s", T(S_REPEAT_0 + a.repeat)); break;
  }
}

void inputAlarm(const In &in) {
  int sel = listInput(A_COUNT, alarmLs, in, dirty);
  if (sel == -2) { pop(); return; }
  if (sel < 0) return;
  alarmclock::Alarm a = alarmclock::get(alarmEdit);
  dirty = true;
  switch (sel) {
    case A_ENABLED: a.enabled = !a.enabled; alarmclock::set(alarmEdit, a); break;
    case A_TIME:
      openTime(T(S_ALARM_TIME_T), a.hour, a.minute, [](int h, int m) {
        alarmclock::Alarm b = alarmclock::get(alarmEdit);
        b.hour = (uint8_t)h;
        b.minute = (uint8_t)m;
        b.enabled = 1; // setting a time means wanting the alarm
        alarmclock::set(alarmEdit, b);
      });
      break;
    case A_REPEAT: a.repeat = (uint8_t)((a.repeat + 1) % alarmclock::kRepeatCount); alarmclock::set(alarmEdit, a); break;
  }
}

void drawRinging() {
  bool blink = (millis() / 400) % 2;
  g->fillRect(0, 0, kW, kH, blink ? kAmber : kBg);
  uint16_t fg = blink ? kOn : kAmber, bg = blink ? kAmber : kBg;
  int idx = alarmclock::ringingIndex();
  char t[48] = "";
  text(idx < 0 ? T(S_RING_TEST) : T(S_RING_ALARM), kW / 2, 34, 4, fg, bg, MC_DATUM);
  if (idx >= 0) {
    alarmclock::Alarm a = alarmclock::get(idx);
    snprintf(t, sizeof(t), "%02d:%02d", a.hour, a.minute);
    text(t, kW / 2, 84, 7, fg, bg, MC_DATUM);
  }
  else {
    snprintf(t, sizeof(t), T(S_VOLUME_FMT), alarmclock::volume());
    text(t, kW / 2, 78, 4, fg, bg, MC_DATUM);
    text(T(S_RING_TURN), kW / 2, 106, 2, fg, bg, MC_DATUM);
  }
  text(T(S_RING_STOP), kW / 2, 142, 4, fg, bg, MC_DATUM);
}

// ---------------- main menu ----------------

void menuRow(int i, Row &r) {
  switch (i) {
    case M_WIFI:
      strcpy(r.label, T(S_M_WIFI));
      wifiValue(r.value, sizeof(r.value));
      break;
    case M_LOC:
      strcpy(r.label, T(S_LOC_T));
      snprintf(r.value, sizeof(r.value), T(S_LOC_VAL_FMT), eczas::locator(), eczas::distanceKm());
      break;
    case M_CAL:
      strcpy(r.label, T(S_M_CAL));
      snprintf(r.value, sizeof(r.value), T(S_US_FMT), (long)eczas::calUs());
      break;
    case M_ROT:
      strcpy(r.label, T(S_M_ROT));
      snprintf(r.value, sizeof(r.value), T(rotation & 1 ? S_ROT_PORTRAIT_FMT : S_ROT_FMT), rotation * 90);
      break;
    case M_VOL:
      strcpy(r.label, T(S_M_VOL));
      snprintf(r.value, sizeof(r.value), "%d", radio::volume());
      break;
    case M_BL:
      strcpy(r.label, T(S_M_BL));
      snprintf(r.value, sizeof(r.value), "%d", backlight);
      break;
    case M_ALARMS: {
      strcpy(r.label, T(S_M_ALARMS));
      int on = 0;
      for (int k = 0; k < alarmclock::kCount; k++) on += alarmclock::get(k).enabled;
      if (on) snprintf(r.value, sizeof(r.value), T(S_ALARMS_ON_FMT), on);
      else strcpy(r.value, T(S_OFF));
      break;
    }
    case M_ZONE:
      strcpy(r.label, T(S_M_ZONE));
      snprintf(r.value, sizeof(r.value), "%.24s", zoneName(zoneIdx));
      break;
    case M_LANG:
      strcpy(r.label, T(S_M_LANG));
      snprintf(r.value, sizeof(r.value), "%s", langName(language()));
      break;
    case M_THEME:
      strcpy(r.label, T(S_M_THEME));
      snprintf(r.value, sizeof(r.value), "%s", kThemes[themeIdx].name);
      break;
    case M_INFO: strcpy(r.label, T(S_M_INFO)); break;
    case M_RESTART: strcpy(r.label, T(S_M_RESTART)); break;
    case M_FLASH: strcpy(r.label, T(S_M_FLASH)); break;
  }
}

void inputMenu(const In &in) {
  int a = listInput(M_COUNT, menuLs, in, dirty);
  if (a == -2) { pop(); return; }
  switch (a) {
    case M_WIFI: wifiLs = ListState(); wifiLs.sel = 1; push(P_WIFI); break;
    case M_LOC: openLocator(); break;
    case M_CAL: openNumber(T(S_M_CAL), "\xC2\xB5s", eczas::calUs(), eczas::kCalMinUs, eczas::kCalMaxUs, saveCal); break;
    case M_ROT:
      rotation = (uint8_t)((rotation + 1) & 3);
      prefs::putInt("rot", rotation);
      dirty = true;
      break;
    case M_VOL: openSlider(T(S_VOL_T), radio::volume(), 30, 63, 1, applyVolume, saveVolume, volumeExtra); break;
    case M_BL: openSlider(T(S_M_BL), backlight, 10, 255, 5, applyBacklight, saveBacklight); break;
    case M_ALARMS: alarmsLs = ListState(); alarmsLs.sel = 1; push(P_ALARMS); break;
    case M_ZONE: zoneLs = ListState(); zoneLs.sel = zoneIdx + 1; push(P_ZONE); break;
    case M_LANG: langLs = ListState(); langLs.sel = language() + 1; push(P_LANG); break;
    case M_THEME: themeSaved = themeIdx; themeLs = ListState(); themeLs.sel = themeIdx + 1; push(P_THEME); break;
    case M_INFO: infoPage = 0; push(P_INFO); break;
    case M_RESTART: openConfirm(T(S_M_RESTART), T(S_RESTART_Q), doRestart); break;
    case M_FLASH: openConfirm(T(S_FLASH_T), T(S_FLASH_Q), doBootloader); break;
    default: break;
  }
}

struct HomeState {
  bool haveTime;
  struct tm tm;
  const char *badge;   // LOCKED, HOLDOVER, ...
  uint16_t badgeColor;
  char line1[64];      // locked: accuracy; otherwise what the receiver is waiting for
  char line2[64];      // locked: age of the last frame
  char wide[128];       // both on one line
  bool accuracy;       // line1 is a +/- value
  int quality;
  char alarm[8];       // next alarm "07:00" or empty
};
void homeState(HomeState &h);

// ---------------- info pages ----------------
constexpr int kInfoPages = 5;
const Str kInfoTitles[kInfoPages] = {S_I_RX, S_I_CLOCK, S_I_NET, S_I_SYS, S_I_ABOUT};

int infoY;
void infoLine(const char *label, const char *value) {
  text(label, 8, infoY, 2, kDim);
  text(value, 118, infoY, 2, kWhite);
  infoY += 19;
}

void drawInfo() {
  char right[8], v[96];
  snprintf(right, sizeof(right), "%d/%d", infoPage + 1, kInfoPages);
  titleBar(T(kInfoTitles[infoPage]), right);
  infoY = 23;
  eczas::Stats es = eczas::stats();
  if (infoPage == 0) {
    char n1[24], n2[24];
    snprintf(v, sizeof(v), "%s", T(S_Q_0 + eczas::quality()));
    infoLine(T(S_IL_SIGNAL), v);
    { char hz[16]; fmtDec(hz, sizeof(hz), es.toneHz, 2); snprintf(v, sizeof(v), "%s Hz  (%.0f dB SNR)", hz, es.snrDb); }
    infoLine(T(S_IL_TONE), v);
    fmtCount(n1, sizeof(n1), es.retunes);
    snprintf(v, sizeof(v), T(S_LOCK_FMT), (int)(es.coherence * 100.0f + 0.5f), n1);
    infoLine(T(S_IL_LOCK), v);
    fmtCount(n1, sizeof(n1), es.framesOk);
    fmtCount(n2, sizeof(n2), es.framesAided);
    snprintf(v, sizeof(v), T(S_FRAMES_FMT), n1, n2);
    infoLine(T(S_IL_FRAMES), v);
    fmtCount(n1, sizeof(n1), es.framesBad);
    fmtCount(n2, sizeof(n2), es.framesOther);
    snprintf(v, sizeof(v), T(S_LOST_FMT), n1, n2);
    infoLine(T(S_IL_LOST), v);
    snprintf(v, sizeof(v), T(S_LASTDEC_FMT), es.lastPeak, es.marginDb, es.lastRsCorr);
    infoLine(T(S_IL_LASTDEC), v);
    snprintf(v, sizeof(v), T(S_MATCH_FMT), (int)(es.lastMatch * 100.0f + 0.5f));
    infoLine(T(S_IL_LASTAID), v);
  } else if (infoPage == 1) {
    discipline::Stats ds = discipline::stats();
    serialout::Stats ss = serialout::stats();
    ntpserver::Stats ns = ntpserver::stats();
    char n1[24], n2[24];
    uint32_t age = discipline::lastFrameAgeS();
    HomeState hs;
    homeState(hs);
    if (age == UINT32_MAX) snprintf(v, sizeof(v), "%s", hs.badge);
    else { fmtAge(n1, sizeof(n1), age); snprintf(v, sizeof(v), T(S_STATE_AGE_FMT), hs.badge, n1); }
    infoLine(T(S_IL_STATE), v);
    int32_t est = discipline::estErrorUs();
    if (est < 0) strcpy(v, "-");
    else { fmtAccuracy(n1, sizeof(n1), est); snprintf(v, sizeof(v), T(S_ACC_FMT), n1); }
    infoLine(T(S_IL_ACC), v);
    fmtCount(n1, sizeof(n1), ds.steps);
    snprintf(v, sizeof(v), T(S_CORR_FMT), (long)ds.lastErrUs, n1);
    infoLine(T(S_IL_CORR), v);
    { char pm[16]; double ppm = discipline::ppm(); fmtDec(pm, sizeof(pm), ppm < 0 ? -ppm : ppm, 2); snprintf(v, sizeof(v), "%c%s ppm", ppm < 0 ? '-' : '+', pm); }
    infoLine(T(S_IL_XTAL), v);
    snprintf(v, sizeof(v), "%ld + %ld \xC2\xB5s  (%.0f km)", (long)eczas::calUs(), (long)eczas::propUs(), eczas::distanceKm());
    infoLine(T(S_IL_DELAY), v);
    fmtCount(n1, sizeof(n1), ss.pps);
    snprintf(v, sizeof(v), T(S_PPS_FMT), n1, (long)ss.lastEdgeErrUs);
    infoLine(T(S_IL_PPS), v);
    fmtCount(n1, sizeof(n1), ns.served);
    fmtCount(n2, sizeof(n2), ns.requests);
    snprintf(v, sizeof(v), T(S_NTP_FMT), n1, n2);
    infoLine("NTP", v);
  } else if (infoPage == 2) {
    bool up = wifimgr::state() == wifimgr::State::Connected;
    wifimgr::IpConfig c = wifimgr::ipConfig();
    snprintf(v, sizeof(v), "%.26s", wifimgr::hasCredentials() ? wifimgr::ssid() : "-");
    infoLine(T(S_NETWORK), v);
    if (up) snprintf(v, sizeof(v), T(S_CONN_FMT), wifimgr::rssi());
    else snprintf(v, sizeof(v), "%s", wifiStateText());
    infoLine(T(S_STATUS), v);
    fmtIp(v, sizeof(v), up ? wifimgr::curIp() : c.dhcp ? 0 : c.ip);
    snprintf(v + strlen(v), sizeof(v) - strlen(v), " (%s)", c.dhcp ? "DHCP" : T(S_STATIC));
    infoLine(T(S_IP), v);
    fmtIp(v, sizeof(v), up ? wifimgr::curMask() : c.dhcp ? 0 : c.mask);
    infoLine(T(S_MASK), v);
    fmtIp(v, sizeof(v), up ? wifimgr::curGw() : c.dhcp ? 0 : c.gw);
    infoLine(T(S_GW), v);
    snprintf(v, sizeof(v), "%s", WiFi.macAddress().c_str());
    infoLine("MAC", v);
  } else if (infoPage == 3) {
    snprintf(v, sizeof(v), T(S_FW_FMT), ECZAS_VERSION, __DATE__);
    infoLine(T(S_IL_FW), v);
    snprintf(v, sizeof(v), "0x%02X  patch 0x%04X", radio::i2cAddress(), radio::patchId());
    infoLine("SI4732", v);
    snprintf(v, sizeof(v), "TZ %d%d LS %d%d TZC %d SK %d%d", es.tz0, es.tz1, es.ls, es.lss, es.tzc, es.sk0, es.sk1);
    infoLine(T(S_IL_FLAGS), v);
    snprintf(v, sizeof(v), "%lu k   PSRAM %lu k", (unsigned long)(ESP.getFreeHeap() / 1024), (unsigned long)(ESP.getFreePsram() / 1024));
    infoLine(T(S_IL_MEM), v);
    capture::Stats cs = capture::stats();
    char n1[24];
    fmtCount(n1, sizeof(n1), cs.badReads);
    snprintf(v, sizeof(v), T(S_ADC_FMT), cs.rawMin, cs.rawMax, n1);
    infoLine(T(S_IL_ADC), v);
    fmtAge(v, sizeof(v), millis() / 1000);
    infoLine(T(S_IL_UPTIME), v);
  } else {
    text("eczas-mini", kW / 2, 44, 4, kAmber, kBg, MC_DATUM);
    text(T(S_ABOUT_SUB), kW / 2, 68, 2, kDim, kBg, MC_DATUM);
    g->drawFastHLine(90, 84, 140, kFaint);
    text("Marek Wajdzik SP9UP", kW / 2, 106, 4, kWhite, kBg, MC_DATUM);
    text("2026", kW / 2, 132, 2, kDim, kBg, MC_DATUM);
  }
  footer(T(S_HINT_INFO));
}

void inputInfo(const In &in) {
  if (in.turn) { infoPage = ((infoPage + in.turn) % kInfoPages + kInfoPages) % kInfoPages; dirty = true; }
  if (in.click || in.hold) pop();
}

// ---------------- home ----------------
// One job: the time, and how far it can be trusted. No counters here (they grow
// without bound; the info pages have them): only values that stay the same size.
uint32_t ppsSeen = 0, ppsDotUntil = 0;
uint32_t homeSecond = 0;

void homeState(HomeState &h) {
  discipline::State st = discipline::state();
  eczas::Stats es = eczas::stats();
  uint32_t age = discipline::lastFrameAgeS();
  h.haveTime = localNow(h.tm);
  h.quality = eczas::quality();
  h.accuracy = false;
  h.line1[0] = h.line2[0] = h.alarm[0] = 0;
  uint8_t ah, am;
  if (h.haveTime && alarmclock::next(&h.tm, ah, am)) snprintf(h.alarm, sizeof(h.alarm), "%02d:%02d", ah, am);

  // SEARCHING = nothing heard; ACQUIRING = carrier or frame activity;
  // PROVISIONAL = one valid frame; LOCKED = two agreeing frames, clock set;
  // HOLDOVER = locked, but no frame for 10 minutes (running on the crystal).
  if (st == discipline::State::Locked) {
    bool hold = age != UINT32_MAX && age > 600;
    // the state names are the same in every language, as on the serial status line
    h.badge = hold ? "HOLDOVER" : "LOCKED";
    h.badgeColor = hold ? kOrange : kGreen;
    strcpy(h.line1, "\xC2\xB1"); // plus-minus sign
    fmtAccuracy(h.line1 + 2, sizeof(h.line1) - 2, discipline::estErrorUs());
    h.accuracy = true;
    char a[32];
    fmtAge(a, sizeof(a), age);
    snprintf(h.line2, sizeof(h.line2), T(S_SYNCED_FMT), a);
    snprintf(h.wide, sizeof(h.wide), "%s    %s", h.line1, h.line2);
  } else if (st == discipline::State::Provisional) {
    h.badge = "PROVISIONAL";
    h.badgeColor = kOrange;
    strcpy(h.line1, T(S_H_PROV1));
    strcpy(h.line2, T(S_H_PROV2));
    strcpy(h.wide, T(S_H_PROVW));
  } else if (es.signalAgeS < 30 || es.coherence > 0.5f) {
    h.badge = "ACQUIRING";
    h.badgeColor = kYellow;
    strcpy(h.line1, T(S_H_ACQ1));
    strcpy(h.line2, T(S_H_ACQ2));
    strcpy(h.wide, T(S_H_ACQ2));
  } else {
    h.badge = "SEARCHING";
    h.badgeColor = kRed;
    strcpy(h.line1, T(S_H_SRCH1));
    strcpy(h.line2, T(S_H_SRCH2));
    strcpy(h.wide, T(S_H_SRCHW));
  }
}

int badgeWidth(const char *name) { return textW(name, 2) + 16; }

void drawBadge(int x, int y, const HomeState &h) {
  int w = badgeWidth(h.badge);
  g->fillRoundRect(x, y, w, 18, 5, h.badgeColor);
  text(h.badge, x + w / 2, y + 9, 2, kOn, h.badgeColor, MC_DATUM);
}

// Reception history: one bar per 30 s, newest on the right. Green height =
// frames used for the clock (2-3 is a full signal), a red tick = frames were
// there but all lost to noise, a dot = nothing heard.
void drawHistory(int x, int y, int nBins, int h) {
  uint8_t good[eczas::kHistoryBins], bad[eczas::kHistoryBins];
  eczas::history(good, bad);
  g->drawFastHLine(x, y + h, nBins * 5 - 1, kFaint);
  for (int i = 0; i < nBins; i++) {
    int src = eczas::kHistoryBins - nBins + i;
    int bx = x + i * 5;
    if (good[src]) {
      int bh = good[src] >= 4 ? h : good[src] * h / 4;
      g->fillRect(bx, y + h - bh, 4, bh, good[src] >= 2 ? kGreen : kGreenDim);
    } else if (bad[src]) g->fillRect(bx, y + h - 3, 4, 3, kRed);
    else g->drawPixel(bx + 1, y + h - 2, kDim);
  }
}

void wifiSummary(char *buf, size_t n) {
  if (wifimgr::state() == wifimgr::State::Connected) fmtIp(buf, n, wifimgr::curIp());
  else if (wifimgr::hasCredentials()) snprintf(buf, n, T(S_WIFI_STATE_FMT), wifiStateText());
  else snprintf(buf, n, T(S_WIFI_OFF));
}

// Start of the home screen's top line: WiFi bars and address, or why there is none.
void drawNetLine() {
  char buf[128];
  bool up = wifimgr::state() == wifimgr::State::Connected;
  if (up) drawBars(4, 12, 4, rssiBars(wifimgr::rssi()), kGreen);
  wifiSummary(buf, sizeof(buf));
  text(buf, up ? 32 : 4, 3, 1, up ? kWhite : kDim);
}

void ppsDot(int x, int y) {
  if ((int32_t)(millis() - ppsDotUntil) < 0) g->fillCircle(x, y, 3, kGreen);
  else g->drawCircle(x, y, 3, kFaint);
}

// Battery, right edge at xr: charge in quarters, or a lightning bolt on USB power.
void drawBattery(int xr, int y) {
  int x = xr - 20;
  g->drawRoundRect(x, y, 18, 9, 2, kDim);
  g->fillRect(x + 18, y + 3, 2, 3, kDim);
  if (battery::external()) {
    g->fillRect(x + 2, y + 2, 14, 5, kGreen);
    static const uint8_t bolt[7][2] = {{10, 2}, {9, 2}, {8, 2}, {6, 6}, {8, 2}, {7, 2}, {6, 2}}; // x, width per row
    for (int r = 0; r < 7; r++) g->drawFastHLine(x + bolt[r][0], y + 1 + r, bolt[r][1], kBg);
  } else {
    int lv = battery::level();
    g->fillRect(x + 2, y + 2, lv == 3 ? 14 : 3 + 4 * lv, 5, lv ? kGreen : kRed);
  }
}

void drawHomeLandscape(const HomeState &h) {
  char buf[128];
  // top line: network on the left, next alarm, battery and the PPS lamp on the right
  drawNetLine();
  if (h.alarm[0]) { snprintf(buf, sizeof(buf), T(S_ALARM_AT_FMT), h.alarm); text(buf, kW - 42, 3, 1, kAmber, kBg, TR_DATUM); }
  drawBattery(kW - 14, 2);
  ppsDot(kW - 6, 6);

  // the time
  if (h.haveTime) snprintf(buf, sizeof(buf), "%02d:%02d:%02d", h.tm.tm_hour, h.tm.tm_min, h.tm.tm_sec);
  else strcpy(buf, "--:--:--");
  text(buf, kW / 2, 41, 7, h.haveTime ? kAmber : kFaint, kBg, MC_DATUM);
  if (h.haveTime) {
    char zone[12];
    fmtDate(buf, sizeof(buf) - 16, T(S_DATE_LONG), h.tm);
    strftime(zone, sizeof(zone), "%Z", &h.tm);
    snprintf(buf + strlen(buf), 16, "   %s", zone);
    text(buf, kW / 2, 77, 2, kDim, kBg, MC_DATUM);
  }

  // sync: badge, then accuracy and age (or what we are waiting for), centred as a group
  int bw = badgeWidth(h.badge);
  int x = (kW - (bw + 10 + textW(h.wide, 2))) / 2;
  if (x < 2) x = 2;
  drawBadge(x, 90, h);
  text(h.wide, x + bw + 10, 91, 2, kWhite);

  // signal
  drawQuality(10, 112, h.quality);
  if (h.quality == 0) snprintf(buf, sizeof(buf), "%s", T(S_Q_0)); // "no signal" stands alone
  else snprintf(buf, sizeof(buf), T(S_SIGNAL_FMT), T(S_Q_0 + h.quality));
  text(buf, 46, 114, 2, h.quality >= 2 ? kWhite : kDim);
  snprintf(buf, sizeof(buf), T(S_TX_KM_FMT), eczas::distanceKm());
  text(buf, kW - 10, 114, 2, kDim, kBg, TR_DATUM);

  drawHistory(10, 136, 60, 20);
  text(T(S_AGO_30), 10, 161, 1, kFaint);
  text(T(S_FRAMES_RX), kW / 2, 161, 1, kFaint, kBg, TC_DATUM);
  text(T(S_NOW), kW - 11, 161, 1, kFaint, kBg, TR_DATUM);
}

void drawHomePortrait(const HomeState &h) {
  const int w = kH, cx = kH / 2; // 170 wide, 320 tall
  char buf[128];
  drawNetLine();
  drawBattery(w - 14, 2);
  ppsDot(w - 6, 6);

  // the time: hours and minutes large, seconds below
  if (h.haveTime) snprintf(buf, sizeof(buf), "%02d:%02d", h.tm.tm_hour, h.tm.tm_min);
  else strcpy(buf, "--:--");
  text(buf, cx, 48, 7, h.haveTime ? kAmber : kFaint, kBg, MC_DATUM);
  if (h.haveTime) {
    snprintf(buf, sizeof(buf), "%02d", h.tm.tm_sec);
    text(buf, cx, 92, 4, kAmber, kBg, MC_DATUM);
    int fill = (w - 20) * h.tm.tm_sec / 59; // the minute filling up
    g->fillRect(10, 108, w - 20, 2, kFaint);
    g->fillRect(10, 108, fill, 2, kAmber);
    char zone[12], al[48] = "";
    fmtDate(buf, sizeof(buf), T(S_DATE_SHORT), h.tm);
    text(buf, cx, 124, 2, kWhite, kBg, MC_DATUM);
    strftime(zone, sizeof(zone), "%Z", &h.tm);
    if (h.alarm[0]) snprintf(al, sizeof(al), T(S_ALARM_AT_FMT), h.alarm);
    snprintf(buf, sizeof(buf), al[0] ? "%s    %s" : "%s", zone, al);
    text(buf, cx, 142, 2, kDim, kBg, MC_DATUM);
  }
  g->drawFastHLine(10, 156, w - 20, kFaint);

  // sync
  drawBadge(cx - badgeWidth(h.badge) / 2, 166, h);
  if (h.accuracy) {
    text(h.line1, cx, 205, 4, kWhite, kBg, MC_DATUM);
  } else text(h.line1, cx, 205, 2, kWhite, kBg, MC_DATUM);
  text(h.line2, cx, 226, 2, kDim, kBg, MC_DATUM);

  // signal
  snprintf(buf, sizeof(buf), "%s", T(S_Q_0 + h.quality));
  int tw = textW(buf, 2);
  int x = cx - (34 + tw) / 2;
  drawQuality(x, 242, h.quality);
  text(buf, x + 34, 244, 2, h.quality >= 2 ? kWhite : kDim);
  snprintf(buf, sizeof(buf), T(S_KM_FROM_TX_FMT), eczas::distanceKm());
  text(buf, cx, 268, 2, kDim, kBg, MC_DATUM);

  drawHistory(10, 284, 30, 20);
  text(T(S_AGO_15), 10, 309, 1, kFaint);
  text(T(S_NOW), w - 11, 309, 1, kFaint, kBg, TR_DATUM);
}

void drawHome() {
  HomeState h;
  homeState(h);
  if (g->width() > g->height()) {
    g->fillRect(0, 0, kW, kH, kBg);
    drawHomeLandscape(h);
  } else {
    g->fillRect(0, 0, kH, kW, kBg);
    drawHomePortrait(h);
  }
}

// The panel follows the rotation setting on the home screen; everything else
// is landscape (a portrait clock turns to the nearer landscape for its menus).
uint8_t curTftRot = 255;

void orient(bool home) {
  uint8_t r = (uint8_t)((3 + rotation) & 3); // TFT_eSPI rotation; 3 = the default landscape
  if (!home && (r == 0 || r == 2)) r = r == 0 ? 3 : 1;
  if (r == curTftRot) return;
  curTftRot = r;
  bool landscape = r & 1;
  tft.setRotation(r);
  tft.fillScreen(kBg);
  if (g == &spr) {
    spr.deleteSprite();
    g = &tft;
  }
  if (spr.createSprite(landscape ? kW : kH, landscape ? kH : kW)) g = &spr; // 108 KB, lands in PSRAM
}

// ---------------- dispatch ----------------
void draw() {
  orient(page() == P_HOME);
  switch (page()) {
    case P_HOME: drawHome(); break;
    case P_MENU: drawList(T(S_SETTINGS), "eczas-mini " ECZAS_VERSION, M_COUNT, menuRow, menuLs); break;
    case P_WIFI: buildWifiRows(); drawList(T(S_M_WIFI), nullptr, wifiRowCount, wifiRow, wifiLs); break;
    case P_SCAN: {
      char right[48];
      snprintf(right, sizeof(right), T(S_FOUND_FMT), scanCount);
      drawList(T(S_WIFI_NETS), right, scanCount + 2, scanRow, scanLs);
      break;
    }
    case P_TEXT: drawText(); break;
    case P_NUM: drawNumber(); break;
    case P_SLIDER: drawSlider(); break;
    case P_IP: drawIp(); break;
    case P_CONFIRM: drawConfirm(); break;
    case P_INFO: drawInfo(); break;
    case P_ZONE: drawList(T(S_M_ZONE), nullptr, kZoneCount, zoneRow, zoneLs); break;
    case P_ALARMS: drawList(T(S_M_ALARMS), discipline::state() == discipline::State::Locked ? nullptr : T(S_NEED_LOCK),
                            alarmclock::kCount + 1, alarmsRow, alarmsLs); break; // + the sound test row
    case P_ALARM: {
      static char title[48];
      snprintf(title, sizeof(title), T(S_ALARM_N_FMT), alarmEdit + 1);
      drawList(title, nullptr, A_COUNT, alarmRow, alarmLs);
      break;
    }
    case P_TIME: drawTime(); break;
    case P_LOC: drawLocator(); break;
    case P_LANG: drawList(T(S_M_LANG), nullptr, kLangCount, langRow, langLs); break;
    case P_THEME: drawList(T(S_M_THEME), nullptr, kThemeCount, themeRow, themeLs); break;
  }
  present();
}

void input(const In &in) {
  switch (page()) {
    case P_HOME:
      if (in.click) { menuLs = ListState(); menuLs.sel = 1; push(P_MENU); }
      break;
    case P_MENU: inputMenu(in); break;
    case P_WIFI: inputWifi(in); break;
    case P_SCAN: inputScan(in); break;
    case P_TEXT: inputText(in); break;
    case P_NUM: inputNumber(in); break;
    case P_SLIDER: inputSlider(in); break;
    case P_IP: inputIp(in); break;
    case P_CONFIRM: inputConfirm(in); break;
    case P_INFO: inputInfo(in); break;
    case P_ZONE: inputZone(in); break;
    case P_ALARMS: inputAlarms(in); break;
    case P_ALARM: inputAlarm(in); break;
    case P_TIME: inputTime(in); break;
    case P_LOC: inputLocator(in); break;
    case P_LANG: inputLang(in); break;
    case P_THEME: inputTheme(in); break;
  }
}

// how often a page with live values repaints without input (0 = never)
uint32_t refreshMs() {
  switch (page()) {
    case P_HOME: return 250;
    case P_MENU: case P_WIFI: case P_INFO: return 500;
    case P_SLIDER: return sl.extra ? 400 : 0;
    default: return 0;
  }
}

uint32_t lastDrawMs = 0;

#ifdef ECZAS_DEBUG
// Send the frame buffer to the host: "#SHOT w h", then RGB565 big endian rows.
void sendScreenshot() {
  if (g != &spr) { Serial.print("\n#SHOT 0 0\n"); return; }
  const int w = spr.width(), h = spr.height();
  // start right after the second: the NMEA sentences go out on it and would
  // land in the middle of the picture
  if (discipline::state() == discipline::State::Locked) {
    uint32_t t0 = millis();
    while (millis() - t0 < 1100) {
      int64_t frac = utcNowUs() % 1000000LL;
      if (frac > 60000 && frac < 200000) break;
      delay(5);
    }
  }
  Serial.printf("\n#SHOT %d %d\n", w, h);
  for (int y = 0; y < h; y++) {
    uint8_t line[kW * 2];
    for (int x = 0; x < w; x++) {
      uint16_t c = spr.readPixel(x, y);
      line[2 * x] = (uint8_t)(c >> 8);
      line[2 * x + 1] = (uint8_t)c;
    }
    // write() returns short when the USB buffer is full: keep going
    size_t sent = 0;
    uint32_t t0 = millis();
    while (sent < (size_t)w * 2 && millis() - t0 < 500) {
      size_t n = Serial.write(line + sent, (size_t)w * 2 - sent);
      sent += n;
      if (!n) delay(1);
    }
  }
  Serial.flush();
}
#endif

} // namespace

void begin() {
  pinMode(PIN_ENC_A, INPUT_PULLUP);
  pinMode(PIN_ENC_B, INPUT_PULLUP);
  pinMode(PIN_ENC_BTN, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(PIN_ENC_A), encIsr, CHANGE);
  attachInterrupt(digitalPinToInterrupt(PIN_ENC_B), encIsr, CHANGE);

  Preferences p;
  if (prefs::open(p)) {
    int bl = p.getInt("bl", 200);
    backlight = (uint8_t)(bl < 10 ? 10 : bl > 255 ? 255 : bl);
    int v = p.getInt("adcvol", ECZAS_VOLUME);
    if (v >= 30 && v <= 63) radio::setVolume((uint8_t)v);
    zoneIdx = p.getInt("zone", 0);
    if (zoneIdx < 0 || zoneIdx >= kZoneCount) zoneIdx = 0;
    rotation = (uint8_t)(p.getInt("rot", 0) & 3);
    setLanguage(p.getInt("lang", 0));
    themeIdx = p.getInt("theme", 0);
    p.end();
  }
  applyTheme(themeIdx);
  applyZone();
  alarmclock::begin();

  tft.begin();
  spr.setColorDepth(16);
  orient(false); // landscape 320x170, knob side down
  ledcAttach(PIN_LCD_BL, 5000, 8);
  ledcWrite(PIN_LCD_BL, backlight);

  // Knob held during power-on: straight to the USB bootloader (recovery).
  if (digitalRead(PIN_ENC_BTN) == LOW) {
    titleBar(T(S_FLASH_T));
    text(T(S_BOOT_HOLD), kW / 2, 60, 2, kWhite, kBg, MC_DATUM);
    text(T(S_BOOT_MODE), kW / 2, 84, 4, kAmber, kBg, MC_DATUM);
    present();
    uint32_t t0 = millis();
    while (digitalRead(PIN_ENC_BTN) == LOW && millis() - t0 < 2000) delay(10);
    if (millis() - t0 >= 2000) {
      titleBar(T(S_FLASH_T));
      text(T(S_BOOT_DONE), kW / 2, 60, 4, kAmber, kBg, MC_DATUM);
      text(T(S_BOOT_FLASH), kW / 2, 96, 2, kWhite, kBg, MC_DATUM);
      present();
      delay(300);
      doBootloader();
    }
  }
  draw();
}

void tick() {
  wifimgr::tick();
  In in = pollInput();
  uint32_t now = millis();

  // alarms: checked against local time; while one rings it owns the screen and
  // the knob (any press stops it)
  struct tm ltm;
  bool haveTime = localNow(ltm);
  alarmclock::tick(haveTime ? &ltm : nullptr);
  if (alarmclock::ringing()) {
    if (in.click || in.hold) {
      alarmclock::stop();
      dirty = true;
      return;
    }
    if (in.turn && alarmclock::ringingIndex() < 0) { // the sound test doubles as the volume control
      int v = alarmclock::volume() + in.turn;
      const int lo = alarmclock::kVolumeMin, hi = alarmclock::kVolumeMax;
      alarmclock::setVolume((uint8_t)(v < lo ? lo : v > hi ? hi : v));
    }
    static uint32_t lastRingDraw = 0;
    if (now - lastRingDraw >= 100) {
      lastRingDraw = now;
      orient(false);
      drawRinging();
      present();
    }
#ifdef ECZAS_DEBUG
    if (shotRequested) { shotRequested = false; sendScreenshot(); }
#endif
    dirty = true; // repaint the page underneath once the alarm stops
    return;
  }

  if (in.turn || in.click || in.hold) input(in);

  if (page() == P_HOME) {
    serialout::Stats ss = serialout::stats();
    if (ss.pps != ppsSeen) { ppsSeen = ss.pps; ppsDotUntil = now + 150; dirty = true; }
    if (discipline::state() == discipline::State::Locked) { // repaint exactly on the second
      uint32_t sec = (uint32_t)(utcNowUs() / 1000000LL);
      if (sec != homeSecond) { homeSecond = sec; dirty = true; }
    }
  }
  uint32_t every = refreshMs();
  if (every && now - lastDrawMs >= every) dirty = true;
  if (dirty) {
    dirty = false;
    lastDrawMs = now;
    draw();
  }
#ifdef ECZAS_DEBUG
  if (shotRequested) { shotRequested = false; sendScreenshot(); }
#endif
}

#ifdef ECZAS_DEBUG
void remote(char c) {
  if (c == '+') remoteTurn = remoteTurn + 1;
  else if (c == '-') remoteTurn = remoteTurn - 1;
  else if (c == 'e') remoteClick = true;
  else if (c == 'h') remoteHold = true;
  else if (c == 'p') shotRequested = true;
  else if (c == 'a') remoteAlarm = true;
}
#endif

#ifdef UI_HOST
// Test hooks for the host renderer (tools/uisim): jump instead of counting clicks.
int hostPage() { return page(); }
void hostHome() { depth = 0; dirty = true; }
void hostSelect(int row) {
  ListState *ls = nullptr;
  switch (page()) {
    case P_MENU: ls = &menuLs; break;
    case P_WIFI: ls = &wifiLs; break;
    case P_SCAN: ls = &scanLs; break;
    case P_ZONE: ls = &zoneLs; break;
    case P_LANG: ls = &langLs; break;
    case P_THEME: ls = &themeLs; applyTheme(row >= 1 ? row - 1 : themeSaved); break;
    case P_ALARMS: ls = &alarmsLs; break;
    case P_ALARM: ls = &alarmLs; break;
    case P_INFO: infoPage = row; break;
    case P_TEXT: tx.key = row < 0 ? (int)strlen(kKeyPages[tx.pg]) + kNSpecial + row : row; break; // -1 = OK, -2 = del ...
    default: break;
  }
  if (ls) ls->sel = row;
  dirty = true;
}
int hostWifiRow(int w) {
  buildWifiRows();
  for (int i = 0; i < wifiRowCount; i++) if (wifiRows[i] == w) return i + 1;
  return -1;
}
#endif

} // namespace ui
