// WiFi station manager: credentials and IP settings in NVS, auto-reconnect with
// backoff, blocking scan for the UI.
#pragma once

#include <stdint.h>

namespace wifimgr {

enum class State : uint8_t { Off, Connecting, Connected, Failed };

void begin();                 // loads credentials, connects if present
void tick();                  // reconnect logic; call from the UI loop
void setCredentials(const char *ssid, const char *psk); // saves and reconnects
void forget();                // clears credentials, disconnects
bool hasCredentials();

State state();
const char *ssid();
int rssi();

// IPv4 settings. Addresses are packed a.b.c.d -> (a<<24)|(b<<16)|(c<<8)|d.
struct IpConfig {
  bool dhcp;
  uint32_t ip, mask, gw, dns; // used when !dhcp
};
// Modem power save. Off (default) keeps latency low, which the NTP server
// needs: with it on, the access point holds packets for up to several hundred
// milliseconds. On saves battery when the radio is used as a clock only.
bool powerSave();
void setPowerSave(bool on); // saves and applies

IpConfig ipConfig();
void setIpConfig(const IpConfig &c); // saves and reconnects
// Addresses currently in use (from DHCP or static), 0 when not connected.
uint32_t curIp();
uint32_t curMask();
uint32_t curGw();
uint32_t curDns();

struct ScanResult {
  char ssid[33];
  int rssi;
  bool open;
};
// Blocking scan (~2 s): strongest first, one entry per SSID. Returns the count.
int scan(ScanResult *out, int max);

} // namespace wifimgr
