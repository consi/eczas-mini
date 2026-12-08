// Clock discipline: this file sets the clock from e-Czas frames and measures the crystal drift.
// Discipline.h describes the rules.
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

// The current map from esp_timer time to UTC, in microseconds (us):
// utc_us = esp_us + off + ppm * (esp_us - esp) / 1e6.
// Tasks on the two cores use it. A 64-bit value is not atomic on this processor.
// Thus mapGet() and mapSet() copy all three values in one critical section.
struct Map {
  int64_t off = 0; // UTC minus esp_timer at the time esp, in us
  uint64_t esp = 0; // esp_timer time at which off is valid, in us
  double ppm = 0.0; // crystal drift in ppm (us in each second)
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

// The crystal drift that flash keeps while the power is off. A new lock starts with it,
// not with 0. Thus holdover is good before the fit has sufficient frames.
double ppmStored = 0.0;
uint64_t ppmSavedAtUs = 0; // esp_timer time of the last change of ppmStored, 0 = none
volatile bool ppmDirty = false; // service() must write ppmStored to flash

// The last frame that the clock used or kept: its UTC second and its esp_timer time.
uint32_t lastFrameEpoch = 0;
uint64_t lastFrameEsp = 0;
bool haveLast = false;
volatile uint32_t lastFrameS = 0; // esp_timer time of that frame in seconds, for other tasks

void noteFrame(uint32_t epoch, uint64_t espUs) {
  lastFrameEpoch = epoch;
  lastFrameEsp = espUs;
  lastFrameS = (uint32_t)(espUs / 1000000ULL);
  haveLast = true;
}

uint32_t steps = 0;
int32_t lastErrUs = 0;

// A frame that disagrees with the locked clock. It waits for a second frame to confirm it.
uint32_t outEpoch = 0;
uint64_t outEsp = 0;
bool haveOut = false;
int softRejects = 0; // number of frames in sequence outside the scatter of the fit

double fitRmsUs = 1000.0; // scatter (RMS) of the measurements around the fit, in us
bool slopeFitted = false; // true: a fit measured the drift after power-on

// The history of accepted measurements: esp_timer time and UTC minus esp_timer.
// One frame is accurate to approximately 1 ms. Frames arrive seconds to minutes apart.
// Thus a straight-line fit over the history gives the offset and the drift.
// The history holds a maximum of 48 measurements from the last 30 minutes.
constexpr int kHist = 48;
constexpr uint64_t kHistSpanUs = 30ULL * 60ULL * 1000000ULL;
struct Meas { uint64_t esp; int64_t off; };
Meas hist[kHist];
int histN = 0;

// Add one measurement to the history. Remove the measurements that are too old.
void histPush(uint64_t esp, int64_t off) {
  int keep = 0;
  for (int i = 0; i < histN; i++) // an old measurement does not describe the crystal now
    if (esp - hist[i].esp <= kHistSpanUs) hist[keep++] = hist[i];
  histN = keep;
  if (histN == kHist) { memmove(hist, hist + 1, sizeof(Meas) * (kHist - 1)); histN--; }
  hist[histN++] = Meas{esp, off};
}

// Calculate the map again from the history. The newest measurement is the reference point.
// The history must contain at least one measurement.
void refit() {
  const Meas &ref = hist[histN - 1];
  double spanS = (double)(ref.esp - hist[0].esp) / 1e6;
  if (histN >= 4 && spanS >= 120.0) {
    // Least-squares line. It needs 4 measurements across 120 s or more.
    // x = seconds before the newest frame (negative), y = offset minus newest offset.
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
      // The slope is the drift in ppm. Limit it to +/-200 ppm.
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
      // Store the drift when the fit covers 10 minutes and differs from the stored value
      // by more than 0.3 ppm. Do this one time in 30 minutes at most.
      if (spanS >= 600.0 && fabs(slope - ppmStored) > 0.3 &&
          (ppmSavedAtUs == 0 || ref.esp - ppmSavedAtUs > kHistSpanUs)) {
        ppmStored = slope;
        ppmSavedAtUs = ref.esp;
        ppmDirty = true;
      }
      return;
    }
  }
  // The history is too short for a slope. Keep the drift.
  // Average the offset of the last 8 measurements, each moved to the newest time.
  int n = histN < 8 ? histN : 8;
  double ppm = mapGet().ppm;
  double acc = 0;
  for (int i = histN - n; i < histN; i++)
    acc += (double)(hist[i].off - ref.off) + ppm * (double)(ref.esp - hist[i].esp) / 1e6;
  mapSet(ref.off + (int64_t)llround(acc / n), ref.esp, ppm);
  fitRmsUs = 1000.0;
}

