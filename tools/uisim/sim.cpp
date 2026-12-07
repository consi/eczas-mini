// UI simulator for the PC. It compiles src/Ui.cpp with mocks (fake parts) of the display library
// and of the other firmware modules. It opens each screen and writes one picture for each screen.
// It reports text that leaves the screen, overlaps other text or does not fit its button.
//
//   uisim <language index> <rotation 0..3> <output dir> [colour scheme index]
//
// Use tools/uitest.py (make uitest) to run it.
#include "Arduino.h"
#include "TFT_eSPI.h"
#include "Preferences.h"
#include "WiFi.h"
#include "esp_timer.h"

#include "../../src/Alarm.h"
#include "../../src/Battery.h"
#include "../../src/Ble.h"
#include "../../src/Conn.h"
#include "../../src/Ota.h"
#include "../../src/Restart.h"
#include "../../src/Capture.h"
#include "../../src/Discipline.h"
#include "../../src/Eczas.h"
#include "../../src/NtpServer.h"
#include "../../src/Radio.h"
#include "../../src/SerialOut.h"
#include "../../src/Strings.h"
#include "../../src/Ui.h"
#include "../../src/UiPages.h"
#include "../../src/WifiMgr.h"

#include <algorithm>
#include <string>
#include <vector>

// The digit fonts 6 and 7 of the display library, not changed.
#include <Fonts/Font64rle.c>
#include <Fonts/Font7srle.c>

// ---------------- scenario ----------------
// The state that the mocks report to the UI. main() changes it before each picture.
struct Scenario {
  discipline::State st = discipline::State::Searching;
  uint32_t frameAge = UINT32_MAX;
  int32_t est = -1; // estimated clock error in us, -1 = the clock is not Locked
  float coherence = 0.1f;
  int quality = 0;
  wifimgr::State wifi = wifimgr::State::Off;
  bool creds = false;
  int otaPw = 0;           // update password: 0 off, 1 typical, 2 longest
  bool dhcp = true;
  bool alarmOn = false;
  int ringing = 0; // 0 no, 1 alarm, 2 sound test
  uint32_t big = 0; // the mocks add this to each counter, to test long numbers
  int battery = 2;  // charge level 0..3, 4 = on USB power
  conn::Mode mode = conn::Mode::Wifi;
  bool v4 = true;
  int v6 = 0;       // 0 off, 1 automatic, 2 static
  bool v6global = true; // the network supplies a global address
  bool ntpAll = false;
  bool btSetter = true;
  ble::Phase btPhase = ble::Phase::Idle;
  int btFound = 8;  // clocks found in the last Bluetooth round, -1 = no round yet
  bool alarmSec = false; // the alarms have seconds
  int64_t shiftS = 0;    // added to the simulated clock, to show other times of the day or year
  double lat = 52.1458, lon = 18.2083; // the position for the home panels (JN99MT)
} sc;

// The simulated time in ms. It moves only when the simulator adds to it.
uint32_t g_ms = 100000;
uint32_t millis() { return g_ms; }
void delay(uint32_t ms) { g_ms += ms; }
int64_t esp_timer_get_time() { return (int64_t)g_ms * 1000; }
SerialMock Serial;
EspMock ESP;
WiFiMock WiFi;
std::map<std::string, int> g_prefs;

// The clock shows Wednesday 30 September 2026 21:58:47 UTC: long names and a two-digit day.
static const int64_t kUtc0 = 1790805527LL;

