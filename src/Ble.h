// Bluetooth LE (BLE) Current Time Service (0x1805). The ats-mini has two roles:
//
//   time server   The ats-mini offers the service. Phones and watches connect and read the time.
//                 The ats-mini also sends a notification to them when the clock gets its time.
//   clock setter  The ats-mini scans for nearby devices that offer the service themselves.
//                 These are clocks. It connects to each clock and writes the time.
//                 It does this again each `intervalMin` minutes. One such pass is a "round".
//
// The time is the local time of the selected time zone, as the service defines it.
// The time is valid only while the clock is locked to the e-Czas signal.
#pragma once

#include <stdint.h>

namespace ble {

struct Config {
  bool server, setter;  // the two roles: time server, clock setter
  uint16_t intervalMin; // minutes between rounds of the clock setter
};

void begin();                    // Loads the settings. Bluetooth stays off until start().
void start();
void stop();                     // Returns immediately. The stack stops in the background.
Config config();
void setConfig(const Config &c); // Saves the settings and starts the stack again with them.

void setNow();                   // Starts a round of the clock setter now.

// Off: Bluetooth is off. Starting: the stack starts or stops. NoTime: the clock is not locked.
// Idle: the clock is locked. Scanning and Setting: the two steps of a round.
enum class Phase : uint8_t { Off, Starting, NoTime, Idle, Scanning, Setting };
struct Status {
  Phase phase;
  uint8_t clients;     // devices connected to the time server
  uint8_t found, set;  // last round: clocks found, clocks set
  uint32_t roundAgeS;  // seconds since the last round ended. UINT32_MAX = no round yet.
};
Status status();

struct Device {
  char name[24];       // the name of the clock, or its address if it has no name
  bool ok;             // true if the ats-mini wrote the time to the clock
};
constexpr int kMaxDevices = 8;        // a round handles at most this number of clocks
int devices(Device out[kMaxDevices]); // Copies the clocks of the last round. Returns the count.

} // namespace ble
