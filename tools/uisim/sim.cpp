// Host renderer for the UI: compiles src/Ui.cpp against stand-ins for the
// display library and the rest of the firmware, walks every screen and writes
// one picture per screen. Text that leaves the screen, overlaps other text or
// does not fit its button is reported.
//
//   uisim <language index> <rotation 0..3> <output dir> [colour scheme index]
//
// Run through tools/uitest.py (make uitest).
#include "Arduino.h"
#include "TFT_eSPI.h"
#include "Preferences.h"
#include "WiFi.h"
#include "esp_timer.h"

#include "../../src/Alarm.h"
#include "../../src/Battery.h"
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

// the display library's own digit fonts, as shipped
#include <Fonts/Font64rle.c>
#include <Fonts/Font7srle.c>

// ---------------- scenario ----------------
struct Scenario {
  discipline::State st = discipline::State::Searching;
  uint32_t frameAge = UINT32_MAX;
  int32_t est = -1;
  float coherence = 0.1f;
  int quality = 0;
  wifimgr::State wifi = wifimgr::State::Off;
  bool creds = false;
  bool dhcp = true;
  bool alarmOn = false;
  int ringing = 0; // 0 no, 1 alarm, 2 sound test
  uint32_t big = 0; // counters
  int battery = 2;  // charge level 0..3, 4 = on USB power
} sc;

uint32_t g_ms = 100000;
uint32_t millis() { return g_ms; }
void delay(uint32_t ms) { g_ms += ms; }
int64_t esp_timer_get_time() { return (int64_t)g_ms * 1000; }
SerialMock Serial;
EspMock ESP;
WiFiMock WiFi;
std::map<std::string, int> g_prefs;

// Wednesday 30 September 2026 21:58:47 UTC: long names, two-digit day
static const int64_t kUtc0 = 1790805527LL;

namespace discipline {
State state() { return sc.st; }
int64_t offsetAtUs(uint64_t) { return kUtc0 * 1000000LL - 100000000LL; }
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
namespace ntpserver { Stats stats() { return Stats{12 + sc.big, 12 + sc.big}; } }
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
IpConfig ipConfig() { return IpConfig{sc.dhcp, 0xC0A8FEFE, 0xFFFFFF00, 0xC0A8FE01, 0xC0A8FE01}; }
void setIpConfig(const IpConfig &) {}
uint32_t curIp() { return sc.wifi == State::Connected ? 0xC0A8FEFE : 0; }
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
Alarm get(int i) { return Alarm{(uint8_t)(i == 0 ? 6 : 7), (uint8_t)(i == 0 ? 45 : 0), (uint8_t)(i < 2 && sc.alarmOn), (uint8_t)(i % kRepeatCount)}; }
void set(int, const Alarm &) {}
void tick(const struct tm *) {}
bool ringing() { return sc.ringing != 0; }
int ringingIndex() { return sc.ringing == 2 ? -1 : 0; }
void stop() { sc.ringing = 0; }
void test() { sc.ringing = 2; }
uint8_t volume() { return 10; }
void setVolume(uint8_t) {}
bool next(const struct tm *, uint8_t &h, uint8_t &m) { h = 6; m = 45; return sc.alarmOn; }
}

// ---------------- display ----------------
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

void TFT_eSPI::setFreeFont(const GFXfont *f) {
  font_ = 1;
  gfx_ = f;
  glyphAb_ = glyphBb_ = 0;
  int n = f->last - f->first; // as the library: the last glyph is not looked at
  for (int c = 0; c < n; c++) {
    int ab = -f->glyph[c].yOffset;
    if (ab > glyphAb_) glyphAb_ = ab;
    int bb = f->glyph[c].height - ab;
    if (bb > glyphBb_) glyphBb_ = bb;
  }
}

static uint16_t utf8(const char *&s) {
  uint8_t c = (uint8_t)*s++;
  if (c < 0x80) return c;
  if ((c & 0xE0) == 0xC0 && *s) { uint16_t r = (uint16_t)(((c & 0x1F) << 6) | ((uint8_t)*s & 0x3F)); s++; return r; }
  if ((c & 0xF0) == 0xE0 && s[0] && s[1]) { uint16_t r = (uint16_t)(((c & 0x0F) << 12) | (((uint8_t)s[0] & 0x3F) << 6) | ((uint8_t)s[1] & 0x3F)); s += 2; return r; }
  return c;
}

static const unsigned char *rleWidths(int font) { return font == 6 ? widtbl_f64 : widtbl_f7s; }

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

