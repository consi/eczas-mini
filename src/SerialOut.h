// Serial time output: NMEA 0183 ($GNRMC + $GNZDA) on the USB CDC port, plus a PPS
// pulse on the DCD modem-status bit (CDC ACM SERIAL_STATE notification, which the
// Linux cdc-acm driver exposes as TIOCM_CD; gpsd/chrony can poll it).
//
// Precision design:
// - edges are computed from the esp_timer <-> UTC mapping with ppm extrapolation,
//   never from task wake-up times;
// - the NMEA sentence is pre-built before the edge, so nothing but the DCD
//   toggle and the write happens at the edge;
// - host commands and flash writes are served only in the first 750 ms after
//   an edge;
// - the final ~2 ms before the edge are a spin on esp_timer (us precision);
// - the DCD rising edge marks the UTC second; the NMEA text for that second
//   follows immediately (GPS convention);
// - the sentences say "valid" (A) only while the estimated clock error is
//   under 100 ms; in a long holdover they say V, as a GPS without a fix.
#pragma once

#include <stdint.h>

namespace serialout {

void begin();

struct Stats {
  uint32_t pps;         // PPS pulses emitted
  int64_t lastEdgeErrUs; // scheduling error of the last edge (esp side)
};
Stats stats();

} // namespace serialout
