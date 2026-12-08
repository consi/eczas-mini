// e-Czas service. It sends the 6 kHz audio samples from the capture to the demodulator.
// It decodes each frame, calculates the start time of the frame and gives it to the discipline.
// It also holds the receiver delay settings, the reception statistics and the history.
#include "Eczas.h"
#include "Capture.h"
#include "Demod.h"
#include "Discipline.h"
#include "Prefs.h"

#include <Arduino.h>
#include <ctype.h>
#include <math.h>
#include <string.h>

// The decoder rejects frames older than the firmware build day (spec sec. 3 step 7).
// The Makefile passes -DECZAS_BUILD_EPOCH=$(date +%s). This value is the fallback.
#ifndef ECZAS_BUILD_EPOCH
#define ECZAS_BUILD_EPOCH 1796083200UL // 2026-12-01 00:00:00 UTC
#endif

namespace eczas {
namespace {

Demod demod;

// Receiver delay = calibration + propagation, in microseconds (us).
// The default calibration is for the unit of the author, measured 2026-12-08 with
// tools/calibrate.py: the median of 7 independent network paths to national time servers
// (GUM, BEV, PTB, Observatoire de Paris, NIST, Orange). tempus1/2 alone give about 3 ms less,
// because of the asymmetry of their path. Calibrate each unit again. Set the locator for each location.
constexpr double kTxLat = 53.0203, kTxLon = 18.2622; // Solec Kujawski mast, JO93DA
constexpr int32_t kDefaultCalUs = 12610;
char loc[7] = "JN99MT"; // always a valid locator: this default or a checked one
int32_t cal = 0, prop = 0;
float distKm = 0.0f;

// Converts a 6-character Maidenhead locator to latitude and longitude in degrees.
// Returns false if the locator is not valid.
bool parseLocator(const char *s, double &lat, double &lon) {
  if (!s || strlen(s) != 6) return false;
  char a = (char)toupper(s[0]), b = (char)toupper(s[1]), e = (char)toupper(s[4]), f = (char)toupper(s[5]);
  if (a < 'A' || a > 'R' || b < 'A' || b > 'R' || !isdigit(s[2]) || !isdigit(s[3]) ||
      e < 'A' || e > 'X' || f < 'A' || f > 'X') return false;
  // The result is the centre of the subsquare (5' x 2.5').
  lon = (a - 'A') * 20.0 - 180.0 + (s[2] - '0') * 2.0 + (e - 'A') * (5.0 / 60.0) + 2.5 / 60.0;
  lat = (b - 'A') * 10.0 - 90.0 + (s[3] - '0') * 1.0 + (f - 'A') * (2.5 / 60.0) + 1.25 / 60.0;
  return true;
}

double kmFromTx(double lat, double lon) { // great circle distance on a sphere, radius 6371 km
  const double r = M_PI / 180.0;
  double dLat = (lat - kTxLat) * r, dLon = (lon - kTxLon) * r;
  double h = sin(dLat / 2) * sin(dLat / 2) + cos(kTxLat * r) * cos(lat * r) * sin(dLon / 2) * sin(dLon / 2);
  return 2.0 * 6371.0 * asin(sqrt(h));
}

bool locatorValid(const char *s) {
  double lat, lon;
  return parseLocator(s, lat, lon);
}

// Calculates the distance and the propagation delay from the locator in `loc`.
void applyLocator() {
  double lat, lon;
  parseLocator(loc, lat, lon);
  distKm = (float)kmFromTx(lat, lon);
  prop = (int32_t)lround(distKm / kKmPerUs); // 3.34 us for each km
}

// Reception state. The capture task writes it. stats() and quality() read it.
uint32_t framesOk = 0, framesAided = 0, framesBad = 0, framesOther = 0;
float lastPeak = 0.0f, lastMatch = 0.0f, marginDb = 0.0f;
uint32_t epochLast = 0;       // epoch of the last frame that the discipline used
uint32_t lastSignalMs = 0;    // millis() of the last frame that passed the sync and 101 checks
bool seenSignal = false;
Frame lastFrame;
bool haveFrame = false;       // lastFrame holds the status bits for predictions
volatile bool paused = false, blank = false;
bool wasPaused = false;
uint32_t schedEpoch = 0;      // epoch of the last slot given to the known-frame search

// ---- reception history ----
struct Bin { uint8_t good, bad; };
Bin bins[kHistoryBins];
uint32_t binNo = 0;           // millis() / 30 s of bins[kHistoryBins - 1]
uint32_t goodMs[24];          // ring of the millis() of the last used frames, for quality()
int goodHead = 0, goodCount = 0;

// Moves the bins to make the last bin agree with the time now. New bins start at zero.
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

// Records one frame that the clock used.
void noteGood() {
  binsAdvance();
  if (bins[kHistoryBins - 1].good < 255) bins[kHistoryBins - 1].good++;
  goodMs[goodHead] = millis();
  goodHead = (goodHead + 1) % 24;
  if (goodCount < 24) goodCount++;
}

// Records one e-Czas frame that failed.
void noteBad() {
  binsAdvance();
  if (bins[kHistoryBins - 1].bad < 255) bins[kHistoryBins - 1].bad++;
}

// Returns the esp_timer time of a 6 kHz sample index. The index can have a fraction.
// The capture samples at 16 kHz: one 6 kHz sample is 8/3 raw samples.
uint64_t idxToEspUs(double n) {
  uint64_t whole = (uint64_t)n;
  return capture::rawToEspUs(capture::outIndexToRaw(whole) + (n - (double)whole) * 8.0 / 3.0);
}

// A flash write can make the sampling timer lose ticks.
// If the peak of a frame was sampled before the loss, the time of the frame is not reliable.
bool timingOk(double n) { return !capture::timingBroken(capture::outIndexToRaw((uint64_t)n)); }

// Frame start = peak of bit 26 - 26 bits - demodulator delay - receiver delay.
// One bit is 20 ms. This constant is the 26 bits plus the demodulator delay.
constexpr double kPeakFromStartUs = (26.0 * 20.0 + Demod::kPeakDelayMs) * 1000.0;

// The demodulator calls this for each frame candidate (96 bits).
void onFrame(const Demod::FrameEvent &ev, void *) {
  // e-Czas frames and RSM frames (other traffic on the carrier) start with the 0x5555 preamble.
  // The preamble shows that this tone is the 225 kHz carrier. Tell the demodulator to keep it.
  uint16_t pre = 0;
  for (int i = 0; i < 16; i++) pre = (uint16_t)((pre << 1) | ev.bits[i]);
  if (__builtin_popcount(pre ^ 0x5555) <= 1) demod.noteSignal();

  // Decode the coherent decisions first. On failure, try to flip the 4 least reliable bits.
  // Then decode the threshold decisions of the spec. They fail in a different way.
  Frame f;
  FrameError err = decodeFrameSoft(ev.bits, ev.soft, 4, ECZAS_BUILD_EPOCH, f);
  if (err != FrameError::Ok) {
    Frame g;
    FrameError e2 = decodeFrame(ev.bitsAlt, ECZAS_BUILD_EPOCH, g);
    if (e2 == FrameError::Ok) { f = g; err = e2; }
    else if (err == FrameError::BadSync) err = e2; // e2 is the more specific failure
  }
  if (err != FrameError::BadSync && err != FrameError::BadMarker) {
    lastSignalMs = millis(); // sync word 0x5560 and 101 found: the e-Czas signal is there
    seenSignal = true;
  }
  if (err != FrameError::Ok) {
    // Only a frame with the e-Czas sync word counts as a failed e-Czas frame.
    // The others are RSM frames (29 % of the slots) and correlator triggers on noise.
    if (err == FrameError::BadSync) framesOther++;
    else { framesBad++; noteBad(); }
    return;
  }

  // Calculate the esp_timer time of the frame start.
  if (!timingOk((double)ev.nPeak)) return;
  uint64_t tPeakUs = idxToEspUs((double)ev.nPeak + ev.frac);
  int64_t tStartUs = (int64_t)tPeakUs - (int64_t)kPeakFromStartUs - (cal + prop);

  // Update the statistics and give the frame to the discipline.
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

// The demodulator calls this after it searched for a predicted frame (see Demod::expectFrame).
// A good match gives the arrival time of a frame that has too much noise to decode.
void onAided(const Demod::AidedEvent &ev, void *) {
  if (ev.tag == epochLast) return; // onFrame decoded that frame: the discipline has its time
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

// When the clock is locked, this gives the demodulator the frame of the next slot.
// The time and all the bits of that frame are known. The status bits change rarely.
// After a change, no aided frame matches until onFrame decodes one frame.
void schedule(uint64_t absIdx0) {
  if (!haveFrame || demod.expecting() || !demod.tuned()) return;
  if (discipline::state() != discipline::State::Locked) return;
  // Find the UTC time of this sample block, then the epoch of the slot to predict.
  uint64_t tBlockUs = capture::rawToEspUs(capture::outIndexToRaw(absIdx0));
  int64_t off = discipline::offsetAtUs(tBlockUs);
  int64_t utcUs = (int64_t)tBlockUs + off;
  if (utcUs < 1000000LL) return;
  uint32_t e = (uint32_t)(((utcUs - 1000000LL) / 3000000LL + 1) * 3LL); // first slot after now - 1 s
  if (e == schedEpoch) return;
  schedEpoch = e;

  // Make the 96 bits of the frame and calculate the sample index of its bit 26 peak.
  uint8_t full[12] = {0x55, 0x55, 0x60}, bits[96];
  encodeFrame(e, lastFrame.tz0, lastFrame.tz1, lastFrame.ls, lastFrame.lss, lastFrame.tzc,
              lastFrame.sk0, lastFrame.sk1, full + 3);
  for (int i = 0; i < 96; i++) bits[i] = (full[i / 8] >> (7 - (i % 8))) & 1;
  double tPeakUs = (double)((int64_t)e * 1000000LL - off) + kPeakFromStartUs + (cal + prop);
  double nPeak = (double)absIdx0 + (tPeakUs - (double)tBlockUs) * 6000.0 / 1e6;
  demod.expectFrame(nPeak, bits, e);
}

// The capture calls this when it lost samples.
void onCaptureReset(void *) {
  demod.reset();
}

// The capture task calls this with each block of 6 kHz samples.
// absIdx0 is the absolute index of the first sample.
void sink(const float *x, int n, uint64_t absIdx0, void *) {
  if (paused) { wasPaused = true; return; }
  if (wasPaused) { wasPaused = false; demod.reset(); }
  schedule(absIdx0);
  if (blank) {
    static const float silence[64] = {0};
    for (int done = 0; done < n; done += 64) demod.process(silence, (size_t)(n - done < 64 ? n - done : 64), absIdx0 + done);
    return;
  }
  demod.process(x, (size_t)n, absIdx0);
}

} // namespace

void begin() {
  // Load the locator and the calibration from the stored settings.
  bool haveCal = false, haveTau = false;
  int32_t oldTau = 0;
  char stored[7] = "";
  Preferences p;
  if (prefs::open(p)) {
    p.getString("loc", stored, sizeof(stored));
    haveCal = p.isKey("cal");
    cal = p.getInt("cal", 0);
    haveTau = p.isKey("tau");
    oldTau = p.getInt("tau", 0); // old key: the total delay as one number
    p.end();
  }
  if (locatorValid(stored)) strcpy(loc, stored);
  applyLocator();
  // If there is no calibration: take it from the old total delay, else the default. Store it.
  if (!haveCal) { cal = haveTau ? oldTau - prop : kDefaultCalUs; prefs::putInt("cal", cal); }
  demod.setFrameCallback(onFrame, nullptr);
  demod.setAidedCallback(onAided, nullptr);
  capture::begin(sink, onCaptureReset, nullptr);
}

// A new calibration moves the clock at once (discipline::shiftDelay), not over 30 minutes.
void setCalUs(int32_t us) {
  int32_t delta = us - cal;
  cal = us;
  prefs::putInt("cal", cal);
  if (delta) discipline::shiftDelay(delta);
}
int32_t calUs() { return cal; }
int32_t propUs() { return prop; }
float distanceKm() { return distKm; }
int32_t tauUs() { return cal + prop; }
void setTauUs(int32_t us) { setCalUs(us - prop); }
const char *locator() { return loc; }
void position(double &lat, double &lon) { parseLocator(loc, lat, lon); }

float locatorDistanceKm(const char *s) {
  double lat, lon;
  return parseLocator(s, lat, lon) ? (float)kmFromTx(lat, lon) : -1.0f;
}

// Stores the locator in upper case and calculates the propagation delay again.
bool setLocator(const char *s) {
  if (!locatorValid(s)) return false;
  for (int i = 0; i < 6; i++) loc[i] = (char)toupper(s[i]);
  loc[6] = 0;
  int32_t oldProp = prop;
  applyLocator();
  prefs::putString("loc", loc);
  if (prop != oldProp) discipline::shiftDelay(prop - oldProp); // the propagation delay changed
  return true;
}

void setPaused(bool on) { paused = on; }
void setBlank(bool on) { blank = on; }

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
  s.snrDb = demod.snrDb();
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
  // Count the frames used in the last 2 minutes. A perfect signal gives about 9.
  // The age of the newest frame limits the result.
  // Without this limit, a lost signal shows as good until the 2 minutes end.
  uint32_t now = millis();
  int n = 0;
  uint32_t youngest = UINT32_MAX;
  for (int i = 0; i < goodCount; i++) {
    uint32_t age = now - goodMs[i];
    if (age < 120000UL) n++;
    if (age < youngest) youngest = age;
  }
  int q = n >= 7 ? 5 : n >= 4 ? 4 : n >= 2 ? 3 : n >= 1 ? 2 : 0;
  if (q > 3 && youngest > 40000UL) q = 3;  // about three time frames did not arrive
  if (q > 2 && youngest > 75000UL) q = 2;
  if (q) return q;
  // No frames: show "carrier only" if the demodulator has a clean tone.
  return demod.tuned() && demod.coherence() > 0.5f ? 1 : 0;
}

const char *qualityName(int q) {
  static const char *const names[6] = {"no signal", "carrier only", "weak", "fair", "good", "excellent"};
  return names[q < 0 ? 0 : q > 5 ? 5 : q];
}

void history(uint8_t good[kHistoryBins], uint8_t bad[kHistoryBins]) {
  // This copy does not change the bins: the capture task owns them.
  // A read during a write can show one wrong pixel. That is acceptable.
  uint32_t now = millis() / (kHistoryBinS * 1000UL);
  uint32_t shift = now - binNo;
  for (int i = 0; i < kHistoryBins; i++) {
    uint32_t src = (uint32_t)i + shift;
    good[i] = src < (uint32_t)kHistoryBins ? bins[src].good : 0;
    bad[i] = src < (uint32_t)kHistoryBins ? bins[src].bad : 0;
  }
}

} // namespace eczas