int16_t TFT_eSPI::drawString(const char *s, int32_t x, int32_t y) {
  int cw = textWidth(s);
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
  // free font: y is the top of the tallest glyph, or the baseline for *_BASELINE
  int base = y + glyphAb_;
  if (datum_ == TC_DATUM || datum_ == MC_DATUM || datum_ == C_BASELINE) x -= cw / 2;
  if (datum_ == TR_DATUM || datum_ == MR_DATUM || datum_ == R_BASELINE) x -= cw;
  if (datum_ == ML_DATUM || datum_ == MC_DATUM || datum_ == MR_DATUM) base -= glyphAb_ / 2;
  if (datum_ >= L_BASELINE) base -= glyphAb_;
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
struct TextRect { std::string s; int x, y, w, h; };
static std::vector<TextRect> rects;
static std::vector<std::string> problems, frameProblems;
static TFT_eSPI *shown = nullptr;

void uiTextHook(const char *s, int x, int y, int w, int h) { rects.push_back(TextRect{s, x, y, w, h}); }
void uiFitHook(const char *s, int w, int maxW) {
  if (w > maxW) frameProblems.push_back(std::string("does not fit its box (") + std::to_string(w) + " > " + std::to_string(maxW) + " px): \"" + s + "\"");
}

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
      const int gap = 5; // texts on one line must stay visibly apart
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
namespace ui { int hostPage(); void hostHome(); void hostSelect(int row); int hostWifiRow(int w); }
using namespace ui; // the page and row names (src/UiPages.h)

static std::string outDir;
static int shotNo = 0;

static void ticks(int n = 2) {
  for (int i = 0; i < n; i++) { g_ms += 60; rects.clear(); ui::tick(); }
}

// Everything drawn since the previous picture is checked and reported under this name.
static void shot(const char *name) {
  g_ms += 1100; // force a repaint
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
// Open the menu, and the given row of it. On screen row 0 is Back: list row = name + 1.
static void menu(int m = -1) {
  ui::hostHome(); ticks(1);
  key('e'); expect(P_MENU, "menu");
  if (m >= 0) { sel(m + 1); key('e'); }
}
static void wifiRow(int w) { sel(ui::hostWifiRow(w)); }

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
  // every signal level in every sync state, with the longest values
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
  sc.ringing = 2; shot("ring_test"); sc.ringing = 1; shot("ring_alarm"); sc.ringing = 0; ticks();

  menu(); sel(M_ROT + 1); shot("menu_rotation");
  if (portrait) goto done; // menus are always landscape and were walked at 0 and 180

  // --- menu: every row ---
  sel(1); shot("menu_1"); sel(M_FLASH + 1); shot("menu_2");
  sc.alarmOn = false; sc.wifi = wifimgr::State::Off; sc.creds = false;
  sel(1); shot("menu_1_nothing_set");
  sc.alarmOn = true; sc.wifi = wifimgr::State::Connected; sc.creds = true;

  // --- WiFi ---
  menu(M_WIFI); expect(P_WIFI, "wifi");
  shot("wifi_dhcp"); wifiRow(W_FORGET); shot("wifi_dhcp_2");
  sc.dhcp = false; sel(1); shot("wifi_static"); wifiRow(W_FORGET); shot("wifi_static_2");
  for (int st = 0; st < 3; st++) {
    sc.wifi = st == 0 ? wifimgr::State::Connecting : st == 1 ? wifimgr::State::Failed : wifimgr::State::Off;
    sel(1); shot(st == 0 ? "wifi_connecting" : st == 1 ? "wifi_failed" : "wifi_idle");
  }
  sc.wifi = wifimgr::State::Off; sc.creds = false; sel(1); shot("wifi_not_set");
  sc.wifi = wifimgr::State::Connected; sc.creds = true;
  for (int w = W_IP; w <= W_DNS; w++) {
    wifiRow(w); key('e'); expect(P_IP, "ip editor");
    char n[32]; snprintf(n, sizeof(n), "ip_editor_%d", w - W_IP); shot(n);
    if (w == W_IP) { key('e'); shot("ip_editor_edit"); key('h'); }
    key('h'); expect(P_WIFI, "ip editor left");
  }
  wifiRow(W_PSAVE); key('e'); shot("wifi_psave_toggled");
  wifiRow(W_FORGET); key('e'); expect(P_CONFIRM, "forget"); shot("wifi_forget_confirm"); turn(1); shot("wifi_forget_confirm_2"); key('h');
  wifiRow(W_PASSWORD); key('e'); expect(P_TEXT, "change password"); shot("keyboard_password");
  for (int pg = 1; pg < 4; pg++) { sel(-7 + pg); key('e'); char n[32]; snprintf(n, sizeof(n), "keyboard_page_%d", pg); shot(n); }
  sel(-1); key('e'); shot("keyboard_too_short");
  sel(0); key('e'); key('h'); expect(P_CONFIRM, "discard"); shot("discard_confirm"); turn(1); key('e');
  expect(P_WIFI, "password left");
  wifiRow(W_NETWORK); key('e'); expect(P_SCAN, "scan"); shot("wifi_scan"); sel(6); shot("wifi_scan_2");
  key('e'); expect(P_TEXT, "hidden ssid"); shot("keyboard_ssid");
  sel(0); for (int i = 0; i < 32; i++) key('e');
  sel(3); key('e'); shot("keyboard_full");
  sel(-1); key('e'); expect(P_CONFIRM, "hidden confirm"); shot("hidden_confirm");
  key('e'); expect(P_TEXT, "hidden password"); shot("keyboard_hidden_password");
  sc.dhcp = true;

  // --- alarms ---
  menu(M_ALARMS); expect(P_ALARMS, "alarms"); shot("alarms"); sel(7); shot("alarms_2");
  sel(1); key('e'); expect(P_ALARM, "alarm"); shot("alarm_edit");
  sel(3); for (int i = 0; i < 4; i++) { char n[32]; snprintf(n, sizeof(n), "alarm_repeat_%d", i); shot(n); key('e'); }
  sel(2); key('e'); expect(P_TIME, "alarm time"); shot("alarm_time"); key('e'); shot("alarm_time_edit"); key('e'); key('e'); shot("alarm_time_2"); key('h'); key('h');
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
  menu(M_BL); expect(P_SLIDER, "backlight"); shot("backlight");
  menu(M_VOL); expect(P_SLIDER, "adc level"); shot("adc_level");

  // --- status pages: every state, small and huge counters ---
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

  // --- restart, update ---
  menu(M_RESTART); expect(P_CONFIRM, "restart"); shot("restart_confirm");
  menu(M_FLASH); expect(P_CONFIRM, "update"); shot("update_confirm");

done:
  std::sort(problems.begin(), problems.end());
  problems.erase(std::unique(problems.begin(), problems.end()), problems.end());
  for (const std::string &p : problems) printf("%s\n", p.c_str());
  return problems.empty() ? 0 : 1;
}
