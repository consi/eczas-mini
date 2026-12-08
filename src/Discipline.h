// Clock discipline: this file turns the accepted e-Czas frames into a UTC timebase.
// The PPS, NMEA, NTP, BLE and display code read the time from here.
//
// - Two consecutive frames must agree before the clock is set. The UTC step between
//   them must match the esp_timer step. Thus one corrupted frame that passed
//   Reed-Solomon and CRC cannot set a wrong time (spec sec. 5.3).
// - Each later frame gives one measurement: the offset between UTC and esp_timer.
//   A straight-line fit over a maximum of 30 minutes of frames gives the offset and
//   the crystal drift.
// - A frame more than 20 ms off does not move the clock. The clock steps only when
//   the next frame confirms it.
// - A frame far outside the scatter of the fit is ignored. Three such frames in
//   sequence are accepted.
// - The drift (ppm: parts per million) predicts the PPS edges (PPS: one pulse each
//   second) between frames. It also keeps the time when no frames arrive (holdover).
//   NVS (flash storage) keeps the drift, thus a new lock starts with a good value.
#pragma once

#include <stdint.h>

namespace discipline {

// Searching: no frame yet. Provisional: one frame waits for a second frame.
// Locked: the clock is set.
enum class State : uint8_t { Searching, Provisional, Locked };

// Call this one time at start. It resets the state and reads the stored drift from NVS.
void begin();

// Give one received frame to the clock. epoch: UTC second of the frame start.
// espUs: esp_timer time of that instant in microseconds.
// The function returns true when the clock used the frame.
bool onFrame(uint32_t epoch, uint64_t espUs);

State state();
const char *stateName();

// UTC in microseconds = espUs + offsetAtUs(espUs). The result is valid only in the
// Locked state. It includes the drift since the last frame measurement.
int64_t offsetAtUs(uint64_t espUs);
// Crystal drift in ppm: the fitted value when Locked, the stored value before that.
double ppm();
// Set the crystal drift by hand, for example after a calibration against NTP.
// The value goes to NVS. The clock uses it until the fit gives a better value.
void setPpm(double ppm);
// The receiver delay changed by deltaUs (calibration or locator). A larger delay means that
// each frame started deltaUs earlier. The clock moves by deltaUs at once, and the stored
// frame measurements move with it before the next frame. Without this, the fit over
// 30 minutes of old frames would take that long to follow the new delay.
// Any task can call it.
void shiftDelay(int32_t deltaUs);
// Write a changed drift to flash. A flash write stops the two cores for some
// milliseconds. Thus the PPS task calls this immediately after an edge, not before one.
void service();
// Seconds since the last frame that the clock used or kept. UINT32_MAX: no such frame.
uint32_t lastFrameAgeS();

// Approximate one-sigma error of the clock against the received signal, in microseconds.
// It is the scatter of the recent frames plus the possible drift since the last fit.
// It does not include an error of the receiver-delay settings. -1: the clock is not Locked.
int32_t estErrorUs();

struct Stats {
  uint32_t steps;        // number of clock steps larger than 20 ms after lock
  int32_t lastErrUs;     // last measurement minus prediction, in microseconds
};
Stats stats();

} // namespace discipline
