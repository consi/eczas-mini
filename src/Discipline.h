// Clock discipline: turns accepted e-Czas frames into a UTC timebase.
//
// - The clock is set only after two consecutive frames agree (S progression
//   matches the esp_timer elapsed time), so a single corrupted frame that
//   passed RS+CRC cannot set a wrong time (spec sec. 5.3).
// - Afterwards each frame yields a measured (esp_timer, UTC) offset. Offset and
//   crystal drift come from a straight-line fit over up to 30 minutes of
//   frames. A frame more than 20 ms off is not believed on its own: the clock
//   steps only when the next frame confirms it (a corrupted frame slips through
//   RS and CRC now and then, and must not move a locked clock). A frame far
//   outside the scatter of the fit is left out unless three in a row agree.
// - The drift (ppm) predicts PPS edges between frames and through holdover. It
//   is stored in NVS, so a fresh lock after power-on starts with a good value.
#pragma once

#include <stdint.h>

namespace discipline {

enum class State : uint8_t { Searching, Provisional, Locked };

void begin();

// epoch: UTC second of the frame start; espUs: esp_timer timestamp of that instant.
// Returns true when the frame was used for the clock.
bool onFrame(uint32_t epoch, uint64_t espUs);

State state();
const char *stateName();

// utc_us = espUs + offsetAtUs(espUs), valid when not Searching. Includes the ppm
// extrapolation from the last frame measurement.
int64_t offsetAtUs(uint64_t espUs);
double ppm();
// Set the crystal error by hand (calibration against NTP): stored in NVS and
// used from now on until the frame history gives a better estimate.
void setPpm(double ppm);
// Deferred flash write of the drift. A flash write stalls both cores for
// milliseconds: the PPS task calls this right after an edge, never before one.
void service();
uint32_t lastFrameAgeS(); // seconds since the last accepted frame, UINT32_MAX if none

// Rough one-sigma error of the clock against the received signal, microseconds:
// scatter of the recent frames plus what the crystal may have drifted since the
// last one. Does not include an error of the receiver-delay settings. -1 = no time.
int32_t estErrorUs();

struct Stats {
  uint32_t steps;        // clock steps > 20 ms after lock
  int32_t lastErrUs;     // last measured offset error
};
Stats stats();

} // namespace discipline
