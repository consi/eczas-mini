// Time output on the USB serial port. It sends NMEA 0183 sentences ($GNRMC, $GNGGA and $GNZDA).
// It also sends PPS (one pulse each second) on DCD, a modem status bit.
// Linux shows DCD as TIOCM_CD. gpsd and chrony can read it.
//
// How the output keeps its precision:
// - The task calculates each edge from the esp_timer to UTC mapping, with the ppm correction.
//   It does not use the wake-up time of the task.
// - The task builds the NMEA text before the edge. At the edge it only sets DCD.
// - The task serves host commands and flash writes only in the first 750 ms after an edge.
// - For the last 1.5 ms before the edge, the task polls esp_timer in a loop (1 us steps).
// - The rising edge of DCD marks the UTC second. The NMEA text for that second follows 50 ms later
//   (GPS rule: the text comes after its pulse; gpsd needs this order).
// - The sentences say "valid" (A) only while the estimated clock error is less than 100 ms.
//   If not, they say V, as a GPS without a fix does.
#pragma once

#include <stdint.h>

namespace serialout {

// Start the output task. Call this one time at start.
void begin();

struct Stats {
  uint32_t pps;         // number of PPS pulses sent
  int64_t lastEdgeErrUs; // delay of the last edge after its planned esp_timer time
};
Stats stats();

} // namespace serialout