// Mocks of the firmware modules. Each function returns a fixed value or a value from sc.
namespace discipline {
State state() { return sc.st; }
int64_t offsetAtUs(uint64_t) { return (kUtc0 + sc.shiftS) * 1000000LL - 100000000LL; }
double ppm() { return -30.61; }
uint32_t lastFrameAgeS() { return sc.frameAge; }
int32_t estErrorUs() { return sc.est; }
Stats stats() { return Stats{sc.big / 1000, -387}; }
}
namespace eczas {
int32_t calUs() { return 9097; }
void setCalUs(int32_t) {}
static char loc[7] = "JN99MT";
bool setLocator(const char *l) { snprintf(loc, sizeof(loc), "%s", l); return true; }
const char *locator() { return loc; }
void position(double &lat, double &lon) { lat = sc.lat; lon = sc.lon; }
int32_t propUs() { return 1203; }
float distanceKm() { return 1361; }
float locatorDistanceKm(const char *) { return 1361; }
Stats stats() {
  Stats s = {};
  s.framesOk = 21 + sc.big; s.framesAided = 2 + sc.big; s.framesBad = 4 + sc.big; s.framesOther = 86 + sc.big;
  s.lastPeak = 29; s.lastMatch = 0.9f; s.marginDb = 6; s.toneHz = 995.81f; s.snrDb = -12;
  s.coherence = sc.coherence; s.retunes = 1 + sc.big; s.signalAgeS = sc.coherence > 0.5f ? 5 : UINT32_MAX; s.lastRsCorr = 2;
  s.tz1 = 1;
  return s;
}
int quality() { return sc.quality; }
void history(uint8_t good[kHistoryBins], uint8_t bad[kHistoryBins]) {
  for (int i = 0; i < kHistoryBins; i++) { good[i] = sc.quality >= 2 ? (uint8_t)((i * 7) % 5) : 0; bad[i] = (i % 9) == 3; }
}
}
namespace battery {
float volts() { return sc.battery > 3 ? 4.65f : 3.6f + 0.1f * sc.battery; }
int level() { return sc.battery > 3 ? 3 : sc.battery; }
bool external() { return sc.battery > 3; }
}
namespace capture { Stats stats() { Stats s = {}; s.badReads = 123 + sc.big; s.rawMin = 2574; s.rawMax = 3199; return s; } }
namespace radio {
void setVolume(uint8_t) {}
uint8_t volume() { return 63; }
uint16_t patchId() { return 0x9D29; }
uint8_t i2cAddress() { return 0x63; }
}
namespace serialout { Stats stats() { Stats s = {}; s.pps = 230 + sc.big; s.lastEdgeErrUs = 1; return s; } }
namespace ntpserver {
Stats stats() { return Stats{12 + sc.big, 12 + sc.big, 3 + sc.big}; }
Config config() { return Config{true, sc.ntpAll, sc.ntpAll, 64}; }
void setConfig(const Config &) {}
}
namespace conn {
Mode mode() { return sc.mode; }
void setMode(Mode m) { sc.mode = m; }
}
namespace ble {
Config config() { return Config{true, sc.btSetter, 1440}; }
void setConfig(const Config &) {}
void setNow() {}
Status status() {
  Status s = {};
  s.phase = sc.btPhase; s.clients = 3;
  s.found = (uint8_t)(sc.btFound < 0 ? 0 : sc.btFound); s.set = (uint8_t)(sc.btFound < 0 ? 0 : sc.btFound - 1);
  s.roundAgeS = sc.btFound < 0 ? UINT32_MAX : 12 * 60;
  return s;
}
int devices(Device out[kMaxDevices]) {
  const char *names[] = {"InfiniTime", "LYWSD02 living room", "f4:12:fa:5b:9c:d8", "Pinecil-Clock-Kitchen-01"};
  int n = sc.btFound < 0 ? 0 : sc.btFound;
  for (int i = 0; i < n; i++) { snprintf(out[i].name, sizeof(out[i].name), "%s", names[i % 4]); out[i].ok = i != 2; }
  return n;
}
}
namespace restart { void now() {} }
namespace ota {
// The longest password: 32 characters.
const char *password() { return sc.otaPw == 0 ? "" : sc.otaPw == 1 ? "Kx7pQm2vRt9a" : "WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW"; }
bool setPassword(const char *) { return true; }
bool enabled() { return sc.otaPw != 0; }
void suggest(char *out, size_t n) { snprintf(out, n, "Kx7pQm2vRt9a"); }
bool running() { return sc.otaPw != 0; }
}
namespace wifimgr {
void tick() {}
void setCredentials(const char *, const char *) {}
void forget() {}
bool hasCredentials() { return sc.creds; }
State state() { return sc.wifi; }
const char *ssid() { return "HomeNetwork-5G-upstairs"; }
int rssi() { return -61; }
bool powerSave() { return false; }
void setPowerSave(bool) {}
IpConfig ipConfig() { return IpConfig{sc.v4, sc.dhcp, 0xC0A8FEFE, 0xFFFFFF00, 0xC0A8FE01, 0xC0A8FE01}; }
void setIpConfig(const IpConfig &) {}
// The longest IPv6 address text: no zero group to shorten, four digits in each group.
static const uint8_t kGlobal[16] = {0x2a, 0x02, 0xa3, 0x1a, 0xe1, 0x3f, 0x1c, 0x1d, 0xf6, 0x12, 0xfa, 0xff, 0xfe, 0x5b, 0x9c, 0xd8};
static const uint8_t kLocal[16] = {0xfe, 0x80, 0, 0, 0, 0, 0, 0, 0xf6, 0x12, 0xfa, 0xff, 0xfe, 0x5b, 0x9c, 0xd8};
Ip6Config ip6Config() {
  Ip6Config c = {};
  c.mode = (V6Mode)sc.v6;
  memcpy(c.addr, kGlobal, 16);
  return c;
}
void setIp6Config(const Ip6Config &) {}
bool curIp6Global(uint8_t out[16]) { if (sc.wifi != State::Connected || !sc.v6 || !sc.v6global) return false; memcpy(out, kGlobal, 16); return true; }
bool curIp6Local(uint8_t out[16]) { if (sc.wifi != State::Connected || !sc.v6) return false; memcpy(out, kLocal, 16); return true; }
int ifIndex() { return 1; }
void start() {}
void stop() {}
uint32_t curIp() { return sc.wifi == State::Connected && sc.v4 ? 0xC0A8FEFE : 0; }
uint32_t curMask() { return 0xFFFFFF00; }
uint32_t curGw() { return 0xC0A8FE01; }
uint32_t curDns() { return 0xC0A8FE01; }
int scan(ScanResult *out, int max) {
  const char *names[] = {"HomeNetwork-5G-upstairs", "Siewna", "Cafe_Guest_Open_Network_2.4GHz", "x"};
  int n = 0;
  for (; n < 4 && n < max; n++) { snprintf(out[n].ssid, 33, "%s", names[n]); out[n].rssi = -50 - 12 * n; out[n].open = n == 2; }
  return n;
}
}
namespace alarmclock {
void begin() {}
Alarm get(int i) { return Alarm{(uint8_t)(i == 0 ? 6 : 7), (uint8_t)(i == 0 ? 45 : 0), (uint8_t)(i < 2 && sc.alarmOn), (uint8_t)(i % kRepeatCount), (uint8_t)(sc.alarmSec ? 30 : 0)}; }
void set(int, const Alarm &) {}
void tick(const struct tm *) {}
bool ringing() { return sc.ringing != 0; }
int ringingIndex() { return sc.ringing == 2 ? -1 : 0; }
void stop() { sc.ringing = 0; }
void test() { sc.ringing = 2; }
uint8_t volume() { return 10; }
void setVolume(uint8_t) {}
bool next(const struct tm *, uint8_t &h, uint8_t &m, uint8_t &s) { h = 6; m = 45; s = (uint8_t)(sc.alarmSec ? 30 : 0); return sc.alarmOn; }
}

