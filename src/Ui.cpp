// Screen UI of the ats-mini: the home screen, the settings menu and the value editors.
// tick() reads the knob, sends the input to the active page and draws that page.
#include "Ui.h"
#include "Alarm.h"
#include "Astro.h"
#include "Battery.h"
#include "Ble.h"
#include "Conn.h"
#include "Ip6Text.h"
#include "Board.h"
#include "Capture.h"
#include "Discipline.h"
#include "Eczas.h"
#include "Fonts.h"
#include "NtpServer.h"
#include "Ota.h"
#include "Restart.h"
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

// The only inputs are the knob (turn) and its button (press, hold). Each page
// obeys the same rules and shows them on its bottom line:
//   turn  = move the highlight / change the value
//   press = select / confirm
//   hold  = back / cancel
// Each list also starts with a T(S_BACK) row. Thus the hold is never necessary.

#ifdef UI_HOST
// Hooks of the host renderer (tools/uisim, a PC build of this UI).
// They find text that overlaps other text or is too wide.
void uiTextHook(const char *s, int x, int y, int w, int h);
void uiFitHook(const char *s, int w, int maxW);
#endif

namespace ui {
namespace {

// Firmware version: src/Version.h, made by "make" from the git tag. Builds without it say "dev".
#if __has_include("Version.h")
#include "Version.h"
#endif
#ifndef ECZAS_VERSION
#define ECZAS_VERSION "dev"
#endif

TFT_eSPI tft;
TFT_eSprite spr(&tft);
// g is the draw target. It points to the sprite (a full-screen picture in memory) when the
// allocation succeeds. Then the display gets each frame in one step, with no flicker.
TFT_eSPI *g = &tft;

// The menus and the editors are always landscape, 320x170 pixels. The home screen obeys
// the rotation setting and also has a portrait layout.
constexpr int kW = 320, kH = 170;

// ---------------- colour schemes ----------------
// Palettes of well-known code editors, mapped to the colour roles of this UI. The names are
// proper names: do not translate them. NVS (the settings memory in flash) keeps the index
// as "theme". Add new schemes only at the end.
// rgb() converts a 24-bit 0xRRGGBB colour to RGB565, the 16-bit format of the display.
constexpr uint16_t rgb(uint32_t c) { return (uint16_t)(((c >> 8) & 0xF800) | ((c >> 5) & 0x07E0) | ((c >> 3) & 0x001F)); }
struct Theme {
  const char *name;
  uint32_t bg, fg, accent, dim, faint, sel; // background, text, titles/clock/highlight, secondary text, inactive marks, selected row
  uint32_t ok, bad, warn, mid;              // green / red / yellow / orange of the sync state
  uint32_t on;                              // text on the accent colour and the state colours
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

// The active palette in RGB565. applyTheme() sets it. In each scheme kAmber is the accent
// colour and kWhite is the text colour.
uint16_t kBg, kAmber, kDim, kFaint, kSel, kGreen, kRed, kYellow, kOrange, kWhite;
uint16_t kOn, kSoft, kGreenDim; // text on a colour; text of a row that is not selected; weak history bar
uint16_t kAmberDim;              // weak accent: the parts of a graphic that are not current
int themeIdx = 0;

uint32_t mix(uint32_t a, uint32_t b, int pct) { // pct percent of colour a, the remainder from colour b
  uint32_t r = 0;
  for (int s = 0; s < 24; s += 8) r |= ((((a >> s) & 255) * pct + ((b >> s) & 255) * (100 - pct)) / 100) << s;
  return r;
}

// Selects scheme i and fills the active palette. An index out of range selects scheme 0.
void applyTheme(int i) {
  if (i < 0 || i >= kThemeCount) i = 0;
  themeIdx = i;
  const Theme &t = kThemes[i];
  kBg = rgb(t.bg); kWhite = rgb(t.fg); kAmber = rgb(t.accent); kDim = rgb(t.dim); kFaint = rgb(t.faint); kSel = rgb(t.sel);
  kGreen = rgb(t.ok); kRed = rgb(t.bad); kYellow = rgb(t.warn); kOrange = rgb(t.mid); kOn = rgb(t.on);
  kSoft = rgb(mix(t.fg, t.bg, 80));
  kGreenDim = rgb(mix(t.ok, t.bg, 70));
  kAmberDim = rgb(mix(t.accent, t.bg, 45));
}

// ---------------- settings owned by the UI ----------------
uint8_t backlight = 200;
uint16_t sleepS = 0;   // seconds without knob input before the screen goes off, 0 = never
bool screenOff = false;
uint32_t lastInputMs = 0;
uint8_t rotation = 0; // home screen, quarter turns clockwise from the default landscape

// Time zones for the clock display and the alarms. UTC stays the time base for the time
// outputs (NMEA, PPS, NTP). A named zone has its daylight-saving rules in the POSIX TZ string.
// The other zones are fixed offsets. NVS keeps the zone index: add new zones only at the end.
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

// Gives the selected zone to the C library. Then localtime_r() returns the local time.
void applyZone() {
  setenv("TZ", kZones[zoneIdx].posix, 1);
  tzset();
}

// ---------------- input ----------------
// The knob is a rotary encoder. On a turn its pins A and B change one after the other
// (quadrature). A state machine decodes them and counts one step for each detent (click
// position). Contact bounce on one pin only moves between sub-states. The decoder runs in
// the pin-change interrupt. Thus it does not lose fast turns while the screen draws.
volatile int32_t encCount = 0;
volatile uint8_t encState = 0;

enum : uint8_t { kStart, kCwFinal, kCwBegin, kCwNext, kCcwBegin, kCcwFinal, kCcwNext, kDirCw = 0x10, kDirCcw = 0x20 };
// Next state for each state (row) and each value of pins A,B (column). kDirCw and kDirCcw
// mark a complete detent.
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
  bool fast = false; // the knob turns quickly: the editors use larger steps
  bool click = false;
  bool hold = false;
};

#ifdef ECZAS_DEBUG
// Remote control through the serial port, for tests and screenshots. It adds to the real knob.
volatile int32_t remoteTurn = 0;
volatile bool remoteClick = false, remoteHold = false, shotRequested = false, remoteAlarm = false;
#endif

// Reads the knob and the button. Returns the turns and the button events since the last call.
In pollInput() {
  In in;
  static int32_t lastCount = 0;
  static uint32_t lastTurnMs = 0;
  int32_t c = encCount;
  in.turn = (int)(c - lastCount);
  lastCount = c;
  uint32_t now = millis();
  // fast: more than one detent in one poll, or less than 45 ms between turns
  if (in.turn) {
    in.fast = abs(in.turn) > 1 || now - lastTurnMs < 45;
    lastTurnMs = now;
  }

  // Button: active low, 20 ms debounce. A hold fires one time after 700 ms.
  // A shorter press gives a click on release.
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

void flushInput() { // call after a blocking operation: discards the knob input from that time
  pollInput();
}

// ---------------- formatting ----------------
// Writes an IPv4 address as "a.b.c.d". The first octet is in the top 8 bits of v.
void fmtIp(char *buf, size_t n, uint32_t v) {
  snprintf(buf, n, "%u.%u.%u.%u", (unsigned)(v >> 24), (unsigned)((v >> 16) & 255), (unsigned)((v >> 8) & 255), (unsigned)(v & 255));
}

// Writes the network address of the ats-mini: the IPv4 address, or else the IPv6 address
// shortened to maxChars. Returns false when there is no address.
bool curAddress(char *buf, size_t n, int maxChars) {
  uint8_t a[16];
  if (wifimgr::curIp()) fmtIp(buf, n, wifimgr::curIp());
  else if (wifimgr::curIp6Global(a) || wifimgr::curIp6Local(a)) ip6::shortForm(a, buf, n, maxChars);
  else return false;
  return true;
}

// The Bluetooth state, the link name and the WiFi state as text for the user.
const char *btStateText() {
  switch (ble::status().phase) {
    case ble::Phase::NoTime: return T(S_BT_NOTIME);
    case ble::Phase::Idle: return T(S_BT_READY);
    case ble::Phase::Scanning: return T(S_BT_SCANNING);
    case ble::Phase::Setting: return T(S_BT_SETTING);
    default: return T(S_BT_STARTING);
  }
}

const char *connModeName(conn::Mode m) {
  return m == conn::Mode::Wifi ? T(S_WIFI_T) : m == conn::Mode::Bluetooth ? "Bluetooth" : T(S_OFF);
}

const char *wifiStateText() {
  switch (wifimgr::state()) {
    case wifimgr::State::Connected: return T(S_WS_CONNECTED);
    case wifimgr::State::Connecting: return T(S_WS_CONNECTING);
    case wifimgr::State::Failed: return T(S_WS_FAILED);
    default: return wifimgr::hasCredentials() ? T(S_WS_IDLE) : T(S_WS_NOTSET);
  }
}

// The value of a list row for WiFi: the address when connected, else the state as text.
void wifiValue(char *buf, size_t n) {
  if (wifimgr::state() != wifimgr::State::Connected || !curAddress(buf, n, 22)) snprintf(buf, n, "%s", wifiStateText());
}

// The same for the active link (WiFi, Bluetooth or off).
void connValue(char *buf, size_t n) {
  if (conn::mode() == conn::Mode::Wifi) wifiValue(buf, n);
  else if (conn::mode() == conn::Mode::Bluetooth) snprintf(buf, n, "Bluetooth");
  else snprintf(buf, n, "%s", T(S_OFF));
}

// Converts the WiFi signal strength (RSSI, in dBm) to 0..4 bars.
int rssiBars(int rssi) { return rssi >= -55 ? 4 : rssi >= -67 ? 3 : rssi >= -78 ? 2 : rssi >= -88 ? 1 : 0; }

// ---------------- drawing primitives ----------------
// Sends the drawn frame to the display. It skips a frame that is equal to the frame on
// the display, because the transfer is the slow part. A 32-bit hash of the pixels finds
// an equal frame.
void present() {
  if (g != &spr) return;
#ifndef UI_HOST
  static uint32_t shownHash = 0;
  static int shownW = 0;
  const uint32_t *px = (const uint32_t *)spr.getPointer();
  uint32_t h = 2166136261u;
  for (int i = 0, n = spr.width() * spr.height() / 2; px && i < n; i++) h = (h ^ px[i]) * 16777619u;
  if (px && h == shownHash && spr.width() == shownW) return;
  shownHash = h;
  shownW = spr.width();
#endif
  spr.pushSprite(0, 0);
}

// Fonts: 1 = small, 2 = medium and 4 = large are the generated UI fonts (Fonts.h). They have
// accents and Cyrillic. Fonts 6 and 7 are the digit fonts of the display library.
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

// Draws text. x, y and datum (the anchor point) work as for the library fonts: y is the top
// of the capital letters for the T* datums and their middle for the M* datums. The library
// uses the tallest accented glyph instead, and that moves plain text down.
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
  const int top = font == 1 ? 0 : font == 2 ? 3 : 4;       // gap above it for the T* datums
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

// Reports text that must fit in a box (button labels) to the host renderer. No effect on the ats-mini.
void fits(const char *s, uint8_t font, int maxW) {
#ifdef UI_HOST
  uiFitHook(s, textW(s, font), maxW);
#else
  (void)s; (void)font; (void)maxW;
#endif
}

// Draws centred text on one line, or on two lines when it is too wide. It breaks at a space.
void textWrapped(const char *s, int cx, int y, int lineH, int maxW, uint8_t font, uint16_t fg, uint16_t bg = kBg) {
  if (textW(s, font) <= maxW) { text(s, cx, y + lineH / 2, font, fg, bg, MC_DATUM); return; }
  char a[128];
  snprintf(a, sizeof(a), "%s", s);
  // find the last space that lets the first line fit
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

// Clears the screen and draws the title line: the title on the left, optional text on the right.
void titleBar(const char *title, const char *right = nullptr) {
  g->fillRect(0, 0, kW, kH, kBg);
  text(title, 6, 1, 2, kAmber);
  if (right) text(right, kW - 6, 1, 2, kDim, kBg, TR_DATUM);
  g->drawFastHLine(0, 19, kW, kFaint);
}

// Draws the hint line at the bottom of the screen.
void footer(const char *hint) {
  text(hint, kW / 2, kH - 10, 1, kDim, kBg, TC_DATUM);
}

// Draws a button. sel = highlighted (filled). marked = outline and text in the accent colour.
void button(const char *label, int x, int y, int w, int h, bool sel, bool marked = false) {
  uint16_t bg = sel ? kAmber : kBg;
  g->fillRoundRect(x, y, w, h, 4, bg);
  g->drawRoundRect(x, y, w, h, 4, sel ? kAmber : marked ? kAmber : kFaint);
  text(label, x + w / 2, y + h / 2, 2, sel ? kOn : marked ? kAmber : kWhite, bg, MC_DATUM);
  fits(label, 2, w - 6);
}

// Draws n bars that rise to the right, 6 px apart, on the line yBottom.
// The first `lit` bars have colour `on`.
void drawBars(int x, int yBottom, int n, int lit, uint16_t on) {
  for (int i = 0; i < n; i++) {
    int h = 4 + i * 3;
    g->fillRect(x + i * 6, yBottom - h, 4, h, i < lit ? on : kFaint);
  }
}

// Draws 5 signal quality bars, 28 px wide, with the bottom at y+16. q bars are lit.
void drawQuality(int x, int y, int q) {
  drawBars(x, y + 16, 5, q, q >= 4 ? kGreen : q == 3 ? kYellow : kOrange);
}

// Formats a number with the decimal separator of the language.
void fmtDec(char *buf, size_t n, double v, int decimals) {
  snprintf(buf, n, "%.*f", decimals, v);
  char *dot = strchr(buf, '.');
  if (dot) *dot = T(S_DECIMAL)[0];
}

// Formats a counter in a short form ("123.4k", "12.3M"), because counters grow for weeks.
void fmtCount(char *buf, size_t n, uint32_t v) {
  if (v < 100000UL) { snprintf(buf, n, "%lu", (unsigned long)v); return; }
  if (v >= 100000000UL) { snprintf(buf, n, "%luM", (unsigned long)(v / 1000000UL)); return; } // at most "4294M"
  char num[16];
  fmtDec(num, sizeof(num), v < 10000000UL ? v / 1000.0 : v / 1000000.0, 1);
  snprintf(buf, n, "%s%c", num, v < 10000000UL ? 'k' : 'M');
}

// Formats a time span as seconds, minutes, hours or days.
void fmtAge(char *buf, size_t n, uint32_t s) {
  if (s < 120) snprintf(buf, n, T(S_AGE_S_FMT), (unsigned long)s);
  else if (s < 7200) snprintf(buf, n, T(S_AGE_MIN_FMT), (unsigned long)(s / 60));
  else if (s < 172800) snprintf(buf, n, T(S_AGE_H_FMT), (unsigned long)(s / 3600));
  else snprintf(buf, n, T(S_AGE_D_FMT), (unsigned long)(s / 86400));
}

// Formats an error in microseconds as milliseconds, or as seconds from 1 s.
void fmtAccuracy(char *buf, size_t n, int32_t us) {
  char num[16];
  if (us < 10000) { fmtDec(num, sizeof(num), us / 1000.0, 1); snprintf(buf, n, T(S_MS_FMT), num); }
  else if (us < 1000000) { snprintf(num, sizeof(num), "%ld", (long)(us / 1000)); snprintf(buf, n, T(S_MS_FMT), num); }
  else { fmtDec(num, sizeof(num), us / 1e6, 1); snprintf(buf, n, T(S_S_FMT), num); }
}

// Formats a date in the order of the language. The format has {W} weekday, {D} day,
// {M} month and {Y} year. Lower case {w} and {m} give the short names.
void fmtDate(char *buf, size_t n, const char *fmt, const struct tm &tm) {
  size_t o = 0;
  buf[0] = 0;
  for (const char *p = fmt; *p && o + 1 < n; p++) {
    if (p[0] == '{' && p[1] && p[2] == '}') {
      char num[12]; // any int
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
// Row 0 is always T(S_BACK). The row function of the page fills rows 1..n.
struct Row {
  char label[72];
  char value[64];
  int8_t bars; // -1 = none, 0..4 = signal bars at the right edge
};
typedef void (*RowFn)(int i, Row &r);
struct ListState { int sel = 0, top = 0; }; // highlighted row, first row on the screen

// Row height and list top in pixels. Six rows fit on the screen.
constexpr int kRowH = 22, kRowsVisible = 6, kListY = 22;

// Draws a list page: title bar, the visible rows, the highlight, a scroll bar and the hint.
void drawList(const char *title, const char *right, int n, RowFn fn, ListState &ls) {
  int total = n + 1;
  // scroll to keep the highlighted row on the screen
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

// Moves the highlight. Returns -1 for no action, -2 for back, or the index (>= 0) of the pressed row.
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
// The open pages, at most 8. The top page is the active page. `dirty` requests a redraw.
// popTo() closes pages until page p is on top.
Page stack[8] = {P_HOME};
int depth = 0;
bool dirty = true;

Page page() { return stack[depth]; }
void push(Page p) { if (depth < 7) stack[++depth] = p; dirty = true; }
void pop() { if (depth > 0) depth--; dirty = true; }
void popTo(Page p) { while (depth > 0 && stack[depth] != p) depth--; dirty = true; }

// ---------------- modal editors ----------------
// Each editor has one context struct. open*() fills it and pushes the page. On OK the editor
// pops the page first and then calls `done`. Thus `done` can open the next page.

// --- shared by the field editors (number, IP, time, locator) ---
// Use this while no field is in edit mode. A turn moves the cursor across the n fields and
// buttons. A hold closes the page. Returns true when the user presses the item at the cursor.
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

void okCancel(int y, int cur, int okIdx) { // Cancel is the cursor position after OK
  button(T(S_OK), 60, y, 90, 28, cur == okIdx);
  button(T(S_CANCEL), 170, y, 90, 28, cur == okIdx + 1);
}

// Draws one field as a box: double outline when selected, filled in edit mode.
void cell(const char *s, int x, int y, int w, int h, bool sel, bool edit) {
  uint16_t bg = edit ? kAmber : kBg;
  g->fillRoundRect(x, y, w, h, 5, bg);
  g->drawRoundRect(x, y, w, h, 5, sel ? kAmber : kFaint);
  if (sel && !edit) g->drawRoundRect(x + 1, y + 1, w - 2, h - 2, 4, kAmber);
  text(s, x + w / 2, y + h / 2 + 1, 4, edit ? kOn : kWhite, bg, MC_DATUM);
}

// Draws arrows above and below a value that a turn now changes. Their bases are at yUp and yDown.
void arrows(int cx, int yUp, int yDown, int len) {
  g->fillTriangle(cx - 6, yUp, cx + 6, yUp, cx, yUp - len, kAmber);
  g->fillTriangle(cx - 6, yDown, cx + 6, yDown, cx, yDown + len, kAmber);
}

// --- confirm: a question with No and Yes ---
// The page starts on No. `yes` runs after the page closes.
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
// Four pages of character keys. Below them are the special keys: four page keys, space,
// delete and OK.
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
  int pg, key;           // character page, highlighted key
  const char *note;      // short message that replaces the hint line
  void (*done)(const char *);
} tx;

// Opens the keyboard. `done` gets the text on OK. maxLen is at most 64 characters.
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

  // entry field: the end of the text that fits, then a cursor
  g->drawRoundRect(4, 23, kW - 8, 22, 3, kFaint);
  setFont(2);
  // A long text scrolls: then a "<" at the left edge marks the hidden start, and the text moves
  // right to keep a gap to the "<". The right end stays at the same place.
  int start = 0, tx0 = 10;
  if (g->textWidth(tx.buf) > kW - 28) {
    tx0 = 16;
    while (g->textWidth(tx.buf + start) > kW - 34) start++;
  }
  text(tx.buf + start, tx0, 26, 2, kWhite);
  int cx = tx0 + textW(tx.buf + start, 2) + 1;
  g->fillRect(cx, 40, 7, 2, kAmber);
  if (start) text("<", 0, 26, 1, kDim);

  // character keys: 10 in each row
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
  // special keys; the key of the active character page is marked
  static const int sx[kNSpecial + 1] = {0, 40, 80, 120, 160, 222, 270, 320};
  for (int i = 0; i < kNSpecial; i++) {
    bool sel = tx.key == nChars + i;
    button(specialKey(i), sx[i] + 1, 131, sx[i + 1] - sx[i] - 2, 24, sel, i == tx.pg);
  }
  if (tx.note) text(tx.note, kW / 2, kH - 10, 1, kRed, kBg, TC_DATUM);
  else footer(T(S_HINT_TEXT));
}

// The user confirmed the discard: close the keyboard.
void textCancelYes() { popTo(P_TEXT); pop(); }

void inputText(const In &in) {
  int nChars = (int)strlen(kKeyPages[tx.pg]);
  int n = nChars + kNSpecial;
  if (in.turn) {
    tx.key = ((tx.key + in.turn) % n + n) % n;
    tx.note = nullptr;
    dirty = true;
  }
  // hold: go back; ask first when the text has changes
  if (in.hold) {
    if (strcmp(tx.buf, tx.orig) != 0) openConfirm(T(S_DISCARD_T), T(S_DISCARD_Q), textCancelYes);
    else pop();
    return;
  }
  if (!in.click) return;
  dirty = true;
  tx.note = nullptr;
  // character key: add the character
  if (tx.key < nChars) {
    if (tx.len < tx.maxLen) { tx.buf[tx.len++] = kKeyPages[tx.pg][tx.key]; tx.buf[tx.len] = 0; }
    else tx.note = T(S_MAXLEN);
    return;
  }
  int sp = tx.key - nChars;
  if (sp < 4) { // page key: change the character page and keep the highlight on this key
    tx.pg = sp;
    tx.key = (int)strlen(kKeyPages[tx.pg]) + sp;
  } else if (sp == 4) { // space
    if (tx.len < tx.maxLen) { tx.buf[tx.len++] = ' '; tx.buf[tx.len] = 0; }
  } else if (sp == 5) { // delete
    if (tx.len > 0) tx.buf[--tx.len] = 0;
  } else { // OK: check the minimum length, then give the text to `done`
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
// A turn selects a digit, OK or Cancel. Press a digit: then a turn adds or subtracts its
// place value. Thus carries and the sign need no special code.
struct {
  const char *title, *unit;
  int32_t v, lo, hi;
  int digits;
  int cur;        // 0..digits-1 = digit (0 = most significant), digits = OK, digits+1 = Cancel
  bool editing;
  void (*done)(int32_t);
} nm;

// Opens the editor for v in the range lo..hi. The larger of |lo| and |hi| sets the digit count.
void openNumber(const char *title, const char *unit, int32_t v, int32_t lo, int32_t hi, void (*done)(int32_t)) {
  nm.title = title;
  nm.unit = unit;
  nm.v = v;
  nm.lo = lo;
  nm.hi = hi;
  int32_t m = abs(lo) > abs(hi) ? abs(lo) : abs(hi);
  nm.digits = 1;
  while (m >= 10) { m /= 10; nm.digits++; }
  nm.cur = nm.digits > 2 ? nm.digits - 3 : 0; // start on the hundreds digit
  nm.editing = false;
  nm.done = done;
  push(P_NUM);
}

// The weight of a digit: 1 for the last digit, 10 for the digit before it, and so on.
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
    if (edit) arrows(x + cellW / 2, 30, 93, 7); // a turn changes this digit
  }
  text(nm.unit, x0 + cells * cellW + 8, 62, 4, kDim, kBg, ML_DATUM);

  okCancel(110, nm.cur, nm.digits);
  footer(nm.editing ? T(S_HINT_NUM_EDIT) : T(S_HINT_NUM));
}

void inputNumber(const In &in) {
  // edit mode: a turn changes the value in the range lo..hi; a press or a hold ends edit mode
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

// --- slider (small ranges; the value applies while the knob turns) ---
struct {
  const char *title;
  int32_t v, orig, lo, hi, step;
  void (*live)(int32_t);           // called on each change, and on cancel with the old value
  void (*done)(int32_t);           // called on OK: saves the value
  void (*extra)(char *buf, size_t n); // optional: writes a live text line below the bar
  const char *unit;                // after the number, or null
  const char *zero;                // text in place of 0 (for a setting that 0 switches off), or null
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
  sl.unit = sl.zero = nullptr;
  push(P_SLIDER);
}

void drawSlider() {
  titleBar(sl.title);
  char v[16];
  snprintf(v, sizeof(v), "%ld", (long)sl.v);
  if (sl.zero && sl.v == 0) text(sl.zero, kW / 2, 58, 4, kWhite, kBg, MC_DATUM);
  else if (sl.unit) { // the number and its unit, centred as one group
    int nw = textW(v, 6), uw = textW(sl.unit, 4);
    int x = (kW - nw - 8 - uw) / 2;
    text(v, x, 56, 6, kWhite, kBg, ML_DATUM);
    text(sl.unit, x + nw + 8, 62, 4, kDim, kBg, ML_DATUM);
  } else text(v, kW / 2, 56, 6, kWhite, kBg, MC_DATUM);
  // the bar, with the range limits below it
  const int bx = 30, bw = 260;
  g->drawRoundRect(bx, 92, bw, 12, 3, kDim);
  int fill = (int)((int64_t)(bw - 4) * (sl.v - sl.lo) / (sl.hi - sl.lo));
  g->fillRoundRect(bx + 2, 94, fill, 8, 2, kAmber);
  char lo[12], hi[12];
  snprintf(lo, sizeof(lo), "%ld", (long)sl.lo);
  snprintf(hi, sizeof(hi), "%ld", (long)sl.hi);
  text(sl.zero && sl.lo == 0 ? sl.zero : lo, bx, 108, 1, kDim);
  text(hi, bx + bw, 108, 1, kDim, kBg, TR_DATUM);
  if (sl.extra) {
    char e[96];
    sl.extra(e, sizeof(e));
    text(e, kW / 2, 130, 2, kDim, kBg, MC_DATUM);
  }
  footer(T(S_HINT_SLIDER));
}

void inputSlider(const In &in) {
  // a fast turn uses three times the step
  if (in.turn) {
    int32_t v = sl.v + in.turn * sl.step * (in.fast ? 3 : 1);
    if (v < sl.lo) v = sl.lo;
    if (v > sl.hi) v = sl.hi;
    if (v != sl.v) { sl.v = v; if (sl.live) sl.live(v); }
    dirty = true;
  }
  // hold: cancel and apply the old value again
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

// --- IPv4 address, octet by octet (an octet is one of its four numbers, 0..255) ---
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
    if (in.turn) { // a fast turn changes the octet by 10
      int v = ipe.o[ipe.cur] + in.turn * (in.fast ? 10 : 1);
      if (v < 0) v = 0;
      if (v > 255) v = 255;
      ipe.o[ipe.cur] = (uint8_t)v;
      dirty = true;
    }
    if (in.click || in.hold) { // a press goes to the next field (the usual sequence); a hold stays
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

// --- time of day: hours, minutes, seconds ---
struct {
  const char *title;
  int f[3];      // hour, minute, second
  int cur;       // 0..2 the fields, 3 OK, 4 Cancel
  bool editing;
  void (*done)(int hour, int minute, int second);
} te;

void openTime(const char *title, int hour, int minute, int second, void (*done)(int, int, int)) {
  te.title = title;
  te.f[0] = hour;
  te.f[1] = minute;
  te.f[2] = second;
  te.cur = 0;
  te.editing = true; // start in edit mode on the hours
  te.done = done;
  push(P_TIME);
}

void drawTime() {
  titleBar(te.title);
  const int w = 70, gap = 26, x0 = (kW - 3 * w - 2 * gap) / 2, y = 28, h = 62;
  for (int i = 0; i < 3; i++) {
    int x = x0 + i * (w + gap);
    bool sel = te.cur == i, edit = sel && te.editing;
    g->drawRoundRect(x, y, w, h, 6, sel ? kAmber : kFaint);
    if (sel) g->drawRoundRect(x + 1, y + 1, w - 2, h - 2, 5, kAmber);
    char c[4];
    snprintf(c, sizeof(c), "%02d", te.f[i]);
    text(c, x + w / 2, y + h / 2 + 1, 6, edit ? kAmber : kWhite, kBg, MC_DATUM);
    if (edit) arrows(x + w / 2, y - 2, y + h + 2, 6);
    if (i < 2) {
      g->fillCircle(x + w + gap / 2, 50, 3, kDim);
      g->fillCircle(x + w + gap / 2, 68, 3, kDim);
    }
  }
  okCancel(110, te.cur, 3);
  footer(te.editing ? T(S_HINT_NEXT) : T(S_HINT_FIELD));
}

void inputTime(const In &in) {
  if (te.editing) {
    if (in.turn) { // hours wrap at 24, the others at 60; a fast turn changes the others by 5
      int mod = te.cur == 0 ? 24 : 60;
      te.f[te.cur] = ((te.f[te.cur] + in.turn * (in.fast && te.cur > 0 ? 5 : 1)) % mod + mod) % mod;
      dirty = true;
    }
    if (in.click) { // hours -> minutes -> seconds -> OK
      te.cur++;
      te.editing = te.cur < 3;
      dirty = true;
    } else if (in.hold) { te.editing = false; dirty = true; }
    return;
  }
  if (!navFields(te.cur, 5, in)) return;
  if (te.cur < 3) { te.editing = true; dirty = true; }
  else if (te.cur == 3) {
    int h = te.f[0], m = te.f[1], sec = te.f[2];
    void (*fn)(int, int, int) = te.done;
    pop();
    if (fn) fn(h, m, sec);
  } else pop();
}

// --- IPv6 address: a hex keypad ---
// The user types the address in its written form. ":" ends a group, so leading zeros are
// not necessary. After four digits the next group starts automatically. "::" replaces the
// run of zero groups. The line below the entry field shows the full address, to make the
// short form clear. The prefix key enters the network part that the ats-mini uses now, or
// fe80:: when it has none. Then the user types only the host part.
struct {
  const char *title;
  char buf[40];
  int len;
  int key;               // 0..15 hex digits, then the special keys
  const char *note;      // short message that replaces the hint line
  void (*done)(const uint8_t *addr);
} v6e;
// The special keys: ":", "::", delete, prefix, OK.
enum : int { K6_COLON = 16, K6_GAP, K6_DEL, K6_PREFIX, K6_OK, K6_COUNT };

// Opens the keypad. The highlight starts on OK when there is an address, else on the prefix key.
void openIp6(const char *title, const uint8_t *addr, void (*done)(const uint8_t *)) {
  v6e.title = title;
  v6e.buf[0] = 0;
  if (addr && !ip6::isZero(addr)) ip6::format(addr, v6e.buf);
  v6e.len = (int)strlen(v6e.buf);
  v6e.key = v6e.len ? K6_OK : K6_PREFIX;
  v6e.note = nullptr;
  v6e.done = done;
  push(P_IP6);
}

void drawIp6() {
  titleBar(v6e.title);
  // entry field with a cursor; below it the full address, or a hint while it is not complete
  g->drawRoundRect(4, 23, kW - 8, 22, 3, kFaint);
  text(v6e.buf, 10, 26, 2, kWhite);
  g->fillRect(10 + textW(v6e.buf, 2) + 1, 40, 7, 2, kAmber);
  uint8_t a[16];
  bool valid = ip6::parse(v6e.buf, a);
  if (valid) {
    char full[40];
    ip6::expand(a, full);
    text(full, kW / 2, 49, 1, kDim, kBg, TC_DATUM);
  } else if (v6e.len) text(T(S_IP6_PARTIAL), kW / 2, 49, 1, kDim, kBg, TC_DATUM);

  // hex keys: 8 in each row
  for (int i = 0; i < 16; i++) {
    int x = (i % 8) * 40, y = 62 + (i / 8) * 27;
    bool sel = i == v6e.key;
    if (sel) g->fillRoundRect(x + 1, y, 38, 25, 4, kAmber);
    else g->drawRoundRect(x + 1, y, 38, 25, 4, kFaint);
    char c[2] = {"0123456789abcdef"[i], 0};
    text(c, x + 20, y + 13, 2, sel ? kOn : kWhite, sel ? kAmber : kBg, MC_DATUM);
  }
  // special keys; OK is marked when the address is valid
  static const int sx[6] = {0, 46, 92, 148, 252, 320};
  const char *label[5] = {":", "::", T(S_KEY_DEL), T(S_KEY_PREFIX), T(S_OK)};
  for (int i = 0; i < 5; i++) button(label[i], sx[i] + 1, 118, sx[i + 1] - sx[i] - 2, 24, v6e.key == 16 + i, i == 4 && valid);
  if (v6e.note) text(v6e.note, kW / 2, kH - 10, 1, kRed, kBg, TC_DATUM);
  else footer(T(S_HINT_TEXT));
}

// Adds `add` to the text when the result can still become an address. Returns false if it cannot.
bool ip6Type(const char *add) {
  char t[48];
  snprintf(t, sizeof(t), "%s%s", v6e.buf, add);
  if (strlen(t) > 39 || !ip6::partial(t)) return false;
  strcpy(v6e.buf, t);
  v6e.len = (int)strlen(t);
  return true;
}

void inputIp6(const In &in) {
  if (in.turn) {
    v6e.key = ((v6e.key + in.turn) % K6_COUNT + K6_COUNT) % K6_COUNT;
    v6e.note = nullptr;
    dirty = true;
  }
  if (in.hold) { pop(); return; }
  if (!in.click) return;
  dirty = true;
  v6e.note = nullptr;
  bool endsColon = v6e.len && v6e.buf[v6e.len - 1] == ':';
  if (v6e.key < 16) {
    char d[3] = {"0123456789abcdef"[v6e.key], 0, 0};
    if (!ip6Type(d)) { // the group is full: start the next group
      char nd[3] = {':', d[0], 0};
      if (!ip6Type(nd)) v6e.note = T(S_IP6_FULL);
    }
  } else if (v6e.key == K6_COLON) {
    if (!ip6Type(":")) v6e.note = T(S_IP6_FULL);
  } else if (v6e.key == K6_GAP) { // after a ":" one more colon makes the "::"
    if (!ip6Type(endsColon ? ":" : "::")) v6e.note = T(S_IP6_ONE_GAP);
  } else if (v6e.key == K6_DEL) {
    if (v6e.len) v6e.buf[--v6e.len] = 0;
  } else if (v6e.key == K6_PREFIX) {
    uint8_t a[16];
    if (wifimgr::curIp6Global(a)) snprintf(v6e.buf, sizeof(v6e.buf), "%x:%x:%x:%x:", ip6::group(a, 0), ip6::group(a, 1), ip6::group(a, 2), ip6::group(a, 3));
    else strcpy(v6e.buf, "fe80::");
    v6e.len = (int)strlen(v6e.buf);
  } else { // OK: accept only a complete address
    static uint8_t result[16];
    if (!ip6::parse(v6e.buf, result)) { v6e.note = T(S_IP6_PARTIAL); return; }
    void (*fn)(const uint8_t *) = v6e.done;
    pop();
    if (fn) fn(result);
  }
}

// --- choice: one of a few named options (at most 6) ---
struct {
  const char *title;
  char name[6][48];
  int n, cur;
  void (*done)(int);
  ListState ls;
} ch;

// Fill ch.name[0..n-1] before the call. `cur` is the option that is active now.
void openChoice(const char *title, int n, int cur, void (*done)(int)) {
  ch.title = title;
  ch.n = n;
  ch.cur = cur;
  ch.done = done;
  ch.ls = ListState();
  ch.ls.sel = cur + 1;
  push(P_CHOICE);
}

void choiceRow(int i, Row &r) {
  snprintf(r.label, sizeof(r.label), "%s", ch.name[i]);
  if (i == ch.cur) strcpy(r.value, T(S_SELECTED));
}

void inputChoice(const In &in) {
  int a = listInput(ch.n, ch.ls, in, dirty);
  if (a == -2) { pop(); return; }
  if (a < 0) return;
  void (*fn)(int) = ch.done;
  pop();
  if (fn) fn(a);
}

// --- Maidenhead locator, character by character ---
// The locator is a 6-character grid code for a position on the Earth. Each cell offers
// only its legal characters (A-R, 0-9, A-X). Thus the result is always a valid locator.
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

// Gives the first character and the number of characters that cell i permits.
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
  // distance to the transmitter, and the travel time of the signal for that distance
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
  else { // OK saves the locator; Cancel only closes the page
    if (le.cur == 6) eczas::setLocator(le.c);
    pop();
  }
}

// ---------------- clock ----------------
// UTC now in microseconds since 1970: the uptime timer plus the offset from the clock discipline.
int64_t utcNowUs() {
  uint64_t now = (uint64_t)esp_timer_get_time();
  return (int64_t)now + discipline::offsetAtUs(now);
}

// Gets the local time in the selected zone. Returns false while the clock is not set (not Locked).
bool localNow(struct tm &tm) {
  if (discipline::state() != discipline::State::Locked) return false;
  time_t t = (time_t)(utcNowUs() / 1000000LL);
  localtime_r(&t, &tm);
  return true;
}

// ---------------- settings actions ----------------
// apply*() changes the hardware. save*() also stores the value in NVS.
void applyBacklight(int32_t v) { backlight = (uint8_t)v; ledcWrite(PIN_LCD_BL, backlight); }
void saveBacklight(int32_t v) { applyBacklight(v); prefs::putInt("bl", v); }
void saveSleep(int32_t v) { sleepS = (uint16_t)v; prefs::putInt("sleep", v); }

// Switches the display and the backlight off, or on again. The display keeps the picture.
// It needs 120 ms to wake.
void setScreenOff(bool off) {
  if (off == screenOff) return;
  screenOff = off;
  if (off) {
    ledcWrite(PIN_LCD_BL, 0);
    tft.writecommand(0x28); // display off
    tft.writecommand(0x10); // sleep in
  } else {
    tft.writecommand(0x11); // sleep out
    delay(120);
    tft.writecommand(0x29); // display on
    ledcWrite(PIN_LCD_BL, backlight);
  }
}

// ADC level: the SI4732 output volume that feeds the ADC. volumeExtra() shows the raw ADC
// swing. It adds a warning when the signal comes near the limits of the 12-bit range (clipping).
void applyVolume(int32_t v) { radio::setVolume((uint8_t)v); }
void saveVolume(int32_t v) { applyVolume(v); prefs::putInt("adcvol", v); }
void volumeExtra(char *buf, size_t n) {
  capture::Stats cs = capture::stats();
  int span = cs.rawMax - cs.rawMin;
  int o = snprintf(buf, n, T(S_ADC_SWING_FMT), span);
  if ((cs.rawMax > 4000 || (cs.rawMin < 60 && span > 0)) && o > 0 && (size_t)o < n) snprintf(buf + o, n - o, "  %s", T(S_CLIPPING));
}

void saveCal(int32_t v) { eczas::setCalUs(v); } // receiver delay in microseconds
void doRestart() { restart::now(); }

// Restarts into the ROM USB bootloader. Then flashing needs no BOOT button. It also works
// when the USB port of the firmware does not.
void doBootloader() { usb_persist_restart(RESTART_BOOTLOADER); }

// ---------------- WiFi pages ----------------
// The scan results, the list states of the pages, and the SSID (network name) that waits
// for its password.
wifimgr::ScanResult scanList[20];
int scanCount = 0;
ListState scanLs, connLs, menuLs;
void selectConnRow(CRow row);
char pendingSsid[33];

// The password (PSK) is complete: save the network and return to the connectivity page.
void pskDone(const char *psk) {
  wifimgr::setCredentials(pendingSsid, psk);
  popTo(P_CONN);
  selectConnRow(C_STATUS); // highlight the status row to show the connection progress
}

// Opens the keyboard for the password of `ssid`: 8 to 63 characters.
void askPassword(const char *ssid) {
  snprintf(pendingSsid, sizeof(pendingSsid), "%s", ssid);
  static char title[96];
  snprintf(title, sizeof(title), T(S_PASSWORD_FMT), ssid);
  openText(title, "", 8, 63, pskDone);
}

// The user typed the name of a hidden network: ask if it needs a password.
void ssidDone(const char *ssid) {
  snprintf(pendingSsid, sizeof(pendingSsid), "%s", ssid);
  static char q[128];
  snprintf(q, sizeof(q), T(S_HIDDEN_Q_FMT), ssid);
  openConfirm(T(S_HIDDEN_T), q, [] { askPassword(pendingSsid); });
  // Yes continues to the password and is the probable answer: start on Yes.
  // No returns to the list of networks.
  cf.sel = 1;
}

// Shows "scanning", then scans for networks. The scan blocks: discard the knob input after it.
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

// Rows: the networks found, then "scan again", then "hidden network".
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
    if (scanList[a].open) { // an open network needs no password
      wifimgr::setCredentials(scanList[a].ssid, "");
      popTo(P_CONN);
      selectConnRow(C_STATUS);
    } else askPassword(scanList[a].ssid);
  } else if (a == scanCount) runScan();
  else openText(T(S_SSID_T), "", 1, 32, ssidDone);
}

// ---------------- connectivity ----------------
// One page for the wireless link. The first row selects the link (off, Bluetooth, WiFi).
// The rows below it are the settings of that link.
CRow connRows[12];
int connRowCount = 0;
ListState v4Ls, v6Ls, ntpLs, clocksLs, screenLs;
int infoPage = 0;

// Makes the list of rows for the current link and its settings.
void buildConnRows() {
  int n = 0;
  connRows[n++] = C_MODE;
  if (conn::mode() == conn::Mode::Wifi) {
    connRows[n++] = C_STATUS;
    connRows[n++] = C_NETWORK;
    if (wifimgr::hasCredentials()) connRows[n++] = C_PASSWORD;
    connRows[n++] = C_V4;
    connRows[n++] = C_V6;
    connRows[n++] = C_NTP;
    connRows[n++] = C_PSAVE;
    connRows[n++] = C_OTA;
    if (wifimgr::hasCredentials()) connRows[n++] = C_FORGET;
  } else if (conn::mode() == conn::Mode::Bluetooth) {
    connRows[n++] = C_STATUS;
    connRows[n++] = C_BT_SERVER;
    connRows[n++] = C_BT_SETTER;
    if (ble::config().setter) { connRows[n++] = C_BT_INTERVAL; connRows[n++] = C_BT_NOW; connRows[n++] = C_BT_LAST; }
  }
  connRowCount = n;
}

// Puts the highlight on `row`, when the page has that row.
void selectConnRow(CRow row) {
  buildConnRows();
  for (int i = 0; i < connRowCount; i++) if (connRows[i] == row) connLs.sel = i + 1;
}

const char *v4ModeName(const wifimgr::IpConfig &c) { return !c.on ? T(S_OFF) : c.dhcp ? T(S_DHCP_AUTO) : T(S_STATIC); }
const char *v6ModeName(wifimgr::V6Mode m) {
  return m == wifimgr::V6Mode::Off ? T(S_OFF) : m == wifimgr::V6Mode::Auto ? T(S_V6_AUTO) : T(S_STATIC);
}

// Lists the active modes of the NTP server, as in "unicast, multicast". Broadcast counts only with IPv4.
void ntpModes(char *buf, size_t n) {
  ntpserver::Config c = ntpserver::config();
  bool v4 = wifimgr::ipConfig().on;
  buf[0] = 0;
  const char *names[3] = {"unicast", "broadcast", "multicast"};
  bool on[3] = {c.unicast, c.broadcast && v4, c.multicast};
  for (int i = 0; i < 3; i++) {
    if (!on[i]) continue;
    size_t o = strlen(buf);
    snprintf(buf + o, n - o, o ? ", %s" : "%s", names[i]);
  }
  if (!buf[0]) snprintf(buf, n, "%s", T(S_OFF));
}

// Formats minutes. From 60 minutes it shows full hours.
void fmtMinutes(char *buf, size_t n, int minutes) {
  if (minutes < 60) snprintf(buf, n, T(S_AGE_MIN_FMT), (unsigned long)minutes);
  else snprintf(buf, n, T(S_AGE_H_FMT), (unsigned long)(minutes / 60));
}

// Fills row i of the connectivity page: the label and the current value.
void connRow(int i, Row &r) {
  bool bt = conn::mode() == conn::Mode::Bluetooth;
  switch (connRows[i]) {
    case C_MODE:
      strcpy(r.label, T(S_CONN_MODE));
      snprintf(r.value, sizeof(r.value), "%s", connModeName(conn::mode()));
      break;
    case C_STATUS:
      strcpy(r.label, T(S_STATUS));
      if (bt) snprintf(r.value, sizeof(r.value), "%s", btStateText());
      else wifiValue(r.value, sizeof(r.value));
      break;
    case C_NETWORK:
      strcpy(r.label, T(S_NETWORK));
      snprintf(r.value, sizeof(r.value), "%.22s", wifimgr::hasCredentials() ? wifimgr::ssid() : T(S_CHOOSE));
      break;
    case C_PASSWORD: strcpy(r.label, T(S_CHANGE_PW)); break;
    case C_V4: strcpy(r.label, "IPv4"); snprintf(r.value, sizeof(r.value), "%s", v4ModeName(wifimgr::ipConfig())); break;
    case C_V6: strcpy(r.label, "IPv6"); snprintf(r.value, sizeof(r.value), "%s", v6ModeName(wifimgr::ip6Config().mode)); break;
    case C_NTP: strcpy(r.label, "NTP"); ntpModes(r.value, sizeof(r.value)); break;
    case C_PSAVE:
      strcpy(r.label, T(S_PSAVE));
      strcpy(r.value, wifimgr::powerSave() ? T(S_PSAVE_ON) : T(S_PSAVE_OFF));
      break;
    case C_OTA: { // the value shows the password, so the user can copy it to "make ota"
      strcpy(r.label, T(S_OTA));
      snprintf(r.value, sizeof(r.value), "%s", ota::password()[0] ? ota::password() : T(S_OFF));
      // A long password does not fit next to the label: shorten it and end it with "..".
      // The keyboard (press the row, then the password option) shows the whole password.
      int room = (kW - 12) - (10 + textW(r.label, 2)) - 12;
      int len = (int)strlen(r.value);
      if (textW(r.value, 2) > room) {
        // Remove characters until the text with ".." fits. len + 2 < sizeof(r.value) here.
        do {
          len--;
          memcpy(r.value + len, "..", 3);
        } while (len > 1 && textW(r.value, 2) > room);
      }
      break;
    }
    case C_FORGET: strcpy(r.label, T(S_FORGET)); break;
    case C_BT_SERVER: {
      strcpy(r.label, T(S_BT_SERVER));
      int clients = ble::status().clients;
      if (!ble::config().server) strcpy(r.value, T(S_OFF));
      else if (clients) snprintf(r.value, sizeof(r.value), T(S_BT_CLIENTS_FMT), clients);
      else strcpy(r.value, T(S_ON));
      break;
    }
    case C_BT_SETTER: strcpy(r.label, T(S_BT_SETTER)); strcpy(r.value, ble::config().setter ? T(S_ON) : T(S_OFF)); break;
    case C_BT_INTERVAL:
      snprintf(r.label, sizeof(r.label), "  %s", T(S_BT_INTERVAL));
      fmtMinutes(r.value, sizeof(r.value), ble::config().intervalMin);
      break;
    case C_BT_NOW: snprintf(r.label, sizeof(r.label), "  %s", T(S_BT_NOW)); break;
    case C_BT_LAST: {
      snprintf(r.label, sizeof(r.label), "  %s", T(S_BT_LAST));
      ble::Status st = ble::status();
      if (st.roundAgeS == UINT32_MAX) strcpy(r.value, "-");
      else snprintf(r.value, sizeof(r.value), T(S_BT_LAST_FMT), st.set, st.found);
      break;
    }
  }
}

// IPv4 and IPv6 cannot both be off: the link mode "off" does that. Ask, then switch the link off.
void bothOffYes() {
  conn::setMode(conn::Mode::Off);
  popTo(P_CONN);
  connLs.sel = 1;
}
void askBothOff() { openConfirm(T(S_WIFI_T), T(S_BOTH_OFF_Q), bothOffYes); }

// --- IPv4 ---
V4Row v4Rows[5];
int v4RowCount = 0;

// The address rows show only in static mode.
void buildV4Rows() {
  wifimgr::IpConfig c = wifimgr::ipConfig();
  int n = 0;
  v4Rows[n++] = V4_MODE;
  if (c.on && !c.dhcp) { v4Rows[n++] = V4_IP; v4Rows[n++] = V4_MASK; v4Rows[n++] = V4_GW; v4Rows[n++] = V4_DNS; }
  v4RowCount = n;
}

void v4Row(int i, Row &r) {
  wifimgr::IpConfig c = wifimgr::ipConfig();
  switch (v4Rows[i]) {
    case V4_MODE: strcpy(r.label, T(S_ADDRESS)); snprintf(r.value, sizeof(r.value), "%s", v4ModeName(c)); break;
    case V4_IP: snprintf(r.label, sizeof(r.label), "  %s", T(S_IP)); fmtIp(r.value, sizeof(r.value), c.ip); break;
    case V4_MASK: snprintf(r.label, sizeof(r.label), "  %s", T(S_MASK)); fmtIp(r.value, sizeof(r.value), c.mask); break;
    case V4_GW: snprintf(r.label, sizeof(r.label), "  %s", T(S_GW)); fmtIp(r.value, sizeof(r.value), c.gw); break;
    case V4_DNS: snprintf(r.label, sizeof(r.label), "  %s", T(S_DNS)); fmtIp(r.value, sizeof(r.value), c.dns); break;
  }
}

// Saves one static IPv4 value: 0 = address, 1 = mask, 2 = gateway, other = DNS.
void setCfgField(int which, uint32_t v) {
  wifimgr::IpConfig c = wifimgr::ipConfig();
  if (which == 0) c.ip = v;
  else if (which == 1) c.mask = v;
  else if (which == 2) c.gw = v;
  else c.dns = v;
  wifimgr::setIpConfig(c);
}

void v4ModeDone(int m) { // 0 off, 1 DHCP (the network gives the address), 2 static
  wifimgr::IpConfig c = wifimgr::ipConfig();
  if (m == 0) {
    if (wifimgr::ip6Config().mode == wifimgr::V6Mode::Off) { askBothOff(); return; }
    c.on = false;
  } else if (m == 1) { c.on = true; c.dhcp = true; }
  else {
    // change to static: start with the values from DHCP, if there are any
    if (c.on && c.dhcp && wifimgr::curIp()) { c.ip = wifimgr::curIp(); c.mask = wifimgr::curMask(); c.gw = wifimgr::curGw(); c.dns = wifimgr::curDns(); }
    c.on = true;
    c.dhcp = false;
  }
  wifimgr::setIpConfig(c);
}

void inputV4(const In &in) {
  buildV4Rows();
  int a = listInput(v4RowCount, v4Ls, in, dirty);
  if (a == -2) { pop(); return; }
  if (a < 0) return;
  wifimgr::IpConfig c = wifimgr::ipConfig();
  switch (v4Rows[a]) {
    case V4_MODE:
      snprintf(ch.name[0], sizeof(ch.name[0]), "%s", T(S_OFF));
      snprintf(ch.name[1], sizeof(ch.name[1]), "%s", T(S_DHCP_AUTO));
      snprintf(ch.name[2], sizeof(ch.name[2]), "%s", T(S_STATIC));
      openChoice("IPv4", 3, !c.on ? 0 : c.dhcp ? 1 : 2, v4ModeDone);
      break;
    case V4_IP: openIp(T(S_IP), c.ip, [](uint32_t v) { setCfgField(0, v); }); break;
    case V4_MASK: openIp(T(S_MASK), c.mask, [](uint32_t v) { setCfgField(1, v); }); break;
    case V4_GW: openIp(T(S_GW), c.gw, [](uint32_t v) { setCfgField(2, v); }); break;
    case V4_DNS: openIp(T(S_DNS), c.dns, [](uint32_t v) { setCfgField(3, v); }); break;
  }
}

// --- IPv6 ---
// The address row shows the static address. In automatic mode it shows the address from
// the network. That address is read-only: a press opens the status page.
int v6RowCount() { return wifimgr::ip6Config().mode == wifimgr::V6Mode::Off ? 1 : 2; }

void v6Row(int i, Row &r) {
  wifimgr::Ip6Config c = wifimgr::ip6Config();
  if (i == V6_MODE) {
    strcpy(r.label, T(S_ADDRESS));
    snprintf(r.value, sizeof(r.value), "%s", v6ModeName(c.mode));
    return;
  }
  snprintf(r.label, sizeof(r.label), "  %s", T(S_IP));
  uint8_t a[16];
  if (c.mode == wifimgr::V6Mode::Static) ip6::shortForm(c.addr, r.value, sizeof(r.value), 24);
  else if (wifimgr::curIp6Global(a) || wifimgr::curIp6Local(a)) ip6::shortForm(a, r.value, sizeof(r.value), 24);
  else strcpy(r.value, "-");
}

void v6AddrDone(const uint8_t *addr) { // the user typed a static address: this also selects static mode
  wifimgr::Ip6Config c = wifimgr::ip6Config();
  c.mode = wifimgr::V6Mode::Static;
  memcpy(c.addr, addr, 16);
  wifimgr::setIp6Config(c);
}

void v6ModeDone(int m) { // 0 off, 1 automatic, 2 static
  wifimgr::Ip6Config c = wifimgr::ip6Config();
  if (m == 0) {
    if (!wifimgr::ipConfig().on) { askBothOff(); return; }
    c.mode = wifimgr::V6Mode::Off;
  } else if (m == 1) c.mode = wifimgr::V6Mode::Auto;
  else {
    if (ip6::isZero(c.addr)) { openIp6(T(S_IP6_T), c.addr, v6AddrDone); return; } // static needs an address first
    c.mode = wifimgr::V6Mode::Static;
  }
  wifimgr::setIp6Config(c);
}

void inputV6(const In &in) {
  int a = listInput(v6RowCount(), v6Ls, in, dirty);
  if (a == -2) { pop(); return; }
  if (a < 0) return;
  wifimgr::Ip6Config c = wifimgr::ip6Config();
  if (a == V6_MODE) {
    snprintf(ch.name[0], sizeof(ch.name[0]), "%s", T(S_OFF));
    snprintf(ch.name[1], sizeof(ch.name[1]), "%s", T(S_V6_AUTO));
    snprintf(ch.name[2], sizeof(ch.name[2]), "%s", T(S_STATIC));
    openChoice("IPv6", 3, (int)c.mode, v6ModeDone);
  } else if (c.mode == wifimgr::V6Mode::Static) openIp6(T(S_IP6_T), c.addr, v6AddrDone);
  else { infoPage = 2; push(P_INFO); }
}

// --- NTP modes ---
void ntpRow(int i, Row &r) {
  ntpserver::Config c = ntpserver::config();
  switch (i) {
    case N_UNICAST: strcpy(r.label, T(S_NTP_UNICAST)); strcpy(r.value, c.unicast ? T(S_ON) : T(S_OFF)); break;
    case N_BROADCAST:
      strcpy(r.label, T(S_NTP_BROADCAST));
      // IPv6 has no broadcast: this mode needs IPv4
      snprintf(r.value, sizeof(r.value), "%s", !wifimgr::ipConfig().on ? T(S_NTP_NEEDS_V4) : c.broadcast ? T(S_ON) : T(S_OFF));
      break;
    case N_MULTICAST: strcpy(r.label, T(S_NTP_MULTICAST)); strcpy(r.value, c.multicast ? T(S_ON) : T(S_OFF)); break;
    case N_INTERVAL:
      strcpy(r.label, T(S_NTP_INTERVAL));
      snprintf(r.value, sizeof(r.value), T(S_AGE_S_FMT), (unsigned long)c.intervalS);
      break;
  }
}

void inputNtp(const In &in) {
  int a = listInput(N_COUNT, ntpLs, in, dirty);
  if (a == -2) { pop(); return; }
  if (a < 0) return;
  ntpserver::Config c = ntpserver::config();
  dirty = true;
  switch (a) {
    case N_UNICAST: c.unicast = !c.unicast; ntpserver::setConfig(c); break;
    case N_BROADCAST: if (wifimgr::ipConfig().on) { c.broadcast = !c.broadcast; ntpserver::setConfig(c); } break;
    case N_MULTICAST: c.multicast = !c.multicast; ntpserver::setConfig(c); break;
    case N_INTERVAL: // the options are 16, 32 and 64 s
      for (int i = 0; i < 3; i++) snprintf(ch.name[i], sizeof(ch.name[i]), T(S_AGE_S_FMT), (unsigned long)(16 << i));
      openChoice(T(S_NTP_INTERVAL), 3, c.intervalS == 16 ? 0 : c.intervalS == 32 ? 1 : 2, [](int i) {
        ntpserver::Config n = ntpserver::config();
        n.intervalS = (uint8_t)(16 << i);
        ntpserver::setConfig(n);
      });
      break;
  }
}

// --- Bluetooth: the clocks that the last round found, and the result for each ---
ble::Device clockList[ble::kMaxDevices];
int clockCount = 0;

void clocksRow(int i, Row &r) {
  snprintf(r.label, sizeof(r.label), "%s", clockList[i].name);
  strcpy(r.value, clockList[i].ok ? T(S_BT_SET_OK) : T(S_BT_SET_FAIL));
}

// A press or a hold closes the list.
void inputClocks(const In &in) {
  if (listInput(clockCount, clocksLs, in, dirty) != -1) pop();
}

const int kBtIntervals[4] = {15, 60, 360, 1440}; // options for the time between rounds, in minutes

// Does the action of the pressed row on the connectivity page.
void inputConn(const In &in) {
  buildConnRows();
  int a = listInput(connRowCount, connLs, in, dirty);
  if (a == -2) { pop(); return; }
  if (a < 0) return;
  bool bt = conn::mode() == conn::Mode::Bluetooth;
  ble::Config bc = ble::config();
  dirty = true;
  switch (connRows[a]) {
    case C_MODE:
      for (int i = 0; i < 3; i++) snprintf(ch.name[i], sizeof(ch.name[i]), "%s", connModeName((conn::Mode)i));
      openChoice(T(S_CONN_MODE), 3, (int)conn::mode(), [](int i) { conn::setMode((conn::Mode)i); connLs.sel = 1; });
      break;
    case C_STATUS: if (!bt) { infoPage = 2; push(P_INFO); } break;
    case C_NETWORK: push(P_SCAN); runScan(); break;
    case C_PASSWORD: askPassword(wifimgr::ssid()); break;
    case C_V4: v4Ls = ListState(); v4Ls.sel = 1; push(P_V4); break;
    case C_V6: v6Ls = ListState(); v6Ls.sel = 1; push(P_V6); break;
    case C_NTP: ntpLs = ListState(); ntpLs.sel = 1; push(P_NTP); break;
    case C_PSAVE: wifimgr::setPowerSave(!wifimgr::powerSave()); break;
    case C_OTA:
      snprintf(ch.name[0], sizeof(ch.name[0]), "%s", T(S_OFF));
      snprintf(ch.name[1], sizeof(ch.name[1]), "%s", T(S_OTA_SET));
      openChoice(T(S_OTA), 2, ota::password()[0] ? 1 : 0, [](int i) {
        if (i == 0) { ota::setPassword(""); return; }
        // The keyboard starts with the current password, or with a random one when the update is off.
        static char init[ota::kMaxLen + 1];
        if (ota::password()[0]) snprintf(init, sizeof(init), "%s", ota::password());
        else ota::suggest(init, sizeof(init));
        openText(T(S_OTA_PW_T), init, ota::kMinLen, ota::kMaxLen, [](const char *pw) { ota::setPassword(pw); });
      });
      break;
    case C_FORGET: {
      static char q[128];
      snprintf(q, sizeof(q), T(S_FORGET_Q_FMT), wifimgr::ssid());
      openConfirm(T(S_WIFI_T), q, [] { wifimgr::forget(); connLs.sel = 1; });
      break;
    }
    case C_BT_SERVER: bc.server = !bc.server; ble::setConfig(bc); break;
    case C_BT_SETTER: bc.setter = !bc.setter; ble::setConfig(bc); break;
    case C_BT_INTERVAL: {
      int cur = 1;
      for (int i = 0; i < 4; i++) {
        fmtMinutes(ch.name[i], sizeof(ch.name[i]), kBtIntervals[i]);
        if (kBtIntervals[i] == bc.intervalMin) cur = i;
      }
      openChoice(T(S_BT_INTERVAL), 4, cur, [](int i) {
        ble::Config n = ble::config();
        n.intervalMin = (uint16_t)kBtIntervals[i];
        ble::setConfig(n);
      });
      break;
    }
    case C_BT_NOW: ble::setNow(); selectConnRow(C_STATUS); break; // show the progress
    case C_BT_LAST:
      clockCount = ble::devices(clockList);
      clocksLs = ListState();
      push(P_CLOCKS);
      break;
  }
}

// ---------------- screen: brightness and sleep ----------------
// Formats the sleep time in seconds. 0 shows as "off".
void fmtSleep(char *buf, size_t n, int seconds) {
  if (seconds) snprintf(buf, n, T(S_AGE_S_FMT), (unsigned long)seconds);
  else snprintf(buf, n, "%s", T(S_OFF));
}

void screenRow(int i, Row &r) {
  if (i == SC_BRIGHT) { strcpy(r.label, T(S_SCR_BRIGHT)); snprintf(r.value, sizeof(r.value), "%d", backlight); }
  else { strcpy(r.label, T(S_SCR_SLEEP)); fmtSleep(r.value, sizeof(r.value), sleepS); }
}

void inputScreen(const In &in) {
  int a = listInput(SC_COUNT, screenLs, in, dirty);
  if (a == -2) { pop(); return; }
  if (a == SC_BRIGHT) openSlider(T(S_SCR_BRIGHT), backlight, 10, 255, 5, applyBacklight, saveBacklight);
  else if (a == SC_SLEEP) {
    openSlider(T(S_SCR_SLEEP), sleepS, 0, 600, 5, nullptr, saveSleep);
    // the unit in this language: the text after the number in the "%lu s" format
    static char unit[12];
    const char *sp = strchr(T(S_AGE_S_FMT), ' ');
    snprintf(unit, sizeof(unit), "%s", sp ? sp + 1 : "s");
    sl.unit = unit;
    sl.zero = T(S_OFF);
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
  snprintf(r.label, sizeof(r.label), "%s", langName(i)); // each name is in its own language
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
// A turn shows the scheme on the list itself. A press keeps it. Back restores the saved scheme.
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
// The alarms page has one row for each alarm, then the sound test row.
ListState alarmsLs, alarmLs;
int alarmEdit = 0; // index of the alarm on the edit page

void alarmsRow(int i, Row &r) {
  if (i == alarmclock::kCount) {
    strcpy(r.label, T(S_SOUND_ROW));
    snprintf(r.value, sizeof(r.value), T(S_VOLUME_FMT), alarmclock::volume());
    return;
  }
  alarmclock::Alarm a = alarmclock::get(i);
  snprintf(r.label, sizeof(r.label), "%02d:%02d:%02d   %s", a.hour, a.minute, a.second, T(S_REPEAT_0 + a.repeat));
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

// Rows of the edit page of one alarm.
enum ARow : uint8_t { A_ENABLED, A_TIME, A_REPEAT, A_COUNT };

void alarmRow(int i, Row &r) {
  alarmclock::Alarm a = alarmclock::get(alarmEdit);
  switch (i) {
    case A_ENABLED: strcpy(r.label, T(S_ALARM)); strcpy(r.value, a.enabled ? T(S_ON) : T(S_OFF)); break;
    case A_TIME: strcpy(r.label, T(S_TIME)); snprintf(r.value, sizeof(r.value), "%02d:%02d:%02d", a.hour, a.minute, a.second); break;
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
      openTime(T(S_ALARM_TIME_T), a.hour, a.minute, a.second, [](int h, int m, int sec) {
        alarmclock::Alarm b = alarmclock::get(alarmEdit);
        b.hour = (uint8_t)h;
        b.minute = (uint8_t)m;
        b.second = (uint8_t)sec;
        b.enabled = 1; // a new time also switches the alarm on
        alarmclock::set(alarmEdit, b);
      });
      break;
    case A_REPEAT: a.repeat = (uint8_t)((a.repeat + 1) % alarmclock::kRepeatCount); alarmclock::set(alarmEdit, a); break;
  }
}

// The screen while an alarm or the sound test rings. It changes colour each 400 ms.
// An alarm shows its time. The sound test shows the volume and how to change it.
void drawRinging() {
  bool blink = (millis() / 400) % 2;
  g->fillRect(0, 0, kW, kH, blink ? kAmber : kBg);
  uint16_t fg = blink ? kOn : kAmber, bg = blink ? kAmber : kBg;
  int idx = alarmclock::ringingIndex();
  char t[48] = "";
  text(idx < 0 ? T(S_RING_TEST) : T(S_RING_ALARM), kW / 2, 34, 4, fg, bg, MC_DATUM);
  if (idx >= 0) {
    alarmclock::Alarm a = alarmclock::get(idx);
    if (a.second) snprintf(t, sizeof(t), "%02d:%02d:%02d", a.hour, a.minute, a.second);
    else snprintf(t, sizeof(t), "%02d:%02d", a.hour, a.minute);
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

// Fills row i of the main menu: the label and the current value.
void menuRow(int i, Row &r) {
  switch (i) {
    case M_CONN:
      strcpy(r.label, T(S_M_CONN));
      connValue(r.value, sizeof(r.value));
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
      if (sleepS) { // brightness, then the sleep time
        char t[24];
        fmtSleep(t, sizeof(t), sleepS);
        snprintf(r.value, sizeof(r.value), "%d,  %s", backlight, t);
      } else snprintf(r.value, sizeof(r.value), "%d", backlight);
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

// Does the action of the pressed row on the main menu.
void inputMenu(const In &in) {
  int a = listInput(M_COUNT, menuLs, in, dirty);
  if (a == -2) { pop(); return; }
  switch (a) {
    case M_CONN: connLs = ListState(); connLs.sel = 1; push(P_CONN); break;
    case M_LOC: openLocator(); break;
    case M_CAL: openNumber(T(S_M_CAL), "\xC2\xB5s", eczas::calUs(), eczas::kCalMinUs, eczas::kCalMaxUs, saveCal); break;
    case M_ROT: // turn the home screen by a quarter turn
      rotation = (uint8_t)((rotation + 1) & 3);
      prefs::putInt("rot", rotation);
      dirty = true;
      break;
    case M_VOL: openSlider(T(S_VOL_T), radio::volume(), 30, 63, 1, applyVolume, saveVolume, volumeExtra); break;
    case M_BL: screenLs = ListState(); screenLs.sel = 1; push(P_SCREEN); break;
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

// The data that the home screen shows. homeState() fills it.
struct HomeState {
  bool haveTime;
  struct tm tm;
  const char *badge;   // name of the sync state: LOCKED, HOLDOVER, ...
  uint16_t badgeColor;
  char line1[64];      // locked: accuracy; else the thing that the receiver waits for
  char line2[64];      // locked: age of the last frame
  char wide[64 + 4 + 64]; // line1 and line2 on one line
  bool accuracy;       // line1 is a +/- value
  int quality;         // signal quality, 0 = no signal
  char alarm[12];      // next alarm "07:00" ("07:00:30" when it has seconds) or empty
};
void homeState(HomeState &h);

// ---------------- info pages ----------------
// Five status pages: receiver, clock, network, system, about. A turn changes the page.
constexpr int kInfoPages = 5;
const Str kInfoTitles[kInfoPages] = {S_I_RX, S_I_CLOCK, S_I_NET, S_I_SYS, S_I_ABOUT};

// Draws one line with a label and a value at infoY, then moves infoY down.
int infoY;
void infoLine(const char *label, const char *value) {
  text(label, 8, infoY, 2, kDim);
  text(value, 118, infoY, 2, kWhite);
  infoY += 19;
}

void drawInfo() {
  char right[24], v[96]; // two ints and "/"
  snprintf(right, sizeof(right), "%d/%d", infoPage + 1, kInfoPages);
  titleBar(T(kInfoTitles[infoPage]), right);
  infoY = 23;
  eczas::Stats es = eczas::stats();
  if (infoPage == 0) { // receiver: signal, tone, carrier lock, frame counters, last decode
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
  } else if (infoPage == 1) { // clock: state, accuracy, corrections, crystal error, delays, PPS, NTP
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
  } else if (infoPage == 2 && conn::mode() == conn::Mode::Wifi) { // network with WiFi
    bool up = wifimgr::state() == wifimgr::State::Connected;
    wifimgr::IpConfig c = wifimgr::ipConfig();
    wifimgr::Ip6Config c6 = wifimgr::ip6Config();
    snprintf(v, sizeof(v), "%.26s", wifimgr::hasCredentials() ? wifimgr::ssid() : "-");
    infoLine(T(S_NETWORK), v);
    if (up) snprintf(v, sizeof(v), T(S_CONN_FMT), wifimgr::rssi());
    else snprintf(v, sizeof(v), "%s", wifiStateText());
    infoLine(T(S_STATUS), v);
    if (!c.on) snprintf(v, sizeof(v), "%s", T(S_OFF));
    else { // address, prefix length (the 1 bits of the mask) and its source
      uint32_t ip = up ? wifimgr::curIp() : c.dhcp ? 0 : c.ip, mask = up ? wifimgr::curMask() : c.dhcp ? 0 : c.mask;
      fmtIp(v, sizeof(v), ip);
      snprintf(v + strlen(v), sizeof(v) - strlen(v), "/%d (%s)", __builtin_popcount(mask), c.dhcp ? "DHCP" : T(S_STATIC));
    }
    infoLine("IPv4", v);
    if (c.on) {
      fmtIp(v, sizeof(v), up ? wifimgr::curGw() : c.dhcp ? 0 : c.gw);
      infoLine(T(S_GW), v);
    }
    infoLine("IPv6", v6ModeName(c6.mode));
    if (c6.mode != wifimgr::V6Mode::Off) { // the full addresses, in the small font across the screen
      uint8_t a[16];
      char full[48];
      for (int k = 0; k < 2; k++) {
        if (!(k == 0 ? wifimgr::curIp6Global(a) : wifimgr::curIp6Local(a))) continue;
        ip6::format(a, full);
        text(full, 8, infoY, 1, kWhite);
        infoY += 12;
      }
    }
  } else if (infoPage == 2) { // network with Bluetooth or with the link off
    infoLine(T(S_CONN_MODE), connModeName(conn::mode()));
    if (conn::mode() == conn::Mode::Bluetooth) {
      ble::Status bs = ble::status();
      ble::Config bc = ble::config();
      infoLine(T(S_STATUS), btStateText());
      if (!bc.server) snprintf(v, sizeof(v), "%s", T(S_OFF));
      else if (bs.clients) snprintf(v, sizeof(v), T(S_BT_CLIENTS_FMT), bs.clients);
      else snprintf(v, sizeof(v), "%s", T(S_ON));
      infoLine(T(S_BT_SERVER), v);
      if (!bc.setter) snprintf(v, sizeof(v), "%s", T(S_OFF));
      else if (bs.roundAgeS == UINT32_MAX) snprintf(v, sizeof(v), "%s", T(S_ON));
      else {
        char age[24];
        fmtAge(age, sizeof(age), bs.roundAgeS);
        int o = snprintf(v, sizeof(v), T(S_BT_LAST_FMT), bs.set, bs.found);
        snprintf(v + o, sizeof(v) - o, "  (%s)", age);
      }
      infoLine(T(S_BT_SETTER), v);
    }
  } else if (infoPage == 3) { // system: firmware, SI4732, frame flags, memory, ADC, uptime, MAC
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
    snprintf(v, sizeof(v), "%s", WiFi.macAddress().c_str());
    infoLine("MAC", v);
  } else { // about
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
// The home screen shows the time and how much to trust it. It has no counters, because
// they grow without limit (the info pages have them). It has only values that keep their size.
// State of the PPS lamp (PPS: one pulse each second), and the second that was drawn last.
uint32_t ppsSeen = 0, ppsDotUntil = 0;
bool ppsDotOn = false;
uint32_t homeSecond = 0;

void homeState(HomeState &h) {
  discipline::State st = discipline::state();
  eczas::Stats es = eczas::stats();
  uint32_t age = discipline::lastFrameAgeS();
  h.haveTime = localNow(h.tm);
  h.quality = eczas::quality();
  h.accuracy = false;
  h.line1[0] = h.line2[0] = h.alarm[0] = 0;
  // next alarm; the seconds show only when they are not 0
  uint8_t ah, am, as;
  if (h.haveTime && alarmclock::next(&h.tm, ah, am, as)) {
    if (as) snprintf(h.alarm, sizeof(h.alarm), "%02d:%02d:%02d", ah, am, as);
    else snprintf(h.alarm, sizeof(h.alarm), "%02d:%02d", ah, am);
  }

  // SEARCHING = no signal. ACQUIRING = a carrier (coherence above 0.5) or frame activity in
  // the last 30 s. PROVISIONAL = one valid frame. LOCKED = two frames agree and the clock is
  // set. HOLDOVER = locked, but no frame for 10 minutes: the crystal keeps the time.
  if (st == discipline::State::Locked) {
    bool hold = age != UINT32_MAX && age > 600;
    // the state names are the same in each language, as on the serial status line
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

// The badge is the name of the sync state in a coloured box.
int badgeWidth(const char *name) { return textW(name, 2) + 16; }

void drawBadge(int x, int y, const HomeState &h) {
  int w = badgeWidth(h.badge);
  g->fillRoundRect(x, y, w, 18, 5, h.badgeColor);
  text(h.badge, x + w / 2, y + 9, 2, kOn, h.badgeColor, MC_DATUM);
}

// Reception history: one bar for each 30 s, newest on the right. The green height is the
// number of frames used for the clock (2 to 3 is a full signal; 4 fills the bar). A red mark
// means frames came but noise destroyed all of them. A dot means no frames.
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

// Draws the start of the top line of the home screen: the wireless link. WiFi shows signal
// bars and the address, or the reason for no address. Bluetooth shows its name. `maxChars`
// is the space before the icons on the right.
void drawNetLine(int maxChars) {
  char buf[128];
  if (conn::mode() == conn::Mode::Off) return;
  if (conn::mode() == conn::Mode::Bluetooth) {
    ble::Phase ph = ble::status().phase;
    text("Bluetooth", 4, 3, 1, ph == ble::Phase::Starting || ph == ble::Phase::Off ? kDim : kWhite);
    return;
  }
  bool up = wifimgr::state() == wifimgr::State::Connected && curAddress(buf, sizeof(buf), maxChars);
  if (up) drawBars(4, 12, 4, rssiBars(wifimgr::rssi()), kGreen);
  else if (wifimgr::hasCredentials()) snprintf(buf, sizeof(buf), T(S_WIFI_STATE_FMT), wifiStateText());
  else snprintf(buf, sizeof(buf), "%s", T(S_WIFI_OFF));
  text(buf, up ? 32 : 4, 3, 1, up ? kWhite : kDim);
}

// PPS lamp: filled for a short time after each pulse, else an empty circle.
void ppsDot(int x, int y) {
  if (ppsDotOn) g->fillCircle(x, y, 3, kGreen);
  else g->drawCircle(x, y, 3, kFaint);
}

// Draws the battery with its right edge at xr: the charge in quarters, or a lightning bolt on USB power.
void drawBattery(int xr, int y) {
  int x = xr - 20;
  g->drawRoundRect(x, y, 18, 9, 2, kDim);
  g->fillRect(x + 18, y + 3, 2, 3, kDim);
  if (battery::external()) {
    g->fillRect(x + 2, y + 2, 14, 5, kGreen);
    static const uint8_t bolt[7][2] = {{10, 2}, {9, 2}, {8, 2}, {6, 6}, {8, 2}, {7, 2}, {6, 2}}; // x and width of each row
    for (int r = 0; r < 7; r++) g->drawFastHLine(x + bolt[r][0], y + 1 + r, bolt[r][1], kBg);
  } else {
    int lv = battery::level();
    g->fillRect(x + 2, y + 2, lv == 3 ? 14 : 3 + 4 * lv, 5, lv ? kGreen : kRed);
  }
}

void drawPanel(const HomeState &h, bool land); // the lower part of the home screen, below

void drawHomeLandscape(const HomeState &h) {
  char buf[128];
  // top line: the link on the left; the next alarm, the battery and the PPS lamp on the right
  drawNetLine(h.alarm[0] ? 24 : 39);
  if (h.alarm[0]) { snprintf(buf, sizeof(buf), T(S_ALARM_AT_FMT), h.alarm); text(buf, kW - 42, 3, 1, kAmber, kBg, TR_DATUM); }
  drawBattery(kW - 14, 2);
  ppsDot(kW - 6, 6);

  // the time, then the date and the zone name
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

  // sync: badge, then accuracy and age (or the wait text), centred as one group
  int bw = badgeWidth(h.badge);
  int x = (kW - (bw + 10 + textW(h.wide, 2))) / 2;
  if (x < 2) x = 2;
  drawBadge(x, 90, h);
  text(h.wide, x + bw + 10, 91, 2, kWhite);

  // the lower part: the panel that the knob selects
  drawPanel(h, true);
}

void drawHomePortrait(const HomeState &h) {
  const int w = kH, cx = kH / 2; // 170 wide, 320 tall
  char buf[128];
  drawNetLine(16);
  drawBattery(w - 14, 2);
  ppsDot(w - 6, 6);

  // the time: large hours and minutes, the seconds below
  if (h.haveTime) snprintf(buf, sizeof(buf), "%02d:%02d", h.tm.tm_hour, h.tm.tm_min);
  else strcpy(buf, "--:--");
  text(buf, cx, 48, 7, h.haveTime ? kAmber : kFaint, kBg, MC_DATUM);
  if (h.haveTime) {
    snprintf(buf, sizeof(buf), "%02d", h.tm.tm_sec);
    text(buf, cx, 92, 4, kAmber, kBg, MC_DATUM);
    int fill = (w - 20) * h.tm.tm_sec / 59; // a bar that fills during the minute
    g->fillRect(10, 108, w - 20, 2, kFaint);
    g->fillRect(10, 108, fill, 2, kAmber);
    // the date, then the zone name and the next alarm
    char zone[12], al[48] = "";
    fmtDate(buf, sizeof(buf), T(S_DATE_SHORT), h.tm);
    text(buf, cx, 124, 2, kWhite, kBg, MC_DATUM);
    strftime(zone, sizeof(zone), "%Z", &h.tm);
    if (h.alarm[0]) snprintf(al, sizeof(al), T(S_ALARM_AT_FMT), h.alarm);
    snprintf(buf, sizeof(buf), al[0] ? "%s    %s" : "%s", zone, al);
    text(buf, cx, 142, 2, kDim, kBg, MC_DATUM);
  }
  g->drawFastHLine(10, 156, w - 20, kFaint);

  // sync: badge, then accuracy (large) or the wait text, then the second line
  drawBadge(cx - badgeWidth(h.badge) / 2, 166, h);
  if (h.accuracy) {
    text(h.line1, cx, 205, 4, kWhite, kBg, MC_DATUM);
  } else text(h.line1, cx, 205, 2, kWhite, kBg, MC_DATUM);
  text(h.line2, cx, 226, 2, kDim, kBg, MC_DATUM);

  // the lower part: the panel that the knob selects
  drawPanel(h, false);
}

// ---------------- home panels ----------------
// The lower part of the home screen shows one panel. A turn of the knob selects the next panel.
// Each panel has text and one graphic. The panels other than Signal need the time: without it they
// show only their graphic frame.
enum HomePanel { HP_SIGNAL, HP_SUN, HP_MOON, HP_CAL, HP_STAR, HP_COUNT };
int homePanel = HP_SIGNAL;
bool panelSaved = true;     // false: the selection changed and is not in NVS yet
uint32_t panelChangedMs = 0;

// Selects the next or the previous panel. The selection goes to NVS 30 s after the last turn:
// a flash write stops the interrupts for a moment, thus the UI does not write at each turn.
void turnPanel(int turn) {
  homePanel = ((homePanel + turn) % HP_COUNT + HP_COUNT) % HP_COUNT;
  panelSaved = false;
  panelChangedMs = millis();
}

// Writes the panel selection when the knob has been still for 30 s.
void savePanelLater() {
  if (!panelSaved && millis() - panelChangedMs > 30000) {
    panelSaved = true;
    prefs::putInt("panel", homePanel);
  }
}

// The small dots that show which panel is visible. `vertical`: a column at x, else a row centred at x.
void panelDots(int x, int y, bool vertical) {
  for (int i = 0; i < HP_COUNT; i++) {
    int px = vertical ? x : x + (i - HP_COUNT / 2) * 8, py = vertical ? y + i * 10 : y;
    if (i == homePanel) g->fillCircle(px, py, 2, kAmber);
    else g->fillCircle(px, py, 1, kFaint);
  }
}

// ---- formats ----
// A time span as "7 h 56 min", "56 min" or "40 s". The units come from the age strings.
void fmtSpan(char *buf, size_t n, int64_t s) {
  if (s < 0) s = 0;
  if (s < 60) { snprintf(buf, n, T(S_AGE_S_FMT), (unsigned long)s); return; }
  char m[24];
  snprintf(m, sizeof(m), T(S_AGE_MIN_FMT), (unsigned long)(s / 60 % 60));
  if (s < 3600) { snprintf(buf, n, "%s", m); return; }
  char h[24];
  snprintf(h, sizeof(h), T(S_AGE_H_FMT), (unsigned long)(s / 3600));
  snprintf(buf, n, "%s %s", h, m);
}

// A change as "+1 min 12 s" or "-40 s".
void fmtDelta(char *buf, size_t n, int64_t s) {
  char a[24] = "", b[24];
  int64_t v = s < 0 ? -s : s;
  if (v >= 60) snprintf(a, sizeof(a), T(S_AGE_MIN_FMT), (unsigned long)(v / 60));
  snprintf(b, sizeof(b), T(S_AGE_S_FMT), (unsigned long)(v % 60));
  if (a[0]) snprintf(buf, n, "%c%s %s", s < 0 ? '-' : '+', a, b);
  else snprintf(buf, n, "%c%s", s < 0 ? '-' : '+', b);
}

// The local clock time of a UTC second, as "07:32".
void fmtClock(char *buf, size_t n, double utc) {
  time_t t = (time_t)utc;
  struct tm tm;
  localtime_r(&t, &tm);
  snprintf(buf, n, "%02d:%02d", tm.tm_hour, tm.tm_min);
}

// The local date of a UTC second, as "12 Dec" in the order of the language, and the time
// ("12 Dec 03:44") if `withTime` is true.
void fmtDayTime(char *buf, size_t n, double utc, bool withTime) {
  time_t t = (time_t)utc;
  struct tm tm;
  localtime_r(&t, &tm);
  char d[32];
  fmtDate(d, sizeof(d), T(S_DATE_DM), tm);
  if (withTime) snprintf(buf, n, "%s %02d:%02d", d, tm.tm_hour, tm.tm_min);
  else snprintf(buf, n, "%s", d);
}

// An angle in degrees as hours, minutes and seconds: 15 degrees = 1 hour.
void fmtHms(char *buf, size_t n, double deg) {
  long s = (long)(astro::norm360(deg) / 15.0 * 3600.0) % 86400;
  snprintf(buf, n, "%02ld:%02ld:%02ld", s / 3600, s / 60 % 60, s % 60);
}

// ---- data for the panels ----
// The values that change only once a day are kept here. The UI calculates them again when the
// local day, the locator or the time zone changes. The search for the rise and set times takes
// some tens of milliseconds, too long to do for each second.
struct AstroDay {
  int64_t dayStart = -1;    // UTC second of the local midnight
  int64_t dayLen = 86400;   // seconds to the next local midnight (23 h or 25 h on a DST day)
  double lat = 0, lon = 0;
  astro::RiseSet sunYest, sun, sunTom, moon; // yesterday, today, tomorrow; the moon today
  int8_t alt[60] = {};      // the sun altitude at the middle of each 24 minutes of the day
  int8_t altMax = 0;
  double nextFull = 0, nextNew = 0;
} ad;

// The local midnight before `utc`, as a UTC second.
int64_t localMidnight(int64_t utc) {
  time_t t = (time_t)utc;
  struct tm tm;
  localtime_r(&t, &tm);
  tm.tm_hour = tm.tm_min = tm.tm_sec = 0;
  tm.tm_isdst = -1; // let mktime find the offset of midnight
  return (int64_t)mktime(&tm);
}

// Makes the values in `ad` valid for the UTC second `utc`.
void astroUpdate(int64_t utc) {
  double lat, lon;
  eczas::position(lat, lon);
  int64_t day = localMidnight(utc);
  bool newDay = day != ad.dayStart || lat != ad.lat || lon != ad.lon;
  if (newDay) {
    ad.dayStart = day;
    ad.dayLen = localMidnight(day + 30 * 3600) - day;
    ad.lat = lat;
    ad.lon = lon;
    int64_t yest = localMidnight(day - 3600), tom = day + ad.dayLen;
    ad.sunYest = astro::riseSet(false, (double)yest, (double)day, lat, lon);
    ad.sun = astro::riseSet(false, (double)day, (double)tom, lat, lon);
    ad.sunTom = astro::riseSet(false, (double)tom, (double)localMidnight(tom + 30 * 3600), lat, lon);
    ad.moon = astro::riseSet(true, (double)day, (double)tom, lat, lon);
    ad.altMax = 0;
    for (int i = 0; i < 60; i++) {
      double tt = day + (i + 0.5) * ad.dayLen / 60.0;
      double a = astro::altitude(astro::sun(tt), tt, lat, lon);
      ad.alt[i] = (int8_t)lround(a);
      if (ad.alt[i] > ad.altMax) ad.altMax = ad.alt[i];
    }
  }
  if (newDay || utc >= ad.nextFull || utc >= ad.nextNew) {
    ad.nextFull = astro::nextPhase((double)utc, 180.0);
    ad.nextNew = astro::nextPhase((double)utc, 0.0);
  }
}

// Day length in seconds from one rise and set. The sun that does not set gives 24 h.
int64_t dayLength(const astro::RiseSet &r) {
  if (r.alwaysUp) return 86400;
  if (r.rise && r.set && r.set > r.rise) return (int64_t)(r.set - r.rise);
  return 0;
}

// ---- graphics ----
// The sun altitude over the local day: one bar for each 24 minutes (60 bars) or 48 minutes (30 bars).
// Bars above the horizon line are the day, scaled to the highest altitude of the day. Bars below it are
// the night, deeper when the sun is lower (18 degrees fills them). The bar of the current time is bright.
void drawSunPath(int x, int yHorizon, int nBins, int up, int down, int64_t utc) {
  int cur = (int)((utc - ad.dayStart) * nBins / ad.dayLen);
  int scale = ad.altMax > 10 ? ad.altMax : 10;
  for (int i = 0; i < nBins; i++) {
    int k = nBins == 60 ? i : i * 2;
    int a = nBins == 60 ? ad.alt[k] : (ad.alt[k] + ad.alt[k + 1]) / 2;
    int bx = x + i * 5;
    if (a > 0) {
      int bh = a * up / scale;
      if (bh < 1) bh = 1;
      g->fillRect(bx, yHorizon - bh, 4, bh, i == cur ? kWhite : kAmber);
    } else {
      int bh = (-a > 18 ? 18 : -a) * down / 18;
      if (bh < 1) bh = 1;
      g->fillRect(bx, yHorizon + 1, 4, bh, i == cur ? kWhite : kFaint);
    }
  }
  g->drawFastHLine(x, yHorizon, nBins * 5 - 1, kDim);
}

// The moon disc with the lit part, as an observer in the northern hemisphere sees it
// (mirrored in the southern hemisphere). Each row of the disc has a dark part and a lit part;
// the edge between them (the terminator) is at w * cos(elongation).
void drawMoonDisc(int cx, int cy, int r, double elong, bool south) {
  double c = cos(elong * astro::kRad);
  bool waxing = elong < 180.0;
  for (int dy = -r; dy <= r; dy++) {
    int w = (int)lround(sqrt((double)(r * r - dy * dy)));
    if (!w) continue;
    g->drawFastHLine(cx - w, cy + dy, 2 * w + 1, kFaint);
    // the lit part, from a to b, for a waxing moon on the right side
    int a, b;
    if (waxing) { a = (int)lround(w * c); b = w; }
    else { a = -w; b = (int)lround(-w * c); }
    if (south) { int t = -a; a = -b; b = t; }
    if (b > a) g->drawFastHLine(cx + a, cy + dy, b - a + 1, kWhite);
  }
}

// The cycle of the moon from one new moon to the next, as a line with a mark at each main phase.
// The full moon mark is longer. The dot is the moon now.
void drawLunation(int x, int y, int w, double elong) {
  g->drawFastHLine(x, y, w, kFaint);
  for (int i = 0; i <= 4; i++) {
    int tx = x + i * (w - 1) / 4, th = i == 2 ? 4 : 2;
    g->fillRect(tx, y - th, 1, 2 * th + 1, kDim);
  }
  g->fillCircle(x + (int)(elong / 360.0 * (w - 1)), y, 3, kAmber);
}

// The year as 12 boxes, one for each month, with a width for its number of days.
// Past months are dim, the current month fills up to today, future months are faint.
void drawYear(int x, int y, int w, int h, const struct tm &tm) {
  static const int kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  int year = tm.tm_year + 1900, diy = astro::daysInYear(year), start = 0;
  for (int m = 0; m < 12; m++) {
    int len = kDays[m] + (m == 1 && astro::leapYear(year));
    int x0 = x + start * w / diy, x1 = x + (start + len) * w / diy - 2; // 2 px gap between months
    if (m < tm.tm_mon) g->fillRect(x0, y, x1 - x0, h, kAmberDim);
    else if (m > tm.tm_mon) g->fillRect(x0, y, x1 - x0, h, kFaint);
    else {
      int done = (x1 - x0) * tm.tm_mday / len;
      g->fillRect(x0, y, x1 - x0, h, kFaint);
      g->fillRect(x0, y, done, h, kAmber);
    }
    start += len;
  }
}

// A 24-hour dial for the local sidereal time: 0 h at the top, the hand turns clockwise.
// The marks are at 0, 6, 12 and 18 h.
void drawStarDial(int cx, int cy, int r, double lstDeg) {
  g->drawCircle(cx, cy, r, kDim);
  for (int i = 0; i < 4; i++) {
    double a = i * M_PI / 2;
    g->fillCircle(cx + (int)lround(sin(a) * (r - 3)), cy - (int)lround(cos(a) * (r - 3)), 1, kDim);
  }
  double a = lstDeg * astro::kRad;
  for (int k = 0; k <= r - 5; k++) g->drawPixel(cx + (int)lround(sin(a) * k), cy - (int)lround(cos(a) * k), kAmber);
  g->fillCircle(cx + (int)lround(sin(a) * (r - 5)), cy - (int)lround(cos(a) * (r - 5)), 2, kAmber);
  g->fillCircle(cx, cy, 1, kWhite);
}

// ---- the panels ----
// The text of the sun panel. `left`: the time to sunset, or to sunrise.
struct SunText { char rise[32], set[32], len[48], change[48], left[64]; };

void sunText(SunText &s, int64_t utc) {
  char a[24];
  if (ad.sun.rise) { fmtClock(a, sizeof(a), ad.sun.rise); snprintf(s.rise, sizeof(s.rise), T(S_RISE_FMT), a); }
  else snprintf(s.rise, sizeof(s.rise), T(S_RISE_FMT), "--:--");
  if (ad.sun.set) { fmtClock(a, sizeof(a), ad.sun.set); snprintf(s.set, sizeof(s.set), T(S_SET_FMT), a); }
  else snprintf(s.set, sizeof(s.set), T(S_SET_FMT), "--:--");
  int64_t len = dayLength(ad.sun), lenY = dayLength(ad.sunYest);
  char b[64]; // fmtSpan, fmtDelta: a sign, two parts of up to 23 characters and a space
  fmtSpan(b, sizeof(b), len);
  snprintf(s.len, sizeof(s.len), T(S_SUN_DAY_FMT), b);
  fmtDelta(b, sizeof(b), len - lenY);
  snprintf(s.change, sizeof(s.change), T(S_SUN_CHANGE_FMT), b);
  // the time left: to the sunset in the day, else to the next sunrise
  if (ad.sun.alwaysUp) snprintf(s.left, sizeof(s.left), "%s", T(S_SUN_UP_ALL));
  else if (ad.sun.alwaysDown && !ad.sunTom.rise) snprintf(s.left, sizeof(s.left), "%s", T(S_SUN_DOWN_ALL));
  else if (ad.sun.rise && utc < ad.sun.rise) { fmtSpan(b, sizeof(b), (int64_t)ad.sun.rise - utc); snprintf(s.left, sizeof(s.left), T(S_SUN_UNTIL_FMT), b); }
  else if (ad.sun.set && utc < ad.sun.set) { fmtSpan(b, sizeof(b), (int64_t)ad.sun.set - utc); snprintf(s.left, sizeof(s.left), T(S_SUN_LEFT_FMT), b); }
  else if (ad.sunTom.rise) { fmtSpan(b, sizeof(b), (int64_t)ad.sunTom.rise - utc); snprintf(s.left, sizeof(s.left), T(S_SUN_UNTIL_FMT), b); }
  else snprintf(s.left, sizeof(s.left), "%s", T(S_SUN_DOWN_ALL));
}

// The text of the moon panel.
struct MoonText {
  char phase[48], lit[16], age[32], rise[32], set[32], dist[24];
  char full[48], next[48];        // next full moon and next new moon, with date and time
  char fullDay[48], nextDay[48];  // the same with the date only, for a narrow space
  double elong;
};

void moonText(MoonText &m, int64_t utc) {
  m.elong = astro::elongation((double)utc);
  snprintf(m.phase, sizeof(m.phase), "%s", T(S_MOON_0 + astro::phaseIndex(m.elong)));
  snprintf(m.lit, sizeof(m.lit), "%d %%", (int)lround(astro::illumination(m.elong) * 100));
  char a[24];
  fmtDec(a, sizeof(a), astro::ageDays(m.elong), 1);
  snprintf(m.age, sizeof(m.age), T(S_MOON_AGE_FMT), a);
  if (ad.moon.rise) fmtClock(a, sizeof(a), ad.moon.rise); else strcpy(a, "--:--");
  snprintf(m.rise, sizeof(m.rise), T(S_RISE_FMT), a);
  if (ad.moon.set) fmtClock(a, sizeof(a), ad.moon.set); else strcpy(a, "--:--");
  snprintf(m.set, sizeof(m.set), T(S_SET_FMT), a);
  char d[40];
  fmtDayTime(d, sizeof(d), ad.nextFull, true);
  snprintf(m.full, sizeof(m.full), T(S_MOON_FULL_FMT), d);
  fmtDayTime(d, sizeof(d), ad.nextFull, false);
  snprintf(m.fullDay, sizeof(m.fullDay), T(S_MOON_FULL_FMT), d);
  fmtDayTime(d, sizeof(d), ad.nextNew, true);
  snprintf(m.next, sizeof(m.next), T(S_MOON_NEW_FMT), d);
  fmtDayTime(d, sizeof(d), ad.nextNew, false);
  snprintf(m.nextDay, sizeof(m.nextDay), T(S_MOON_NEW_FMT), d);
  snprintf(m.dist, sizeof(m.dist), T(S_DIST_KM_FMT), astro::moon((double)utc).distKm);
}

// The text of the calendar panel.
struct CalText { char day[48], week[32], left[48], quarter[32], year[48]; };

void calText(CalText &c, const struct tm &tm) {
  int year = tm.tm_year + 1900, diy = astro::daysInYear(year);
  snprintf(c.day, sizeof(c.day), T(S_CAL_DAY_FMT), tm.tm_yday + 1, diy);
  snprintf(c.week, sizeof(c.week), T(S_CAL_WEEK_FMT), astro::isoWeek(year, tm.tm_yday, tm.tm_wday));
  char a[24];
  snprintf(a, sizeof(a), T(S_AGE_D_FMT), (unsigned long)(diy - tm.tm_yday - 1));
  snprintf(c.left, sizeof(c.left), T(S_CAL_LEFT_FMT), a);
  snprintf(c.quarter, sizeof(c.quarter), T(S_CAL_QUARTER_FMT), tm.tm_mon / 3 + 1);
  double done = (tm.tm_yday * 86400.0 + tm.tm_hour * 3600 + tm.tm_min * 60 + tm.tm_sec) / (diy * 86400.0);
  fmtDec(a, sizeof(a), floor(done * 1000) / 10, 1); // round down: 100 % only when the year is over
  strcat(a, " %");
  snprintf(c.year, sizeof(c.year), T(S_CAL_YEAR_FMT), a);
}

// The text of the sidereal time panel.
struct StarText { char lst[16], gmst[16], pos[48], jd[32]; double lstDeg; };

void starText(StarText &s, double utc) {
  s.lstDeg = astro::lst(utc, ad.lon);
  fmtHms(s.lst, sizeof(s.lst), s.lstDeg);
  fmtHms(s.gmst, sizeof(s.gmst), astro::gmst(utc));
  char la[16], lo[16], j[24];
  fmtDec(la, sizeof(la), fabs(ad.lat), 2);
  fmtDec(lo, sizeof(lo), fabs(ad.lon), 2);
  snprintf(s.pos, sizeof(s.pos), "%s\xC2\xB0 %c   %s\xC2\xB0 %c", la, ad.lat < 0 ? 'S' : 'N', lo, ad.lon < 0 ? 'W' : 'E');
  fmtDec(j, sizeof(j), astro::julian(utc), 4);
  snprintf(s.jd, sizeof(s.jd), "JD %s", j);
}

// The signal panel: the quality, the distance to the transmitter and the reception history.
void signalPanel(const HomeState &h, bool land) {
  char buf[64];
  if (land) {
    drawQuality(10, 112, h.quality);
    if (h.quality == 0) snprintf(buf, sizeof(buf), "%s", T(S_Q_0)); // "no signal" shows with no prefix
    else snprintf(buf, sizeof(buf), T(S_SIGNAL_FMT), T(S_Q_0 + h.quality));
    text(buf, 46, 114, 2, h.quality >= 2 ? kWhite : kDim);
    snprintf(buf, sizeof(buf), T(S_TX_KM_FMT), eczas::distanceKm());
    text(buf, kW - 10, 114, 2, kDim, kBg, TR_DATUM);
    // reception history: 60 bars = 30 minutes
    drawHistory(10, 136, 60, 20);
    text(T(S_AGO_30), 10, 161, 1, kFaint);
    text(T(S_FRAMES_RX), kW / 2, 161, 1, kFaint, kBg, TC_DATUM);
    text(T(S_NOW), kW - 11, 161, 1, kFaint, kBg, TR_DATUM);
    return;
  }
  const int w = kH, cx = kH / 2;
  snprintf(buf, sizeof(buf), "%s", T(S_Q_0 + h.quality));
  int tw = textW(buf, 2);
  int x = cx - (34 + tw) / 2;
  drawQuality(x, 242, h.quality);
  text(buf, x + 34, 244, 2, h.quality >= 2 ? kWhite : kDim);
  snprintf(buf, sizeof(buf), T(S_KM_FROM_TX_FMT), eczas::distanceKm());
  text(buf, cx, 268, 2, kDim, kBg, MC_DATUM);
  // reception history: 30 bars = 15 minutes
  drawHistory(10, 284, 30, 20);
  text(T(S_AGO_15), 10, 309, 1, kFaint);
  text(T(S_NOW), w - 11, 309, 1, kFaint, kBg, TR_DATUM);
}

// Draws the selected panel in the lower part of the home screen, and the panel dots.
// Landscape: the area is y 106..170, the dots are a column at the right edge.
// Portrait: the area is y 236..320, the dots are a column at the right edge.
void drawPanel(const HomeState &h, bool land) {
  const int w = land ? kW : kH, cx = w / 2;
  panelDots(w - 4, land ? 114 : 246, true);
  if (homePanel == HP_SIGNAL || !h.haveTime) { signalPanel(h, land); return; }
  int64_t us = utcNowUs();
  int64_t utc = us / 1000000LL;
  astroUpdate(utc);

  if (homePanel == HP_SUN) {
    SunText s;
    sunText(s, utc);
    if (land) {
      text(s.rise, 10, 112, 2, kWhite);
      text(s.set, w - 12, 112, 2, kWhite, kBg, TR_DATUM);
      drawSunPath(10, 141, 60, 12, 6, utc);
      text(s.len, 10, 150, 1, kDim);
      text(s.change, w - 12, 150, 1, kDim, kBg, TR_DATUM);
      text(s.left, cx, 161, 1, kAmber, kBg, TC_DATUM);
    } else {
      text(s.rise, cx, 246, 2, kWhite, kBg, MC_DATUM);
      text(s.set, cx, 264, 2, kWhite, kBg, MC_DATUM);
      drawSunPath(10, 287, 30, 10, 5, utc);
      text(s.len, cx, 300, 1, kDim, kBg, MC_DATUM);
      text(s.left, cx, 312, 1, kAmber, kBg, MC_DATUM);
    }
  } else if (homePanel == HP_MOON) {
    MoonText m;
    moonText(m, utc);
    bool south = ad.lat < 0;
    if (land) {
      drawMoonDisc(32, 134, 20, m.elong, south);
      text(m.dist, 32, 161, 1, kDim, kBg, TC_DATUM);
      text(m.phase, 66, 112, 2, kWhite);
      text(m.lit, w - 12, 112, 2, kWhite, kBg, TR_DATUM);
      char rs[80];
      snprintf(rs, sizeof(rs), "%s   %s", m.rise, m.set);
      text(rs, 66, 133, 1, kDim);
      text(m.age, w - 12, 133, 1, kDim, kBg, TR_DATUM);
      drawLunation(66, 151, w - 12 - 66, m.elong);
      // full moon on the left, new moon on the right; without the times if the two do not fit
      bool wide = textW(m.full, 1) + textW(m.next, 1) + 12 <= w - 12 - 66;
      text(wide ? m.full : m.fullDay, 66, 161, 1, kAmber);
      text(wide ? m.next : m.nextDay, w - 12, 161, 1, kDim, kBg, TR_DATUM);
    } else {
      text(m.phase, cx, 244, 2, kWhite, kBg, MC_DATUM);
      drawMoonDisc(24, 270, 14, m.elong, south);
      char la[sizeof(m.lit) + 3 + sizeof(m.age)];
      snprintf(la, sizeof(la), "%s   %s", m.lit, m.age);
      text(la, 46, 254, 1, kWhite);
      text(m.rise, 46, 265, 1, kDim);
      text(m.set, 46, 276, 1, kDim);
      drawLunation(10, 292, w - 26, m.elong);
      text(m.full, cx, 302, 1, kAmber, kBg, MC_DATUM);
      text(m.next, cx, 313, 1, kDim, kBg, MC_DATUM);
    }
  } else if (homePanel == HP_CAL) {
    CalText c;
    calText(c, h.tm);
    if (land) {
      text(c.day, 10, 112, 2, kWhite);
      text(c.week, w - 12, 112, 2, kWhite, kBg, TR_DATUM);
      text(c.left, 10, 131, 2, kDim);
      text(c.quarter, w - 12, 131, 2, kDim, kBg, TR_DATUM);
      drawYear(10, 150, w - 22, 7, h.tm);
      text(c.year, cx, 161, 1, kAmber, kBg, TC_DATUM);
    } else {
      text(c.day, cx, 246, 2, kWhite, kBg, MC_DATUM);
      char wq[sizeof(c.week) + 3 + sizeof(c.quarter)];
      snprintf(wq, sizeof(wq), "%s   %s", c.week, c.quarter);
      text(wq, cx, 264, 2, kWhite, kBg, MC_DATUM);
      text(c.left, cx, 281, 1, kDim, kBg, MC_DATUM);
      drawYear(10, 291, w - 26, 7, h.tm);
      text(c.year, cx, 310, 1, kAmber, kBg, MC_DATUM);
    }
  } else {
    StarText s;
    starText(s, us / 1e6);
    if (land) {
      drawStarDial(32, 134, 20, s.lstDeg);
      text(T(S_STAR_LST), 66, 112, 1, kDim); // below the sync badge (y 90..108), with a 3 px gap
      text(s.lst, 66, 124, 4, kAmber);
      text(T(S_STAR_GMST), w - 12, 112, 1, kDim, kBg, TR_DATUM);
      text(s.gmst, w - 12, 124, 4, kWhite, kBg, TR_DATUM);
      text(s.pos, 66, 150, 1, kDim);
      text(eczas::locator(), w - 12, 150, 1, kDim, kBg, TR_DATUM);
      text(s.jd, 66, 161, 1, kDim);
    } else {
      text(T(S_STAR_LST), cx, 242, 1, kDim, kBg, MC_DATUM);
      text(s.lst, cx, 260, 4, kAmber, kBg, MC_DATUM);
      drawStarDial(26, 296, 18, s.lstDeg);
      char gm[40];
      snprintf(gm, sizeof(gm), "GMST %s", s.gmst);
      text(gm, 52, 280, 1, kWhite);
      text(s.pos, 52, 292, 1, kDim);
      text(s.jd, 52, 304, 1, kDim);
    }
  }
}

// Selects the layout from the shape of the draw target.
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

// The display obeys the rotation setting on the home screen. All other pages are landscape:
// a portrait clock turns to the nearer landscape for its menus.
uint8_t curTftRot = 255; // 255 = not set

void orient(bool home) {
  uint8_t r = (uint8_t)((3 + rotation) & 3); // TFT_eSPI rotation; 3 = the default landscape
  if (!home && (r == 0 || r == 2)) r = r == 0 ? 3 : 1;
  if (r == curTftRot) return;
  // new rotation: clear the display and make the sprite again (PSRAM: the external RAM)
  curTftRot = r;
  bool landscape = r & 1;
  tft.setRotation(r);
  tft.fillScreen(kBg);
  if (g == &spr) {
    spr.deleteSprite();
    g = &tft;
  }
  if (spr.createSprite(landscape ? kW : kH, landscape ? kH : kW)) g = &spr; // 108 KB, goes into PSRAM
}

// ---------------- dispatch ----------------
// Draws the active page and sends the frame to the display.
void draw() {
  orient(page() == P_HOME);
  switch (page()) {
    case P_HOME: drawHome(); break;
    case P_MENU: drawList(T(S_SETTINGS), "eczas-mini " ECZAS_VERSION, M_COUNT, menuRow, menuLs); break;
    case P_CONN: buildConnRows(); drawList(T(S_M_CONN), nullptr, connRowCount, connRow, connLs); break;
    case P_V4: buildV4Rows(); drawList("IPv4", nullptr, v4RowCount, v4Row, v4Ls); break;
    case P_V6: drawList("IPv6", nullptr, v6RowCount(), v6Row, v6Ls); break;
    case P_NTP: drawList("NTP", nullptr, N_COUNT, ntpRow, ntpLs); break;
    case P_CLOCKS: drawList(T(S_BT_LAST), clockCount ? nullptr : T(S_BT_NONE), clockCount, clocksRow, clocksLs); break;
    case P_SCREEN: drawList(T(S_M_BL), nullptr, SC_COUNT, screenRow, screenLs); break;
    case P_CHOICE: drawList(ch.title, nullptr, ch.n, choiceRow, ch.ls); break;
    case P_IP6: drawIp6(); break;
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

// Sends the knob input to the active page. On the home screen a press opens the menu.
void input(const In &in) {
  switch (page()) {
    case P_HOME:
      if (in.click) { menuLs = ListState(); menuLs.sel = 1; push(P_MENU); }
      else if (in.turn) { turnPanel(in.turn); dirty = true; }
      break;
    case P_MENU: inputMenu(in); break;
    case P_CONN: inputConn(in); break;
    case P_V4: inputV4(in); break;
    case P_V6: inputV6(in); break;
    case P_NTP: inputNtp(in); break;
    case P_CLOCKS: inputClocks(in); break;
    case P_SCREEN: inputScreen(in); break;
    case P_CHOICE: inputChoice(in); break;
    case P_IP6: inputIp6(in); break;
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

// The interval for a redraw with no input, in ms (0 = never). Only pages with values that
// change by themselves have one: 1 s, or 400 ms for a slider with a live text line. The home
// screen with a set clock is not here: tick() redraws it exactly on the second.
uint32_t refreshMs() {
  switch (page()) {
    case P_HOME: return discipline::state() == discipline::State::Locked ? 0 : 1000;
    case P_MENU: case P_CONN: case P_V6: case P_INFO: return 1000;
    case P_SLIDER: return sl.extra ? 400 : 0;
    default: return 0;
  }
}

uint32_t lastDrawMs = 0;

#ifdef ECZAS_DEBUG
// Sends the frame buffer to the host: the line "#SHOT w h", then the rows as RGB565 big-endian
// pixels. Without the sprite it sends "#SHOT 0 0".
void sendScreenshot() {
  if (g != &spr) { Serial.print("\n#SHOT 0 0\n"); return; }
  const int w = spr.width(), h = spr.height();
  // Start 60 to 200 ms after the second. The NMEA sentences go out on the second and
  // must not land in the middle of the picture.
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
    // write() sends less when the USB buffer is full: try again, for at most 500 ms for each row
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

// Call this one time at start. It sets up the knob pins, loads the settings from NVS and
// starts the display.
void begin() {
  // knob pins with pull-ups; decode on each edge of A and B
  pinMode(PIN_ENC_A, INPUT_PULLUP);
  pinMode(PIN_ENC_B, INPUT_PULLUP);
  pinMode(PIN_ENC_BTN, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(PIN_ENC_A), encIsr, CHANGE);
  attachInterrupt(digitalPinToInterrupt(PIN_ENC_B), encIsr, CHANGE);

  // load the settings; limit each value to its legal range
  Preferences p;
  if (prefs::open(p)) {
    int bl = p.getInt("bl", 200);
    backlight = (uint8_t)(bl < 10 ? 10 : bl > 255 ? 255 : bl);
    int sl = p.getInt("sleep", 0);
    sleepS = (uint16_t)(sl < 0 ? 0 : sl > 600 ? 600 : sl);
    int v = p.getInt("adcvol", ECZAS_VOLUME);
    if (v >= 30 && v <= 63) radio::setVolume((uint8_t)v);
    zoneIdx = p.getInt("zone", 0);
    if (zoneIdx < 0 || zoneIdx >= kZoneCount) zoneIdx = 0;
    rotation = (uint8_t)(p.getInt("rot", 0) & 3);
    homePanel = p.getInt("panel", HP_SIGNAL);
    if (homePanel < 0 || homePanel >= HP_COUNT) homePanel = HP_SIGNAL;
    setLanguage(p.getInt("lang", 0));
    themeIdx = p.getInt("theme", 0);
    p.end();
  }
  applyTheme(themeIdx);
  applyZone();
  alarmclock::begin();

  // display, sprite and backlight (PWM: 5 kHz, 8 bits)
  tft.begin();
  spr.setColorDepth(16);
  orient(false); // landscape 320x170
  ledcAttach(PIN_LCD_BL, 5000, 8);
  ledcWrite(PIN_LCD_BL, backlight);

  // Knob held for 2 s at power-on: go to the USB bootloader (recovery). A shorter hold starts normally.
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

// Call this from loop(). It reads the knob, runs the alarms and redraws the page when necessary.
void tick() {
  wifimgr::tick();
  In in = pollInput();
  uint32_t now = millis();

  // Screen sleep: the knob or an alarm wakes the screen. The input that wakes it has no other effect.
  bool acted = in.turn || in.click || in.hold;
  if (acted) lastInputMs = now;
  if (screenOff && (acted || alarmclock::ringing())) {
    setScreenOff(false);
    in = In();
    dirty = true;
  } else if (!screenOff && sleepS && !alarmclock::ringing() && now - lastInputMs >= sleepS * 1000UL) setScreenOff(true);

  // The alarms use the local time. While an alarm rings it owns the screen and the knob:
  // a press or a hold stops it.
  struct tm ltm;
  bool haveTime = localNow(ltm);
  alarmclock::tick(haveTime ? &ltm : nullptr);
  if (alarmclock::ringing()) {
    if (in.click || in.hold) {
      alarmclock::stop();
      dirty = true;
      return;
    }
    if (in.turn && alarmclock::ringingIndex() < 0) { // during the sound test a turn sets the alarm volume
      int v = alarmclock::volume() + in.turn;
      const int lo = alarmclock::kVolumeMin, hi = alarmclock::kVolumeMax;
      alarmclock::setVolume((uint8_t)(v < lo ? lo : v > hi ? hi : v));
    }
    // draw the ringing screen each 100 ms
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
    dirty = true; // redraw the page below after the alarm stops
    return;
  }

  if (in.turn || in.click || in.hold) input(in);
  savePanelLater();

  if (screenOff) return; // no drawing while the screen is off; the wake-up redraws the page

  // home screen: the PPS lamp is on for 150 ms after each pulse
  if (page() == P_HOME) {
    serialout::Stats ss = serialout::stats();
    if (ss.pps != ppsSeen) { ppsSeen = ss.pps; ppsDotUntil = now + 150; ppsDotOn = true; dirty = true; }
    else if (ppsDotOn && (int32_t)(now - ppsDotUntil) >= 0) { ppsDotOn = false; dirty = true; }
    if (discipline::state() == discipline::State::Locked) { // redraw exactly on the second
      uint32_t sec = (uint32_t)(utcNowUs() / 1000000LL);
      if (sec != homeSecond) { homeSecond = sec; dirty = true; }
    }
  }
  // redraw after a change, or when the refresh interval is over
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

bool asleep() { return screenOff; }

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
// Test hooks for the host renderer (tools/uisim). They go to a page or a row directly, with no knob input.
int hostPage() { return page(); }
void hostHome() { depth = 0; dirty = true; }
void hostSelect(int row) {
  ListState *ls = nullptr;
  switch (page()) {
    case P_MENU: ls = &menuLs; break;
    case P_CONN: ls = &connLs; break;
    case P_V4: ls = &v4Ls; break;
    case P_V6: ls = &v6Ls; break;
    case P_NTP: ls = &ntpLs; break;
    case P_CLOCKS: ls = &clocksLs; break;
    case P_SCREEN: ls = &screenLs; break;
    case P_CHOICE: ls = &ch.ls; break;
    case P_IP6: v6e.key = row; break;
    case P_SCAN: ls = &scanLs; break;
    case P_ZONE: ls = &zoneLs; break;
    case P_LANG: ls = &langLs; break;
    case P_THEME: ls = &themeLs; applyTheme(row >= 1 ? row - 1 : themeSaved); break;
    case P_ALARMS: ls = &alarmsLs; break;
    case P_ALARM: ls = &alarmLs; break;
    case P_INFO: infoPage = row; break;
    case P_TEXT: tx.key = row < 0 ? (int)strlen(kKeyPages[tx.pg]) + kNSpecial + row : row; break; // -1 = OK, -2 = delete ...
    default: break;
  }
  if (ls) ls->sel = row;
  dirty = true;
}
// These return the list position of a row, or -1 when the page does not show it.
int hostConnRow(int c) {
  buildConnRows();
  for (int i = 0; i < connRowCount; i++) if (connRows[i] == c) return i + 1;
  return -1;
}
int hostV4Row(int r) {
  buildV4Rows();
  for (int i = 0; i < v4RowCount; i++) if (v4Rows[i] == r) return i + 1;
  return -1;
}
void hostSleep(int seconds) { sleepS = (uint16_t)seconds; }
#endif

} // namespace ui