// Set the system clock (time(), gettimeofday()) to this UTC time in microseconds.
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

namespace {

// A change of the receiver delay that the frame task did not apply to its data yet.
portMUX_TYPE shiftMux = portMUX_INITIALIZER_UNLOCKED;
int64_t pendingShiftUs = 0;

// Apply a pending delay change to the stored frames (frame task only, before a new frame).
// Each frame started deltaUs earlier: its esp_timer time is smaller and UTC - esp is larger.
void applyShift() {
  portENTER_CRITICAL(&shiftMux);
  int64_t d = pendingShiftUs;
  pendingShiftUs = 0;
  portEXIT_CRITICAL(&shiftMux);
  if (d == 0) return;
  for (int i = 0; i < histN; i++) { hist[i].esp -= d; hist[i].off += d; }
  lastFrameEsp -= d;
  outEsp -= d;
}

} // namespace

void shiftDelay(int32_t deltaUs) {
  portENTER_CRITICAL(&mapMux);
  map.off += deltaUs; // the clock moves now; the frame task moves the history before its next frame
  portEXIT_CRITICAL(&mapMux);
  portENTER_CRITICAL(&shiftMux);
  pendingShiftUs += deltaUs;
  portEXIT_CRITICAL(&shiftMux);
}

bool onFrame(uint32_t epoch, uint64_t espUs) {
  applyShift();
  // The measurement: UTC of the frame start minus its esp_timer time.
  int64_t off = (int64_t)((uint64_t)epoch * 1000000ULL) - (int64_t)espUs;

  if (st != State::Locked) {
    if (haveLast) {
      // Not locked: compare this frame with the last frame. The UTC step must match the
      // esp_timer step within 50 ms. The frames must be 1 hour apart or less.
      int64_t dUtc = ((int64_t)epoch - (int64_t)lastFrameEpoch) * 1000000LL;
      int64_t dEsp = (int64_t)(espUs - lastFrameEsp);
      int64_t diff = dUtc - dEsp;
      if (dUtc > 0 && dUtc <= 3600LL * 1000000LL && diff > -50000 && diff < 50000) {
        // The frames agree: fill the history with the two frames, lock and set the system clock.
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

  // Locked: compare the measurement with the prediction of the map.
  int64_t err = off - offsetAtUs(espUs);

  if (err > 20000 || err < -20000) {
    // More than 20 ms off. The frame is corrupted, or the clock is wrong (long holdover,
    // leap second). Step the clock only when the next frame agrees with this frame.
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
    // Confirmed: step the clock. Start a new history, keep the drift.
    haveOut = false;
    histN = 0;
    histPush(espUs, off);
    mapSet(off, espUs, mapGet().ppm);
    fitRmsUs = 1000.0;
    steps++;
  } else {
    haveOut = false;
    // The gate is 6 times the scatter of the fit, and 3 ms at least. A frame outside
    // the gate probably has a wrong time. Ignore it. Accept the third such frame in sequence.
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

  // Keep the system clock (time(), file times) on the same timebase.
  // Error above 30 ms: set the clock. Error above 0.5 ms: adjtime() corrects it slowly.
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
  if (st == State::Locked) { // move the map reference to now, thus the clock does not jump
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
  // The scatter of the fit, divided by the square root of the frame count (16 maximum).
  // The minimum is 100 us.
  int n = histN < 16 ? histN : 16;
  double base = fitRmsUs / sqrt((double)(n < 1 ? 1 : n));
  if (base < 100.0) base = 100.0;
  // The drift uncertainty in ppm: 0.3 after a fit, 1.5 with a stored value, 10 with no value.
  // Multiply it by the age of the map in seconds.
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