// ---------------- display ----------------
// The shapes of TFT_eSPI. Each function tests each pixel of the bounding box.
void TFT_eSPI::fillRect(int32_t x, int32_t y, int32_t w, int32_t h, uint16_t c) {
  for (int32_t j = y; j < y + h; j++)
    for (int32_t i = x; i < x + w; i++) drawPixel(i, j, c);
}
void TFT_eSPI::fillRoundRect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t r, uint16_t c) {
  for (int32_t j = 0; j < h; j++)
    for (int32_t i = 0; i < w; i++) {
      int dx = i < r ? r - i : i >= w - r ? i - (w - r - 1) : 0;
      int dy = j < r ? r - j : j >= h - r ? j - (h - r - 1) : 0;
      if (dx * dx + dy * dy <= r * r) drawPixel(x + i, y + j, c);
    }
}
void TFT_eSPI::drawRoundRect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t r, uint16_t c) {
  for (int32_t j = 0; j < h; j++)
    for (int32_t i = 0; i < w; i++) {
      auto in = [&](int a, int b) {
        if (a < 0 || b < 0 || a >= w || b >= h) return false;
        int dx = a < r ? r - a : a >= w - r ? a - (w - r - 1) : 0;
        int dy = b < r ? r - b : b >= h - r ? b - (h - r - 1) : 0;
        return dx * dx + dy * dy <= r * r;
      };
      if (in(i, j) && !(in(i - 1, j) && in(i + 1, j) && in(i, j - 1) && in(i, j + 1))) drawPixel(x + i, y + j, c);
    }
}
void TFT_eSPI::fillCircle(int32_t x, int32_t y, int32_t r, uint16_t c) {
  for (int j = -r; j <= r; j++) for (int i = -r; i <= r; i++) if (i * i + j * j <= r * r) drawPixel(x + i, y + j, c);
}
void TFT_eSPI::drawCircle(int32_t x, int32_t y, int32_t r, uint16_t c) {
  for (int j = -r; j <= r; j++) for (int i = -r; i <= r; i++) { int d = i * i + j * j; if (d <= r * r && d > (r - 1) * (r - 1)) drawPixel(x + i, y + j, c); }
}
void TFT_eSPI::fillTriangle(int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t x2, int32_t y2, uint16_t c) {
  int minx = std::min(x0, std::min(x1, x2)), maxx = std::max(x0, std::max(x1, x2));
  int miny = std::min(y0, std::min(y1, y2)), maxy = std::max(y0, std::max(y1, y2));
  auto e = [](int ax, int ay, int bx, int by, int px, int py) { return (bx - ax) * (py - ay) - (by - ay) * (px - ax); };
  for (int y = miny; y <= maxy; y++) for (int x = minx; x <= maxx; x++) {
    int a = e(x0, y0, x1, y1, x, y), b = e(x1, y1, x2, y2, x, y), d = e(x2, y2, x0, y0, x, y);
    if ((a >= 0 && b >= 0 && d >= 0) || (a <= 0 && b <= 0 && d <= 0)) drawPixel(x, y, c);
  }
}

// Select a GFX font. Find the largest glyph height above and below the baseline.
void TFT_eSPI::setFreeFont(const GFXfont *f) {
  font_ = 1;
  gfx_ = f;
  glyphAb_ = glyphBb_ = 0;
  int n = f->last - f->first; // same as the library: it does not examine the last glyph
  for (int c = 0; c < n; c++) {
    int ab = -f->glyph[c].yOffset;
    if (ab > glyphAb_) glyphAb_ = ab;
    int bb = f->glyph[c].height - ab;
    if (bb > glyphBb_) glyphBb_ = bb;
  }
}

// Read one UTF-8 character of 1 to 3 bytes and move s after it.
static uint16_t utf8(const char *&s) {
  uint8_t c = (uint8_t)*s++;
  if (c < 0x80) return c;
  if ((c & 0xE0) == 0xC0 && *s) { uint16_t r = (uint16_t)(((c & 0x1F) << 6) | ((uint8_t)*s & 0x3F)); s++; return r; }
  if ((c & 0xF0) == 0xE0 && s[0] && s[1]) { uint16_t r = (uint16_t)(((c & 0x0F) << 12) | (((uint8_t)s[0] & 0x3F) << 6) | ((uint8_t)s[1] & 0x3F)); s += 2; return r; }
  return c;
}

// The glyph width table of font 6 or font 7. RLE: run-length encoding.
static const unsigned char *rleWidths(int font) { return font == 6 ? widtbl_f64 : widtbl_f7s; }

// The width of the text in pixels. The last glyph counts only its drawn width.
int16_t TFT_eSPI::textWidth(const char *s) {
  int w = 0;
  if (font_ == 6 || font_ == 7) {
    for (; *s; s++) { uint8_t c = (uint8_t)*s; w += rleWidths(font_)[(c > 31 && c < 128 ? c : 32) - 32]; }
    return (int16_t)w;
  }
  if (!gfx_) return (int16_t)(strlen(s) * 6);
  while (*s) {
    uint16_t u = utf8(s);
    if (u < gfx_->first || u > gfx_->last) continue;
    const GFXglyph &gl = gfx_->glyph[u - gfx_->first];
    w += *s ? gl.xAdvance : gl.xOffset + gl.width;
  }
  return (int16_t)w;
}

