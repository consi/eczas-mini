// Small NTP server (RFC 4330) on UDP port 123, for IPv4 and IPv6.
// NTP: a network protocol that gives the time.
// It gives the time of the clock that the e-Czas signal controls. The serial output has priority over it.
// A good clock is stratum 1 (a primary time source). A bad clock is stratum 16 with LI=3: clients ignore it.
//
// The server has three modes. Each mode has its own switch:
//   unicast    The server answers the request of each client. Most clients use this mode.
//   broadcast  The server sends the time to the IPv4 broadcast address of the subnet.
//   multicast  The server sends the time to the NTP groups 224.0.1.1 and ff02::101.
// Broadcast and multicast packets go out each `intervalS` seconds, and only while the clock is good.
#pragma once

#include <stdint.h>

namespace ntpserver {

// Loads the saved configuration and starts the server task. Call this one time at start.
void begin();

struct Config {
  bool unicast, broadcast, multicast;
  uint8_t intervalS; // seconds between broadcast/multicast packets: 16, 32 or 64
};
Config config();
void setConfig(const Config &c); // also saves the configuration to flash

struct Stats {
  uint32_t requests; // valid client requests received
  uint32_t served;   // unicast answers sent
  uint32_t sent;     // broadcast and multicast packets sent
};
Stats stats();

} // namespace ntpserver
