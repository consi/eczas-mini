// WiFi station manager. It connects the ats-mini to an access point and connects again after a loss.
// It keeps the credentials and the IP settings in NVS (flash storage for settings).
// IPv4 and IPv6 have separate switches. The station is connected when one of them has an address.
#pragma once

#include <stdint.h>

namespace wifimgr {

// Failed: the link is lost or the attempt did not succeed. tick() tries again.
enum class State : uint8_t { Off, Connecting, Connected, Failed };

void begin();                 // Loads the settings. The WiFi radio stays off until start().
void start();                 // Sets the WiFi radio on. Connects if credentials are present.
void stop();                  // Disconnects and sets the WiFi radio off.
void tick();                  // Connects again after a failure. Call this from the UI loop.
void setCredentials(const char *ssid, const char *psk); // Saves the credentials and connects again.
void forget();                // Erases the credentials and disconnects.
bool hasCredentials();

State state();
const char *ssid();           // SSID: the network name.
int rssi();                   // RSSI: signal strength in dBm. 0 when not connected.

// IPv4 settings. Each address is one 32-bit number: a.b.c.d -> (a<<24)|(b<<16)|(c<<8)|d.
struct IpConfig {
  bool on;                    // false: the interface has no IPv4.
  bool dhcp;                  // true: a DHCP server gives the addresses.
  uint32_t ip, mask, gw, dns; // The firmware uses these when dhcp is false.
};

// IPv6 settings. Off: the interface has no IPv6.
// Auto: the addresses come from router advertisements (SLAAC).
// Static: the interface uses the one address given here, with a /64 prefix.
// In Static mode the default router still comes from the advertisements. The IP stack has no other way.
// Auto and Static also have a link-local address (valid on the local network only).
enum class V6Mode : uint8_t { Off, Auto, Static };
struct Ip6Config {
  V6Mode mode;
  uint8_t addr[16];           // The firmware uses this in Static mode.
};
Ip6Config ip6Config();
void setIp6Config(const Ip6Config &c); // Saves the settings and connects again.
// These functions copy an IPv6 address in use. They return false when there is no such address.
bool curIp6Global(uint8_t out[16]);
bool curIp6Local(uint8_t out[16]);
// Returns the interface number for link-local destinations (sin6_scope_id). 0 when the link is down.
int ifIndex();
// Modem power save. Off is the default and keeps the delay low. The NTP server needs a low delay.
// With power save on, the access point holds packets for up to some hundreds of milliseconds.
// Set it on to save battery when the ats-mini is a clock only.
bool powerSave();
void setPowerSave(bool on); // Saves the setting and applies it.

IpConfig ipConfig();
void setIpConfig(const IpConfig &c); // Saves the settings and connects again.
// IPv4 addresses in use, from DHCP or from the static settings. 0 when not connected or IPv4 is off.
uint32_t curIp();
uint32_t curMask();
uint32_t curGw();
uint32_t curDns();

struct ScanResult {
  char ssid[33];              // 32 characters and the end zero.
  int rssi;
  bool open;                  // true: the network has no password.
};
// Finds the networks near the ats-mini. The call blocks for about 2 s.
// The list has the strongest network first and one entry for each SSID.
// Returns the number of entries. Returns 0 when the WiFi radio is off.
int scan(ScanResult *out, int max);

} // namespace wifimgr