// Draw the text at x, y. The datum selects the point of the text that x, y gives.
int16_t TFT_eSPI::drawString(const char *s, int32_t x, int32_t y) {
  int cw = textWidth(s);
  // Fonts 6 and 7: each byte is a run of 1 to 128 pixels. Bit 7 selects the text colour.
  if (font_ == 6 || font_ == 7) {
    const int height = 48;
    if (datum_ == TC_DATUM || datum_ == MC_DATUM) x -= cw / 2;
    if (datum_ == TR_DATUM || datum_ == MR_DATUM) x -= cw;
    if (datum_ == ML_DATUM || datum_ == MC_DATUM || datum_ == MR_DATUM) y -= height / 2;
    for (; *s; s++) {
      uint8_t c = (uint8_t)*s;
      if (c < 32 || c > 127) c = 32;
      int width = rleWidths(font_)[c - 32];
      const unsigned char *p = font_ == 6 ? chrtbl_f64[c - 32] : chrtbl_f7s[c - 32];
      int total = width * height, pc = 0;
      while (pc < total) {
        uint8_t line = *p++;
        bool on = line & 0x80;
        int run = (line & 0x7F) + 1;
        for (int k = 0; k < run && pc < total; k++, pc++) drawPixel(x + pc % width, y + pc / width, on ? fg_ : bg_);
      }
      x += width;
    }
    return (int16_t)cw;
  }
  if (!gfx_) return 0;
  // GFX font: y is the top of the tallest glyph. For *_BASELINE, y is the baseline.
  int base = y + glyphAb_;
  if (datum_ == TC_DATUM || datum_ == MC_DATUM || datum_ == C_BASELINE) x -= cw / 2;
  if (datum_ == TR_DATUM || datum_ == MR_DATUM || datum_ == R_BASELINE) x -= cw;
  if (datum_ == ML_DATUM || datum_ == MC_DATUM || datum_ == MR_DATUM) base -= glyphAb_ / 2;
  if (datum_ >= L_BASELINE) base -= glyphAb_;
  // Fill the background of the text when the two colours are different.
  if (fg_ != bg_) {
    const char *t = s;
    uint16_t u = utf8(t);
    int xo = 0, w = cw;
    if (u >= gfx_->first && u <= gfx_->last) { xo = gfx_->glyph[u - gfx_->first].xOffset; if (xo > 0) xo = 0; else w -= xo; }
    fillRect(x + xo, base - glyphAb_, w, glyphAb_ + glyphBb_, bg_);
  }
  while (*s) {
    uint16_t u = utf8(s);
    if (u < gfx_->first || u > gfx_->last) continue;
    const GFXglyph &gl = gfx_->glyph[u - gfx_->first];
    const uint8_t *bm = gfx_->bitmap + gl.bitmapOffset;
    int bit = 0;
    for (int j = 0; j < gl.height; j++)
      for (int i = 0; i < gl.width; i++, bit++)
        if (bm[bit >> 3] & (0x80 >> (bit & 7))) drawPixel(x + gl.xOffset + i, base + gl.yOffset + j, fg_);
    x += gl.xAdvance;
  }
  return (int16_t)cw;
}

// ---------------- checks ----------------
// rects: the text boxes of the current frame. frameProblems: the problems found since the last picture.
struct TextRect { std::string s; int x, y, w, h; };
static std::vector<TextRect> rects;
static std::vector<std::string> problems, frameProblems;
static TFT_eSPI *shown = nullptr;

// src/Ui.cpp calls these two hooks for each text and for each text that must fit a box.
void uiTextHook(const char *s, int x, int y, int w, int h) { rects.push_back(TextRect{s, x, y, w, h}); }
void uiFitHook(const char *s, int w, int maxW) {
  if (w > maxW) frameProblems.push_back(std::string("does not fit its box (") + std::to_string(w) + " > " + std::to_string(maxW) + " px): \"" + s + "\"");
}

// The UI shows a complete frame. Examine each text box of the frame.
// The bottom edge permits 1 pixel below the screen.
void TFT_eSprite::pushSprite(int, int) {
  shown = this;
  for (size_t i = 0; i < rects.size(); i++) {
    const TextRect &a = rects[i];
    if (a.w <= 0) continue;
    if (a.x < 0 || a.x + a.w > w_ || a.y < 0 || a.y + a.h > h_ + 1)
      frameProblems.push_back("leaves the screen (x " + std::to_string(a.x) + ".." + std::to_string(a.x + a.w) + " of " + std::to_string(w_) + "): \"" + a.s + "\"");
    for (size_t j = i + 1; j < rects.size(); j++) {
      const TextRect &b = rects[j];
      if (b.w <= 0) continue;
      const int gap = 5; // minimum space in pixels between two texts on one line
      bool rows = a.y < b.y + b.h && b.y < a.y + a.h;
      if (rows && a.x < b.x + b.w && b.x < a.x + a.w)
        frameProblems.push_back("overlap: \"" + a.s + "\" and \"" + b.s + "\"");
      else if (rows && a.x < b.x + b.w + gap && b.x < a.x + a.w + gap)
        frameProblems.push_back("too close (under " + std::to_string(gap) + " px): \"" + a.s + "\" and \"" + b.s + "\"");
    }
  }
  rects.clear();
}

