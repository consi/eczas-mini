#include "Eczas.h"
#include "Capture.h"
#include "Demod.h"
#include "Discipline.h"
#include "Prefs.h"

#include <Arduino.h>
#include <ctype.h>
#include <math.h>
#include <string.h>

// Reject frames older than the firmware build day (spec sec. 3 step 7).
// The Makefile passes -DECZAS_BUILD_EPOCH=$(date +%s); this is the fallback.
#ifndef ECZAS_BUILD_EPOCH
#define ECZAS_BUILD_EPOCH 1796083200UL // 2026-12-01 00:00:00 UTC
#endif

namespace eczas {
namespace {

Demod demod;

// Receiver delay. The defaults are the author's unit and location: a total of
// 10300 us measured against tempus1.gum.gov.pl (2026-12-02) at JN99MT, 361 km
// from the transmitter. Recalibrate per unit, set the locator per place.
constexpr double kTxLat = 53.0203, kTxLon = 18.2622; // Solec Kujawski mast, JO93DA
constexpr int32_t kDefaultTotalUs = 10300;
char loc[7] = "JN99MT"; // always a valid locator: this default or a checked one
int32_t cal = 0, prop = 0;
float distKm = 0.0f;

bool parseLocator(const char *s, double &lat, double &lon) {
  if (!s || strlen(s) != 6) return false;
  char a = (char)toupper(s[0]), b = (char)toupper(s[1]), e = (char)toupper(s[4]), f = (char)toupper(s[5]);
  if (a < 'A' || a > 'R' || b < 'A' || b > 'R' || !isdigit(s[2]) || !isdigit(s[3]) ||
      e < 'A' || e > 'X' || f < 'A' || f > 'X') return false;
  // centre of the subsquare (5' x 2.5')
  lon = (a - 'A') * 20.0 - 180.0 + (s[2] - '0') * 2.0 + (e - 'A') * (5.0 / 60.0) + 2.5 / 60.0;
  lat = (b - 'A') * 10.0 - 90.0 + (s[3] - '0') * 1.0 + (f - 'A') * (2.5 / 60.0) + 1.25 / 60.0;
  return true;
}

double kmFromTx(double lat, double lon) { // great circle on the mean sphere
  const double r = M_PI / 180.0;
  double dLat = (lat - kTxLat) * r, dLon = (lon - kTxLon) * r;
  double h = sin(dLat / 2) * sin(dLat / 2) + cos(kTxLat * r) * cos(lat * r) * sin(dLon / 2) * sin(dLon / 2);
  return 2.0 * 6371.0 * asin(sqrt(h));
}

bool locatorValid(const char *s) {
  double lat, lon;
  return parseLocator(s, lat, lon);
}

void applyLocator() {
  double lat, lon;
  parseLocator(loc, lat, lon);
  distKm = (float)kmFromTx(lat, lon);
  prop = (int32_t)lround(distKm / kKmPerUs); // 3.34 us per km
}

uint32_t framesOk = 0, framesAided = 0, framesBad = 0, framesOther = 0;
float lastPeak = 0.0f, lastMatch = 0.0f, marginDb = 0.0f;
uint32_t epochLast = 0;
uint32_t lastSignalMs = 0;    // last frame that passed sync+marker (real e-Czas content)
bool seenSignal = false;
Frame lastFrame;
bool haveFrame = false;       // lastFrame holds the status bits for predictions
volatile bool paused = false;
bool wasPaused = false;
uint32_t schedEpoch = 0;      // slot handed to the demodulator's known-frame search

// ---- reception history ----
struct Bin { uint8_t good, bad; };
Bin bins[kHistoryBins];
uint32_t binNo = 0;           // millis() / 30 s of bins[kHistoryBins - 1]
uint32_t goodMs[24];          // times of the last frames used, for quality()
int goodHead = 0, goodCount = 0;

void binsAdvance() {
  uint32_t now = millis() / (kHistoryBinS * 1000UL);
  uint32_t shift = now - binNo;
  if (!shift) return;
  if (shift >= (uint32_t)kHistoryBins) memset(bins, 0, sizeof(bins));
  else {
    memmove(bins, bins + shift, sizeof(Bin) * (kHistoryBins - shift));
    memset(bins + kHistoryBins - shift, 0, sizeof(Bin) * shift);
  }
  binNo = now;
}

void noteGood() {
  binsAdvance();
  if (bins[kHistoryBins - 1].good < 255) bins[kHistoryBins - 1].good++;
  goodMs[goodHead] = millis();
  goodHead = (goodHead + 1) % 24;
  if (goodCount < 24) goodCount++;
}

void noteBad() {
  binsAdvance();
  if (bins[kHistoryBins - 1].bad < 255) bins[kHistoryBins - 1].bad++;
}

// esp_timer time of a (fractional) 6 kHz sample index
uint64_t idxToEspUs(double n) {
  uint64_t whole = (uint64_t)n;
  return capture::rawToEspUs(capture::outIndexToRaw(whole) + (n - (double)whole) * 8.0 / 3.0);
}

// A flash write can make the sampling timer lose ticks; a frame whose peak was
// sampled before that cannot be timed.
bool timingOk(double n) { return !capture::timingBroken(capture::outIndexToRaw((uint64_t)n)); }

// frame start = peak of bit 26 - 26 bits - demodulator delay - receiver delay
constexpr double kPeakFromStartUs = (26.0 * 20.0 + Demod::kPeakDelayMs) * 1000.0;

void onFrame(const Demod::FrameEvent &ev, void *) {
  // A 0x5555 preamble (e-Czas and RSM frames alike) proves this tone is the
  // 225 kHz carrier: tell the demodulator to keep it.
  uint16_t pre = 0;
  for (int i = 0; i < 16; i++) pre = (uint16_t)((pre << 1) | ev.bits[i]);
  if (__builtin_popcount(pre ^ 0x5555) <= 1) demod.noteSignal();

  // Coherent decisions first, with a second chance on the least reliable bits;
  // then the spec's threshold decisions, which fail in a different way.
  Frame f;
  FrameError err = decodeFrameSoft(ev.bits, ev.soft, 4, ECZAS_BUILD_EPOCH, f);
  if (err != FrameError::Ok) {
    Frame g;
    FrameError e2 = decodeFrame(ev.bitsAlt, ECZAS_BUILD_EPOCH, g);
    if (e2 == FrameError::Ok) { f = g; err = e2; }
    else if (err == FrameError::BadSync) err = e2; // the more specific failure
  }
  if (err != FrameError::BadSync && err != FrameError::BadMarker) {
    lastSignalMs = millis(); // 0x5560 + 101 seen: the e-Czas signal is there
    seenSignal = true;
  }
  if (err != FrameError::Ok) {
    // Only a frame with the e-Czas sync word is a failed e-Czas frame. The rest
    // is RSM traffic (29 % of slots on air) and correlator triggers on noise.
    if (err == FrameError::BadSync) framesOther++;
    else { framesBad++; noteBad(); }
    return;
  }

  if (!timingOk((double)ev.nPeak)) return;
  uint64_t tPeakUs = idxToEspUs((double)ev.nPeak + ev.frac);
  int64_t tStartUs = (int64_t)tPeakUs - (int64_t)kPeakFromStartUs - (cal + prop);

  framesOk++;
  lastPeak = ev.peak;
  marginDb = marginDb == 0.0f ? ev.snrDb : marginDb + 0.25f * (ev.snrDb - marginDb);
  lastFrame = f;
  haveFrame = true;
  if (discipline::onFrame(f.epoch, (uint64_t)tStartUs)) {
    epochLast = f.epoch;
    noteGood();
  }
}

// A predicted frame was looked for (see Demod::expectFrame).
void onAided(const Demod::AidedEvent &ev, void *) {
  if (ev.tag == epochLast) return; // that frame was decoded: already measured
  if (discipline::state() != discipline::State::Locked) return;
  if (!ev.good()) return;
  if (!timingOk(ev.nPeak)) return;
  uint64_t tPeakUs = idxToEspUs(ev.nPeak);
  int64_t tStartUs = (int64_t)tPeakUs - (int64_t)kPeakFromStartUs - (cal + prop);
  demod.noteSignal();
  lastSignalMs = millis();
  seenSignal = true;
  lastMatch = ev.rho;
  if (discipline::onFrame(ev.tag, (uint64_t)tStartUs)) {
    framesAided++;
    epochLast = ev.tag;
    noteGood();
  }
}

// Once the clock is set, hand the demodulator the next slot's frame: its time
// and every bit are known (the status bits rarely change; when they do, aided
// reception pauses until one frame is decoded the normal way).
void schedule(uint64_t absIdx0) {
  if (!haveFrame || demod.expecting() || !demod.tuned()) return;
  if (discipline::state() != discipline::State::Locked) return;
  uint64_t tBlockUs = capture::rawToEspUs(capture::outIndexToRaw(absIdx0));
  int64_t off = discipline::offsetAtUs(tBlockUs);
  int64_t utcUs = (int64_t)tBlockUs + off;
  if (utcUs < 1000000LL) return;
  uint32_t e = (uint32_t)(((utcUs - 1000000LL) / 3000000LL + 1) * 3LL); // slot starting later than 1 s ago
  if (e == schedEpoch) return;
  schedEpoch = e;

  uint8_t full[12] = {0x55, 0x55, 0x60}, bits[96];
  encodeFrame(e, lastFrame.tz0, lastFrame.tz1, lastFrame.ls, lastFrame.lss, lastFrame.tzc,
              lastFrame.sk0, lastFrame.sk1, full + 3);
  for (int i = 0; i < 96; i++) bits[i] = (full[i / 8] >> (7 - (i % 8))) & 1;
  double tPeakUs = (double)((int64_t)e * 1000000LL - off) + kPeakFromStartUs + (cal + prop);
  double nPeak = (double)absIdx0 + (tPeakUs - (double)tBlockUs) * 6000.0 / 1e6;
  demod.expectFrame(nPeak, bits, e);
}

void onCaptureReset(void *) {
  demod.reset();
}

void sink(const float *x, int n, uint64_t absIdx0, void *) {
  if (paused) { wasPaused = true; return; }
  if (wasPaused) { wasPaused = false; demod.reset(); }
  schedule(absIdx0);
  demod.process(x, (size_t)n, absIdx0);
}

} // namespace

void begin() {
  bool haveCal = false;
  int32_t oldTau = kDefaultTotalUs;
  char stored[7] = "";
  Preferences p;
  if (prefs::open(p)) {
    p.getString("loc", stored, sizeof(stored));
    haveCal = p.isKey("cal");
    cal = p.getInt("cal", 0);
    oldTau = p.getInt("tau", kDefaultTotalUs); // before 0.3: one number for both parts
    p.end();
  }
  if (locatorValid(stored)) strcpy(loc, stored);
  applyLocator();
  if (!haveCal) { cal = oldTau - prop; prefs::putInt("cal", cal); }
  demod.setFrameCallback(onFrame, nullptr);
  demod.setAidedCallback(onAided, nullptr);
  capture::begin(sink, onCaptureReset, nullptr);
}

void setCalUs(int32_t us) { cal = us; prefs::putInt("cal", cal); }
int32_t calUs() { return cal; }
int32_t propUs() { return prop; }
float distanceKm() { return distKm; }
int32_t tauUs() { return cal + prop; }
void setTauUs(int32_t us) { setCalUs(us - prop); }
const char *locator() { return loc; }

float locatorDistanceKm(const char *s) {
  double lat, lon;
  return parseLocator(s, lat, lon) ? (float)kmFromTx(lat, lon) : -1.0f;
}

bool setLocator(const char *s) {
  if (!locatorValid(s)) return false;
  for (int i = 0; i < 6; i++) loc[i] = (char)toupper(s[i]);
  loc[6] = 0;
  applyLocator();
  prefs::putString("loc", loc);
  return true;
}

void setPaused(bool on) { paused = on; }

Stats stats() {
  Stats s;
  s.framesOk = framesOk;
  s.framesAided = framesAided;
  s.framesBad = framesBad;
  s.framesOther = framesOther;
  s.lastPeak = lastPeak;
  s.lastMatch = lastMatch;
  s.marginDb = marginDb;
  s.toneHz = demod.toneHz();
  s.tonePeakDb = demod.tonePeakDb();
  s.coherence = demod.coherence();
  s.retunes = demod.retunes();
  s.signalAgeS = seenSignal ? (millis() - lastSignalMs) / 1000 : UINT32_MAX;
  s.lastRsCorr = lastFrame.rsCorr;
  s.tz0 = lastFrame.tz0;
  s.tz1 = lastFrame.tz1;
  s.ls = lastFrame.ls;
  s.lss = lastFrame.lss;
  s.tzc = lastFrame.tzc;
  s.sk0 = lastFrame.sk0;
  s.sk1 = lastFrame.sk1;
  return s;
}

int quality() {
  // Frames used in the last 2 minutes (a perfect signal gives about 9), capped
  // by how long ago the last one came, so that a signal that just went away
  // does not keep showing as good while the window empties.
  uint32_t now = millis();
  int n = 0;
  uint32_t youngest = UINT32_MAX;
  for (int i = 0; i < goodCount; i++) {
    uint32_t age = now - goodMs[i];
    if (age < 120000UL) n++;
    if (age < youngest) youngest = age;
  }
  int q = n >= 7 ? 5 : n >= 4 ? 4 : n >= 2 ? 3 : n >= 1 ? 2 : 0;
  if (q > 3 && youngest > 40000UL) q = 3;  // three slots missed in a row
  if (q > 2 && youngest > 75000UL) q = 2;
  if (q) return q;
  return demod.tuned() && demod.coherence() > 0.5f ? 1 : 0;
}

const char *qualityName(int q) {
  static const char *const names[6] = {"no signal", "carrier only", "weak", "fair", "good", "excellent"};
  return names[q < 0 ? 0 : q > 5 ? 5 : q];
}

void history(uint8_t good[kHistoryBins], uint8_t bad[kHistoryBins]) {
  // read-only copy: the capture task owns the bins; a torn read costs one pixel
  uint32_t now = millis() / (kHistoryBinS * 1000UL);
  uint32_t shift = now - binNo;
  for (int i = 0; i < kHistoryBins; i++) {
    uint32_t src = (uint32_t)i + shift;
    good[i] = src < (uint32_t)kHistoryBins ? bins[src].good : 0;
    bad[i] = src < (uint32_t)kHistoryBins ? bins[src].bad : 0;
  }
}

} // namespace eczas
