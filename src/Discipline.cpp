#include "Discipline.h"
#include "Prefs.h"

#include <Arduino.h>
#include <esp_timer.h>
#include <sys/time.h>
#include <math.h>
#include <string.h>

namespace discipline {
namespace {

State st = State::Searching;

// Current mapping: utc_us = esp_us + off + ppm * (esp_us - esp) / 1e6.
// Written by the capture task, read by the PPS, NTP and UI tasks on both
// cores: always as one consistent set (64-bit values are not atomic here).
struct Map {
  int64_t off = 0;
  uint64_t esp = 0;
  double ppm = 0.0; // crystal error in ppm (us per second)
};
Map map;
portMUX_TYPE mapMux = portMUX_INITIALIZER_UNLOCKED;

Map mapGet() {
  portENTER_CRITICAL(&mapMux);
  Map m = map;
  portEXIT_CRITICAL(&mapMux);
  return m;
}

void mapSet(int64_t off, uint64_t esp, double ppm) {
  portENTER_CRITICAL(&mapMux);
  map.off = off;
  map.esp = esp;
  map.ppm = ppm;
  portEXIT_CRITICAL(&mapMux);
}

// crystal error remembered across power cycles: a fresh lock starts with it
// instead of 0, so holdover is good before the fit below has enough frames
double ppmStored = 0.0;
uint64_t ppmSavedAtUs = 0;
volatile bool ppmDirty = false; // written to flash by service(), away from the PPS edge

uint32_t lastFrameEpoch = 0;
uint64_t lastFrameEsp = 0;
bool haveLast = false;
volatile uint32_t lastFrameS = 0; // esp_timer seconds of the last frame, for other tasks

void noteFrame(uint32_t epoch, uint64_t espUs) {
  lastFrameEpoch = epoch;
  lastFrameEsp = espUs;
  lastFrameS = (uint32_t)(espUs / 1000000ULL);
  haveLast = true;
}

uint32_t steps = 0;
int32_t lastErrUs = 0;

// a frame that disagrees with the locked clock, waiting for confirmation
uint32_t outEpoch = 0;
uint64_t outEsp = 0;
bool haveOut = false;
int softRejects = 0; // frames in a row outside the scatter of the fit

double fitRmsUs = 1000.0; // scatter of the measurements around the fit
bool slopeFitted = false; // drift measured in this session (not only the stored one)

// Accepted frame measurements (esp time, utc - esp). One frame is good to about
// a millisecond, frames come seconds to minutes apart: offset and drift are
// taken from a straight-line fit over the recent history, never from one pair.
constexpr int kHist = 48;
constexpr uint64_t kHistSpanUs = 30ULL * 60ULL * 1000000ULL;
struct Meas { uint64_t esp; int64_t off; };
Meas hist[kHist];
int histN = 0;

void histPush(uint64_t esp, int64_t off) {
  int keep = 0;
  for (int i = 0; i < histN; i++) // drop what is too old to describe the crystal now
    if (esp - hist[i].esp <= kHistSpanUs) hist[keep++] = hist[i];
  histN = keep;
  if (histN == kHist) { memmove(hist, hist + 1, sizeof(Meas) * (kHist - 1)); histN--; }
  hist[histN++] = Meas{esp, off};
}

// Fit over the history, evaluated at the newest measurement.
void refit() {
  const Meas &ref = hist[histN - 1];
  double spanS = (double)(ref.esp - hist[0].esp) / 1e6;
  if (histN >= 4 && spanS >= 120.0) {
    // least squares, x = seconds before the newest frame, y = offset difference
    double sx = 0, sy = 0, sxx = 0, sxy = 0;
    for (int i = 0; i < histN; i++) {
      double x = -(double)(ref.esp - hist[i].esp) / 1e6;
      double y = (double)(hist[i].off - ref.off);
      sx += x; sy += y; sxx += x * x; sxy += x * y;
    }
    double den = histN * sxx - sx * sx;
    if (den > 1e-6) {
      double slope = (histN * sxy - sx * sy) / den;
      double icpt = (sy - slope * sx) / histN;
      if (slope > 200.0) slope = 200.0;
      if (slope < -200.0) slope = -200.0;
      mapSet(ref.off + (int64_t)llround(icpt), ref.esp, slope);
      slopeFitted = true;
      double ss = 0;
      for (int i = 0; i < histN; i++) {
        double x = -(double)(ref.esp - hist[i].esp) / 1e6;
        double r = (double)(hist[i].off - ref.off) - (icpt + slope * x);
        ss += r * r;
      }
      fitRmsUs = sqrt(ss / (histN - 2));
      // remember a well-founded estimate (10 min of frames), at most every 30 min
      if (spanS >= 600.0 && fabs(slope - ppmStored) > 0.3 &&
          (ppmSavedAtUs == 0 || ref.esp - ppmSavedAtUs > kHistSpanUs)) {
        ppmStored = slope;
        ppmSavedAtUs = ref.esp;
        ppmDirty = true;
      }
      return;
    }
  }
  // too little history for a slope: keep the drift, average the offset
  int n = histN < 8 ? histN : 8;
  double ppm = mapGet().ppm;
  double acc = 0;
  for (int i = histN - n; i < histN; i++)
    acc += (double)(hist[i].off - ref.off) + ppm * (double)(ref.esp - hist[i].esp) / 1e6;
  mapSet(ref.off + (int64_t)llround(acc / n), ref.esp, ppm);
  fitRmsUs = 1000.0;
}

void setSystemClock(uint64_t utcUs) {
  struct timeval tv;
  tv.tv_sec = (time_t)(utcUs / 1000000ULL);
  tv.tv_usec = (suseconds_t)(utcUs % 1000000ULL);
  settimeofday(&tv, NULL);
}

} // namespace

int64_t offsetAtUs(uint64_t espUs) {
  Map m = mapGet();
  return m.off + (int64_t)(m.ppm * (double)((int64_t)(espUs - m.esp)) / 1e6);
}

void begin() {
  st = State::Searching;
  haveLast = false;
  histN = 0;
  Preferences p;
  if (prefs::open(p)) {
    float v = p.getFloat("ppm", 0.0f);
    if (v > -200.0f && v < 200.0f) ppmStored = v;
    p.end();
  }
}

bool onFrame(uint32_t epoch, uint64_t espUs) {
  int64_t off = (int64_t)((uint64_t)epoch * 1000000ULL) - (int64_t)espUs;

  if (st != State::Locked) {
    if (haveLast) {
      // two-frame consistency: S progression must match esp_timer elapsed time
      int64_t dUtc = ((int64_t)epoch - (int64_t)lastFrameEpoch) * 1000000LL;
      int64_t dEsp = (int64_t)(espUs - lastFrameEsp);
      int64_t diff = dUtc - dEsp;
      if (dUtc > 0 && dUtc <= 3600LL * 1000000LL && diff > -50000 && diff < 50000) {
        mapSet(0, espUs, ppmStored);
        histN = 0;
        histPush(lastFrameEsp, (int64_t)lastFrameEpoch * 1000000LL - (int64_t)lastFrameEsp);
        histPush(espUs, off);
        refit();
        st = State::Locked;
        uint64_t now = (uint64_t)esp_timer_get_time();
        setSystemClock((uint64_t)((int64_t)now + offsetAtUs(now)));
        noteFrame(epoch, espUs);
        return true;
      }
    }
    noteFrame(epoch, espUs);
    st = State::Provisional;
    return false;
  }

  // Locked: compare the measurement with the prediction
  int64_t err = off - offsetAtUs(espUs);

  if (err > 20000 || err < -20000) {
    // Far off: a corrupted frame, or the clock really is wrong (long holdover,
    // leap second). Step only when a second frame tells the same story.
    bool confirmed = false;
    if (haveOut) {
      int64_t dUtc = ((int64_t)epoch - (int64_t)outEpoch) * 1000000LL;
      int64_t diff = dUtc - (int64_t)(espUs - outEsp);
      confirmed = dUtc > 0 && dUtc <= 3600LL * 1000000LL && diff > -20000 && diff < 20000;
    }
    outEpoch = epoch;
    outEsp = espUs;
    haveOut = true;
    if (!confirmed) return false;
    haveOut = false;
    histN = 0;
    histPush(espUs, off);
    mapSet(off, espUs, mapGet().ppm);
    fitRmsUs = 1000.0;
    steps++;
  } else {
    haveOut = false;
    // Well outside the scatter of the fit (6 sigma, at least 3 ms): most likely
    // a mistimed frame. Leave it out, unless three in a row say the same.
    if (histN >= 6) {
      double gate = 6.0 * fitRmsUs;
      if (gate < 3000.0) gate = 3000.0;
      if (fabs((double)err) > gate && ++softRejects < 3) return false;
    }
    softRejects = 0;
    histPush(espUs, off);
    refit();
  }
  lastErrUs = (int32_t)err;
  noteFrame(epoch, espUs);

  // keep the system clock (time(), file times) on the same timebase
  uint64_t nowEsp = (uint64_t)esp_timer_get_time();
  int64_t want = (int64_t)nowEsp + offsetAtUs(nowEsp);
  struct timeval tv;
  gettimeofday(&tv, NULL);
  int64_t sysErr = want - ((int64_t)tv.tv_sec * 1000000LL + tv.tv_usec);
  if (sysErr > 30000 || sysErr < -30000) {
    setSystemClock((uint64_t)want);
  } else if (sysErr > 500 || sysErr < -500) {
    struct timeval delta;
    delta.tv_sec = (time_t)(sysErr / 1000000);
    delta.tv_usec = (suseconds_t)(sysErr % 1000000);
    adjtime(&delta, NULL);
  }
  return true;
}

State state() { return st; }

const char *stateName() {
  switch (st) {
    case State::Searching: return "SEARCHING";
    case State::Provisional: return "PROVISIONAL";
    case State::Locked: return "LOCKED";
  }
  return "?";
}

void setPpm(double v) {
  if (v > 200.0) v = 200.0;
  if (v < -200.0) v = -200.0;
  ppmStored = v;
  ppmDirty = true;
  if (st == State::Locked) { // re-anchor at now so the clock does not jump
    uint64_t now = (uint64_t)esp_timer_get_time();
    mapSet(offsetAtUs(now), now, v);
    ppmSavedAtUs = now;
  }
}
double ppm() { return st == State::Locked ? mapGet().ppm : ppmStored; }

void service() {
  if (!ppmDirty) return;
  ppmDirty = false;
  prefs::putFloat("ppm", (float)ppmStored);
}

uint32_t lastFrameAgeS() {
  if (!haveLast) return UINT32_MAX;
  return (uint32_t)(esp_timer_get_time() / 1000000ULL) - lastFrameS;
}

int32_t estErrorUs() {
  if (st != State::Locked) return -1;
  int n = histN < 16 ? histN : 16;
  double base = fitRmsUs / sqrt((double)(n < 1 ? 1 : n));
  if (base < 100.0) base = 100.0;
  // how well the drift is known: fitted now, remembered from before, or not at all
  double ppmUnc = slopeFitted ? 0.3 : ppmStored != 0.0 ? 1.5 : 10.0;
  double ageS = (double)((uint64_t)esp_timer_get_time() - mapGet().esp) / 1e6;
  double e = base + ageS * ppmUnc;
  return e > 2e9 ? 2000000000 : (int32_t)e;
}

Stats stats() {
  Stats s;
  s.steps = steps;
  s.lastErrUs = lastErrUs;
  return s;
}

} // namespace discipline