// ---------------- driver ----------------
// Test hooks at the end of src/Ui.cpp. They go directly to a page or a row.
namespace ui { int hostPage(); void hostHome(); void hostSelect(int row); int hostConnRow(int c); int hostV4Row(int r); void hostSleep(int seconds); }
using namespace ui; // the page names and the row names (src/UiPages.h)

static std::string outDir;
static int shotNo = 0;

// Run the UI n times. Each run moves the time by 60 ms.
static void ticks(int n = 2) {
  for (int i = 0; i < n; i++) { g_ms += 60; rects.clear(); ui::tick(); }
}

// Draw the screen again and write it as a PPM picture (RGB565 changed to 8-bit RGB).
// Report the problems found since the last picture with this name.
static void shot(const char *name) {
  g_ms += 1100; // move the time 1.1 s: this makes the UI draw the screen again
  rects.clear();
  ui::tick();
  if (!shown) return;
  char path[512];
  snprintf(path, sizeof(path), "%s/%02d_%s.ppm", outDir.c_str(), shotNo++, name);
  FILE *f = fopen(path, "wb");
  if (!f) return;
  fprintf(f, "P6\n%d %d\n255\n", shown->w_, shown->h_);
  for (uint16_t c : shown->fb_) {
    uint8_t rgb[3] = {(uint8_t)((c >> 11) * 255 / 31), (uint8_t)(((c >> 5) & 63) * 255 / 63), (uint8_t)((c & 31) * 255 / 31)};
    fwrite(rgb, 1, 3, f);
  }
  fclose(f);
  for (const std::string &p : frameProblems) problems.push_back(std::string(name) + ": " + p);
  frameProblems.clear();
}

// Input helpers. key: 'e' = click, 'h' = hold (go back), '+' / '-' = one step of the knob.
// sel: put the cursor on a row. expect: report a problem if the UI is not on the given page.
static void key(char c, int n = 1) {
  for (int i = 0; i < n; i++) { ui::remote(c); ticks(); }
}
static void turn(int n) { key(n > 0 ? '+' : '-', abs(n)); }
static void sel(int row) { ui::hostSelect(row); ticks(1); }
static void expect(int page, const char *where) {
  if (ui::hostPage() != page) {
    problems.push_back(std::string("DRIVER: expected page ") + std::to_string(page) + " at " + where + ", on " + std::to_string(ui::hostPage()));
  }
}
// Open the menu, then the given row of the menu. List row 0 is Back: list row = name + 1.
static void menu(int m = -1) {
  ui::hostHome(); ticks(1);
  key('e'); expect(P_MENU, "menu");
  if (m >= 0) { sel(m + 1); key('e'); }
}
// Put the cursor on a row of the connectivity page. The rows change with the link mode.
static void connRow(int c) { sel(ui::hostConnRow(c)); }

