// Minimal NTP server (RFC 4330), UDP port 123. Serves the e-Czas-disciplined
// system clock: stratum 1 when locked, stratum 16 / LI=alarm when not (clients
// ignore unsynchronized servers). Secondary to the serial output by design.
#pragma once

#include <stdint.h>

namespace ntpserver {

void begin();

struct Stats {
  uint32_t requests;
  uint32_t served;
};
Stats stats();

} // namespace ntpserver
