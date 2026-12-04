// WiFi station manager: connection, automatic retry, IP settings in NVS, and network scan.
// NVS: flash storage for settings. The public functions have their descriptions in WifiMgr.h.
#include "WifiMgr.h"
#include "Prefs.h"

#include <Arduino.h>
#include <WiFi.h>
#include <esp_netif.h>
#include <esp_netif_net_stack.h>
#include <lwip/netif.h>
#include <string.h>

namespace wifimgr {
namespace {

State st = State::Off;
char ssidBuf[33] = {0};          // Network name. An empty name means no credentials.
char pskBuf[65] = {0};           // Password. An empty password means an open network.
uint32_t lastAttempt = 0;        // Time of the last connection attempt, from millis().
uint32_t backoffMs = 5000;       // Wait time before the next attempt, in ms.
bool psave = false;              // Modem power save.
bool running = false;            // true between start() and stop(): the WiFi radio is on.
bool associated = false;         // true while the station has a link to an access point.
// Default IPv4 settings: DHCP on. Static values: 192.168.1.50/24, gateway and DNS 192.168.1.1.
IpConfig cfg = {true, true, 0xC0A80132u, 0xFFFFFF00u, 0xC0A80101u, 0xC0A80101u};
Ip6Config cfg6 = {V6Mode::Off, {0}};

// Conversion between the packed 32-bit address and the Arduino IPAddress type.
IPAddress toAddr(uint32_t v) { return IPAddress((uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v); }
uint32_t fromAddr(const IPAddress &a) { return ((uint32_t)a[0] << 24) | ((uint32_t)a[1] << 16) | ((uint32_t)a[2] << 8) | a[3]; }

// Copies all IPv6 addresses of the station interface. Returns the count, 0 when there is no link.
int allIp6(esp_ip6_addr_t out[LWIP_IPV6_NUM_ADDRESSES]) {
  esp_netif_t *nif = WiFi.STA.netif();
  return nif && associated ? esp_netif_get_all_ip6(nif, out) : 0;
}

// Follows the WiFi driver events and updates the state.
void onEvent(WiFiEvent_t event) {
  if (!running) return;
  if (event == ARDUINO_EVENT_WIFI_STA_CONNECTED) {
    // The link to the access point is up. Apply the IPv6 settings to the interface.
    associated = true;
    esp_netif_t *nif = WiFi.STA.netif();
    if (nif) {
      // Take addresses from router advertisements (SLAAC) in Auto mode only.
      struct netif *lw = (struct netif *)esp_netif_get_netif_impl(nif);
      if (lw) netif_set_ip6_autoconfig_enabled(lw, cfg6.mode == V6Mode::Auto);
      // In Static mode, add the configured address unless it is all zeros.
      bool zero = true;
      for (int i = 0; i < 16; i++) if (cfg6.addr[i]) zero = false;
      if (cfg6.mode == V6Mode::Static && !zero) {
        esp_ip6_addr_t a = {};
        memcpy(a.addr, cfg6.addr, 16);
        esp_netif_add_ip6_address(nif, a, true);
      }
    }
  } else if ((event == ARDUINO_EVENT_WIFI_STA_GOT_IP && cfg.on) || (event == ARDUINO_EVENT_WIFI_STA_GOT_IP6 && cfg6.mode != V6Mode::Off)) {
    // An address of an enabled IP version arrived. Reset the wait time to 5 s.
    st = State::Connected;
    backoffMs = 5000;
  } else if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
    associated = false;
    if (st == State::Connected || st == State::Connecting) st = State::Failed;
  }
}

// Starts one connection attempt with the saved credentials and IP settings.
void connect() {
  if (!ssidBuf[0]) { st = State::Off; return; }
  st = State::Connecting;
  lastAttempt = millis();
  WiFi.disconnect(false);
  associated = false;
  WiFi.enableIPv6(cfg6.mode != V6Mode::Off);
  // All-zero addresses select DHCP. Other values set the static IPv4 addresses.
  if (!cfg.on || cfg.dhcp) WiFi.config(IPAddress(0, 0, 0, 0), IPAddress(0, 0, 0, 0), IPAddress(0, 0, 0, 0));
  else WiFi.config(toAddr(cfg.ip), toAddr(cfg.gw), toAddr(cfg.mask), toAddr(cfg.dns));
  // IPv4 off: stop the DHCP client. The interface then has no IPv4 address and does not ask for one.
  if (!cfg.on && WiFi.STA.netif()) esp_netif_dhcpc_stop(WiFi.STA.netif());
  if (pskBuf[0]) WiFi.begin(ssidBuf, pskBuf);
  else WiFi.begin(ssidBuf);
  WiFi.setSleep(psave);
}

} // namespace

void begin() {
  // Read the saved settings. A missing key keeps the default value.
  Preferences p;
  if (prefs::open(p)) {
    p.getString("ssid", ssidBuf, sizeof(ssidBuf));
    p.getString("psk", pskBuf, sizeof(pskBuf));
    psave = p.getBool("psave", false);
    cfg.dhcp = p.getBool("dhcp", true);
    cfg.ip = p.getUInt("ip", cfg.ip);
    cfg.mask = p.getUInt("mask", cfg.mask);
    cfg.gw = p.getUInt("gw", cfg.gw);
    cfg.dns = p.getUInt("dns", cfg.dns);
    cfg.on = p.getBool("v4", true);
    int m = p.getInt("v6", 0);
    cfg6.mode = m == 1 ? V6Mode::Auto : m == 2 ? V6Mode::Static : V6Mode::Off;
    if (p.getBytesLength("v6addr") == 16) p.getBytes("v6addr", cfg6.addr, 16);
    p.end();
  }
  if (!cfg.on && cfg6.mode == V6Mode::Off) cfg.on = true; // IPv4 and IPv6 cannot both be off.
  WiFi.onEvent(onEvent);
}

void start() {
  if (running) return;
  running = true;
  WiFi.mode(WIFI_STA);
  WiFi.setHostname("eczas-mini");
  backoffMs = 5000;
  if (ssidBuf[0]) connect();
}

void stop() {
  if (!running) return;
  running = false;
  associated = false;
  st = State::Off;
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
}

void setCredentials(const char *ssid, const char *psk) {
  memset(ssidBuf, 0, sizeof(ssidBuf));
  memset(pskBuf, 0, sizeof(pskBuf));
  strncpy(ssidBuf, ssid, sizeof(ssidBuf) - 1);
  strncpy(pskBuf, psk, sizeof(pskBuf) - 1);
  backoffMs = 5000;
  Preferences p;
  if (prefs::open(p, false)) {
    p.putString("ssid", ssidBuf);
    p.putString("psk", pskBuf);
    p.end();
  }
  if (running) connect();
}

void forget() {
  ssidBuf[0] = 0;
  pskBuf[0] = 0;
  Preferences p;
  if (prefs::open(p, false)) {
    p.remove("ssid");
    p.remove("psk");
    p.end();
  }
  if (running) WiFi.disconnect(false);
  associated = false;
  st = State::Off;
}

bool hasCredentials() { return ssidBuf[0] != 0; }
State state() { return st; }
const char *ssid() { return ssidBuf; }
int rssi() { return st == State::Connected ? WiFi.RSSI() : 0; }

bool powerSave() { return psave; }

void setPowerSave(bool on) {
  psave = on;
  prefs::putBool("psave", on);
  if (running) WiFi.setSleep(psave);
}

IpConfig ipConfig() { return cfg; }

void setIpConfig(const IpConfig &c) {
  cfg = c;
  Preferences p;
  if (prefs::open(p, false)) {
    p.putBool("dhcp", cfg.dhcp);
    p.putUInt("ip", cfg.ip);
    p.putUInt("mask", cfg.mask);
    p.putUInt("gw", cfg.gw);
    p.putUInt("dns", cfg.dns);
    p.putBool("v4", cfg.on);
    p.end();
  }
  backoffMs = 5000;
  if (running && ssidBuf[0]) connect();
}

Ip6Config ip6Config() { return cfg6; }

void setIp6Config(const Ip6Config &c) {
  cfg6 = c;
  Preferences p;
  if (prefs::open(p, false)) {
    p.putInt("v6", (int)cfg6.mode);
    p.putBytes("v6addr", cfg6.addr, 16);
    p.end();
  }
  backoffMs = 5000;
  if (running && ssidBuf[0]) connect();
}

uint32_t curIp() { return st == State::Connected && cfg.on ? fromAddr(WiFi.localIP()) : 0; }
uint32_t curMask() { return curIp() ? fromAddr(WiFi.subnetMask()) : 0; }
uint32_t curGw() { return curIp() ? fromAddr(WiFi.gatewayIP()) : 0; }
uint32_t curDns() { return curIp() ? fromAddr(WiFi.dnsIP()) : 0; }

namespace {
// Copies the first address of the given kind: link-local (fe80::/10) or not link-local.
bool pickIp6(bool linkLocal, uint8_t out[16]) {
  esp_ip6_addr_t a[LWIP_IPV6_NUM_ADDRESSES];
  int n = allIp6(a);
  for (int i = 0; i < n; i++) {
    const uint8_t *b = (const uint8_t *)a[i].addr;
    bool ll = b[0] == 0xFE && (b[1] & 0xC0) == 0x80;
    if (ll == linkLocal) { memcpy(out, b, 16); return true; }
  }
  return false;
}
} // namespace

bool curIp6Global(uint8_t out[16]) { return pickIp6(false, out); }
bool curIp6Local(uint8_t out[16]) { return pickIp6(true, out); }
int ifIndex() { return associated && WiFi.STA.netif() ? esp_netif_get_netif_impl_index(WiFi.STA.netif()) : 0; }

int scan(ScanResult *out, int max) {
  if (!running) return 0;
  // A scan cannot run during a connection attempt. Stop the attempt and start it again after the scan.
  bool resume = st == State::Connecting || st == State::Failed;
  if (resume) { st = State::Off; WiFi.disconnect(false); delay(100); }
  WiFi.mode(WIFI_STA);
  int n = WiFi.scanNetworks(false, false, false, 200); // Blocks. 200 ms for each channel.
  int count = 0;
  for (int i = 0; i < n; i++) {
    String name = WiFi.SSID(i);
    if (!name.length()) continue; // Ignore a network with a hidden name.
    int rssi = WiFi.RSSI(i);
    int at = -1;
    for (int k = 0; k < count; k++) if (name == out[k].ssid) { at = k; break; }
    if (at >= 0) { // Same SSID from a second access point: keep the stronger RSSI.
      if (rssi > out[at].rssi) out[at].rssi = rssi;
      continue;
    }
    if (count >= max) continue; // The list is full.
    strncpy(out[count].ssid, name.c_str(), 32);
    out[count].ssid[32] = 0;
    out[count].rssi = rssi;
    out[count].open = WiFi.encryptionType(i) == WIFI_AUTH_OPEN;
    count++;
  }
  WiFi.scanDelete();
  for (int i = 1; i < count; i++) { // Insertion sort, strongest first.
    ScanResult t = out[i];
    int k = i;
    while (k > 0 && out[k - 1].rssi < t.rssi) { out[k] = out[k - 1]; k--; }
    out[k] = t;
  }
  if (resume && ssidBuf[0]) connect();
  return count;
}

// After a failure, waits backoffMs and then tries again.
// The wait time is 5, 10, 20 and 40 s for the first attempts, then 30 s.
void tick() {
  if (running && st == State::Failed && millis() - lastAttempt > backoffMs) {
    backoffMs = backoffMs < 30000 ? backoffMs * 2 : 30000;
    connect();
  }
}

} // namespace wifimgr