int main(int argc, char **argv) {
  if (argc < 4) { fprintf(stderr, "usage: uisim <lang> <rotation> <outdir> [colour scheme]\n"); return 2; }
  g_prefs["lang"] = atoi(argv[1]);
  g_prefs["rot"] = atoi(argv[2]);
  if (argc > 4) g_prefs["theme"] = atoi(argv[4]);
  outDir = argv[3];
  bool portrait = atoi(argv[2]) & 1;
  setenv("TZ", "UTC0", 1);
  ui::begin();

  // --- home, every sync state ---
  shot("home_searching");
  sc.coherence = 0.9f; sc.quality = 1; sc.wifi = wifimgr::State::Connecting; sc.creds = true;
  shot("home_acquiring");
  sc.st = discipline::State::Provisional; sc.wifi = wifimgr::State::Failed;
  shot("home_provisional");
  sc.st = discipline::State::Locked; sc.frameAge = 13; sc.est = 400; sc.quality = 5; sc.wifi = wifimgr::State::Connected; sc.alarmOn = true;
  shot("home_locked");
  sc.quality = 3; sc.frameAge = 59 * 60; sc.est = 9400;
  shot("home_locked_fair");
  sc.frameAge = 119 * 60; sc.est = 123456; sc.quality = 2;
  shot("home_locked_old");
  sc.st = discipline::State::Locked; sc.frameAge = 47 * 3600; sc.est = 2345678; sc.quality = 0; sc.coherence = 0.1f; sc.wifi = wifimgr::State::Off;
  shot("home_holdover");
  sc.frameAge = 12 * 86400; sc.est = 59000000; sc.wifi = wifimgr::State::Off; sc.creds = false; sc.alarmOn = false;
  shot("home_holdover_days");
  sc.st = discipline::State::Locked; sc.frameAge = 13; sc.est = 400; sc.quality = 4; sc.coherence = 0.9f; sc.wifi = wifimgr::State::Connected; sc.creds = true; sc.alarmOn = true;
  // each signal level in each sync state, with the longest values
  for (int st = 0; st < 4; st++)
    for (int q = 0; q <= 5; q++) {
      sc.st = st == 0 ? discipline::State::Searching : st == 1 ? discipline::State::Provisional : discipline::State::Locked;
      sc.frameAge = st == 0 ? UINT32_MAX : st == 3 ? 47 * 3600 : 119;
      sc.est = st == 0 ? -1 : st == 3 ? 2345678 : 9900;
      sc.quality = q; sc.coherence = q ? 0.9f : 0.1f;
      sc.wifi = (wifimgr::State)((st + q) % 4);
      sc.battery = (st + q) % 5;
      char n[40]; snprintf(n, sizeof(n), "home_state%d_q%d", st, q); shot(n);
    }
  sc.st = discipline::State::Locked; sc.frameAge = 13; sc.est = 400; sc.quality = 4; sc.coherence = 0.9f; sc.wifi = wifimgr::State::Connected;
  sc.battery = 2;
  sc.ringing = 2; shot("ring_test"); sc.ringing = 1; shot("ring_alarm");
  sc.alarmSec = true; shot("ring_alarm_seconds"); sc.ringing = 0; ticks();
  // the top line: an alarm with seconds, the other link modes, IPv6 addresses
  shot("home_alarm_seconds"); sc.alarmSec = false;
  sc.mode = conn::Mode::Bluetooth; shot("home_bluetooth");
  sc.mode = conn::Mode::Off; shot("home_link_off");
  sc.mode = conn::Mode::Wifi; sc.v4 = false; sc.v6 = 1; shot("home_ipv6");
  sc.v6global = false; shot("home_ipv6_local"); sc.alarmOn = false; shot("home_ipv6_local_wide");
  sc.v6global = true; shot("home_ipv6_wide");
  sc.alarmOn = true; sc.v4 = true; sc.v6 = 0;
  // the home panels: a turn of the knob selects the next one. The clock shows 21:58 UTC (night).
  const char *panels[] = {"sun", "moon", "calendar", "star"};
  for (const char *pn : panels) { turn(1); char n[48]; snprintf(n, sizeof(n), "home_panel_%s", pn); shot(n); }
  // daytime (+12 h), then the next day, then the polar night and the polar day
  turn(-3); sc.shiftS = 12 * 3600; shot("home_panel_sun_day");
  sc.shiftS = 86400 + 3600; shot("home_panel_sun_next_day");
  sc.lat = 89; shot("home_panel_sun_polar_night");
  sc.lat = -89; shot("home_panel_sun_polar_day");
  sc.lat = -33.9; sc.lon = 151.2; turn(1); shot("home_panel_moon_south");
  turn(2); shot("home_panel_star_south");
  sc.lat = 52.1458; sc.lon = 18.2083; sc.shiftS = 0;
  // the last day of a year, in a leap year: week 53, 0 days left
  turn(-1); sc.shiftS = 1861920000LL - kUtc0 - 600; shot("home_panel_calendar_year_end");
  sc.shiftS = 0;
  turn(2); expect(P_HOME, "panels"); shot("home_panel_signal_again");

  menu(); sel(M_ROT + 1); shot("menu_rotation");
  if (portrait) goto done; // the menus are always landscape: rotations 0 and 2 test them

  // --- menu: each row ---
  sel(1); shot("menu_1"); sel(M_FLASH + 1); shot("menu_2");
  sc.alarmOn = false; sc.wifi = wifimgr::State::Off; sc.creds = false;
  sel(1); shot("menu_1_nothing_set");
  sc.alarmOn = true; sc.wifi = wifimgr::State::Connected; sc.creds = true;

  // --- connectivity: WiFi ---
  menu(M_CONN); expect(P_CONN, "connectivity");
  shot("conn_wifi"); connRow(C_FORGET); shot("conn_wifi_2");
  for (int st = 0; st < 3; st++) {
    sc.wifi = st == 0 ? wifimgr::State::Connecting : st == 1 ? wifimgr::State::Failed : wifimgr::State::Off;
    sel(1); shot(st == 0 ? "conn_wifi_connecting" : st == 1 ? "conn_wifi_failed" : "conn_wifi_idle");
  }
  sc.wifi = wifimgr::State::Off; sc.creds = false; sel(1); shot("conn_wifi_not_set");
  sc.wifi = wifimgr::State::Connected; sc.creds = true;
  sc.ntpAll = true; sc.v6 = 1; sel(1); shot("conn_wifi_everything_on");
  sc.v4 = false; sel(1); shot("conn_wifi_ipv6_only"); sc.v6global = false; shot("conn_wifi_ipv6_local");
  sc.v6global = true; sc.v4 = true; sc.ntpAll = false; sc.v6 = 0;
  connRow(C_MODE); key('e'); expect(P_CHOICE, "link choice"); shot("conn_mode_choice"); key('h'); expect(P_CONN, "link choice left");

  // IPv4
  connRow(C_V4); key('e'); expect(P_V4, "ipv4"); shot("ipv4_dhcp");
  sc.v4 = false; sel(1); shot("ipv4_off"); sc.v4 = true;
  sc.dhcp = false; sel(1); shot("ipv4_static");
  for (int w = V4_IP; w <= V4_DNS; w++) {
    sel(ui::hostV4Row(w)); key('e'); expect(P_IP, "ip editor");
    char n[32]; snprintf(n, sizeof(n), "ip_editor_%d", w - V4_IP); shot(n);
    if (w == V4_IP) { key('e'); shot("ip_editor_edit"); key('h'); }
    key('h'); expect(P_V4, "ip editor left");
  }
  sel(1); key('e'); expect(P_CHOICE, "ipv4 choice"); shot("ipv4_choice");
  sel(1); key('e'); expect(P_CONFIRM, "both off"); shot("both_off_confirm"); turn(1); shot("both_off_confirm_2"); key('h');
  sc.dhcp = true; key('h'); expect(P_CONN, "ipv4 left");

  // IPv6
  connRow(C_V6); key('e'); expect(P_V6, "ipv6"); shot("ipv6_off");
  sc.v6 = 1; sel(1); shot("ipv6_auto"); sc.v6global = false; shot("ipv6_auto_local");
  sc.wifi = wifimgr::State::Connecting; shot("ipv6_auto_no_address"); sc.wifi = wifimgr::State::Connected; sc.v6global = true;
  sel(1); key('e'); expect(P_CHOICE, "ipv6 choice"); shot("ipv6_choice"); key('h');
  sc.v6 = 2; sel(1); shot("ipv6_static");
  sel(2); key('e'); expect(P_IP6, "ipv6 keypad"); shot("ipv6_keypad_full_address");
  sel(18); for (int i = 0; i < 39; i++) key('e'); // delete all 39 characters
  shot("ipv6_keypad_empty");
  sel(2); key('e'); sel(20); key('e'); shot("ipv6_keypad_incomplete"); sel(18); key('e');
  sel(19); key('e'); shot("ipv6_keypad_prefix");
  sel(1); key('e'); sel(17); key('e'); shot("ipv6_keypad_gap"); key('e'); shot("ipv6_keypad_one_gap_only");
  sel(13); key('e'); sel(20); shot("ipv6_keypad_ok");
  sel(18); for (int i = 0; i < 39; i++) key('e');
  sel(15); for (int i = 0; i < 40; i++) key('e'); // enter f until full: the keypad starts each new group
  shot("ipv6_keypad_no_room");
  key('h'); expect(P_V6, "ipv6 keypad left");
  sc.v6 = 0; key('h'); expect(P_CONN, "ipv6 left");

  // NTP modes
  connRow(C_NTP); key('e'); expect(P_NTP, "ntp"); shot("ntp"); sc.ntpAll = true; sel(4); shot("ntp_all");
  sc.v4 = false; sc.v6 = 1; shot("ntp_no_ipv4"); sc.v4 = true; sc.v6 = 0;
  key('e'); expect(P_CHOICE, "ntp interval"); shot("ntp_interval"); key('h');
  sc.ntpAll = false; key('h'); expect(P_CONN, "ntp left");

  connRow(C_PSAVE); key('e'); shot("conn_psave_toggled");
  // firmware update over WiFi: off, a password, the longest password; the choice and the keyboard
  connRow(C_OTA); shot("conn_ota_off");
  sc.otaPw = 1; shot("conn_ota_on");
  sc.otaPw = 2; shot("conn_ota_longest");
  key('e'); expect(P_CHOICE, "ota choice"); shot("ota_choice");
  sel(2); key('e'); expect(P_TEXT, "ota keyboard"); shot("ota_keyboard_longest"); key('h');
  if (ui::hostPage() == P_CONFIRM) { turn(1); key('e'); }
  sc.otaPw = 0; expect(P_CONN, "ota left");
  connRow(C_FORGET); key('e'); expect(P_CONFIRM, "forget"); shot("wifi_forget_confirm"); turn(1); shot("wifi_forget_confirm_2"); key('h');
  connRow(C_PASSWORD); key('e'); expect(P_TEXT, "change password"); shot("keyboard_password");
  for (int pg = 1; pg < 4; pg++) { sel(-7 + pg); key('e'); char n[32]; snprintf(n, sizeof(n), "keyboard_page_%d", pg); shot(n); }
  sel(-1); key('e'); shot("keyboard_too_short");
  sel(0); key('e'); key('h'); expect(P_CONFIRM, "discard"); shot("discard_confirm"); turn(1); key('e');
  expect(P_CONN, "password left");
  connRow(C_NETWORK); key('e'); expect(P_SCAN, "scan"); shot("wifi_scan"); sel(6); shot("wifi_scan_2");
  key('e'); expect(P_TEXT, "hidden ssid"); shot("keyboard_ssid");
  sel(0); for (int i = 0; i < 32; i++) key('e');
  sel(3); key('e'); shot("keyboard_full");
  sel(-1); key('e'); expect(P_CONFIRM, "hidden confirm"); shot("hidden_confirm");
  key('e'); expect(P_TEXT, "hidden password"); shot("keyboard_hidden_password");

  // --- connectivity: Bluetooth, then link off ---
  sc.mode = conn::Mode::Bluetooth;
  menu(); sel(1); shot("menu_1_bluetooth");
  menu(M_CONN); expect(P_CONN, "bluetooth"); shot("conn_bt"); connRow(C_BT_LAST); shot("conn_bt_2");
  for (int ph = (int)ble::Phase::Starting; ph <= (int)ble::Phase::Setting; ph++) {
    sc.btPhase = (ble::Phase)ph; sel(1);
    char n[32]; snprintf(n, sizeof(n), "conn_bt_phase_%d", ph); shot(n);
  }
  sc.btPhase = ble::Phase::Idle;
  connRow(C_BT_INTERVAL); key('e'); expect(P_CHOICE, "bt interval"); shot("bt_interval"); key('h');
  connRow(C_BT_LAST); key('e'); expect(P_CLOCKS, "clocks"); shot("bt_clocks"); sel(8); shot("bt_clocks_2"); key('h');
  sc.btFound = -1; connRow(C_BT_LAST); shot("conn_bt_no_round"); key('e'); expect(P_CLOCKS, "no clocks"); shot("bt_clocks_none"); key('h');
  sc.btSetter = false; sel(1); shot("conn_bt_server_only"); sc.btSetter = true; sc.btFound = 8;
  sc.mode = conn::Mode::Off;
  menu(); sel(1); shot("menu_1_link_off");
  menu(M_CONN); expect(P_CONN, "link off"); shot("conn_off");
  sc.mode = conn::Mode::Wifi;

  // --- alarms ---
  menu(M_ALARMS); expect(P_ALARMS, "alarms"); shot("alarms"); sel(7); shot("alarms_2");
  sc.alarmSec = true; sel(1); shot("alarms_seconds");
  sel(1); key('e'); expect(P_ALARM, "alarm"); shot("alarm_edit");
  sel(3); for (int i = 0; i < 4; i++) { char n[32]; snprintf(n, sizeof(n), "alarm_repeat_%d", i); shot(n); key('e'); }
  sel(2); key('e'); expect(P_TIME, "alarm time"); shot("alarm_time"); key('e'); shot("alarm_time_minutes"); key('e'); shot("alarm_time_seconds"); key('e'); shot("alarm_time_ok"); turn(1); shot("alarm_time_cancel"); key('e'); key('h');
  sc.alarmSec = false;
  sc.st = discipline::State::Searching; menu(M_ALARMS); shot("alarms_unlocked"); sc.st = discipline::State::Locked;

  // --- time zone, language ---
  menu(M_ZONE); expect(P_ZONE, "zones");
  for (int i = 0; i < 8; i++) { sel(1 + i * 6); char n[32]; snprintf(n, sizeof(n), "zones_%d", i); shot(n); }
  menu(M_LANG); expect(P_LANG, "languages"); sel(1); shot("languages"); sel(8); shot("languages_2");

  menu(M_THEME); expect(P_THEME, "themes"); sel(1); shot("themes"); sel(9); shot("themes_2"); sel(17); shot("themes_3"); key('h');

  // --- locator, calibration ---
  menu(M_LOC); expect(P_LOC, "locator"); shot("locator"); key('e'); shot("locator_edit"); key('e'); turn(6); shot("locator_ok"); turn(1); shot("locator_cancel");
  menu(M_CAL); expect(P_NUM, "calibration"); shot("calibration"); key('e'); shot("calibration_edit"); key('e'); turn(8); shot("calibration_ok");

  // --- sliders ---
  menu(M_BL); expect(P_SCREEN, "screen"); shot("screen");
  sel(1); key('e'); expect(P_SLIDER, "backlight"); shot("backlight"); key('h');
  sel(2); key('e'); expect(P_SLIDER, "screen sleep"); shot("sleep_off"); turn(2); shot("sleep_10_s");
  turn(130); shot("sleep_600_s"); key('h'); expect(P_SCREEN, "screen sleep left");
  ui::hostSleep(600); sel(2); shot("screen_sleep_set"); menu(); sel(M_BL + 1); shot("menu_sleep_set"); ui::hostSleep(0);
  menu(M_VOL); expect(P_SLIDER, "adc level"); shot("adc_level");

  // --- status pages: each state, small counters and very large counters ---
  menu(M_INFO); expect(P_INFO, "info");
  for (int i = 0; i < 5; i++) { sel(i); char n[32]; snprintf(n, sizeof(n), "info_%d", i + 1); shot(n); }
  sc.big = 3999999999u; sc.frameAge = 12 * 86400; sc.est = 59000000;
  for (int i = 0; i < 5; i++) { sel(i); char n[32]; snprintf(n, sizeof(n), "info_%d_big", i + 1); shot(n); }
  sc.big = 0; sc.frameAge = 13; sc.est = 400;
  sc.st = discipline::State::Searching; sc.frameAge = UINT32_MAX; sc.est = -1; sc.coherence = 0.1f; sc.quality = 0;
  sc.wifi = wifimgr::State::Failed;
  for (int i = 0; i < 3; i++) { sel(i); char n[32]; snprintf(n, sizeof(n), "info_%d_cold", i + 1); shot(n); }
  sc.wifi = wifimgr::State::Off; sc.creds = false; sel(2); shot("info_3_off");
  sc.st = discipline::State::Locked; sc.frameAge = 13; sc.est = 400; sc.coherence = 0.9f; sc.quality = 4; sc.wifi = wifimgr::State::Connected; sc.creds = true;
  sc.dhcp = false; sel(2); shot("info_3_static"); sc.dhcp = true;
  sc.v6 = 1; sel(2); shot("info_3_dual_stack"); sc.v6 = 2; shot("info_3_ipv6_static");
  sc.v4 = false; sc.v6 = 1; shot("info_3_ipv6_only"); sc.v6global = false; shot("info_3_ipv6_local");
  sc.wifi = wifimgr::State::Connecting; shot("info_3_ipv6_connecting"); sc.wifi = wifimgr::State::Connected;
  sc.v6global = true; sc.v4 = true; sc.v6 = 0;
  sc.mode = conn::Mode::Bluetooth; shot("info_3_bluetooth"); sc.btFound = -1; shot("info_3_bluetooth_no_round");
  sc.btSetter = false; shot("info_3_bluetooth_server_only"); sc.btSetter = true; sc.btFound = 8;
  sc.btPhase = ble::Phase::NoTime; shot("info_3_bluetooth_no_time"); sc.btPhase = ble::Phase::Idle;
  sc.mode = conn::Mode::Off; shot("info_3_link_off"); sc.mode = conn::Mode::Wifi;

  // --- restart, update ---
  menu(M_RESTART); expect(P_CONFIRM, "restart"); shot("restart_confirm");
  menu(M_FLASH); expect(P_CONFIRM, "update"); shot("update_confirm");

  // Print each problem one time. The exit code is 1 if there is a problem.
done:
  std::sort(problems.begin(), problems.end());
  problems.erase(std::unique(problems.begin(), problems.end()), problems.end());
  for (const std::string &p : problems) printf("%s\n", p.c_str());
  return problems.empty() ? 0 : 1;
}
