#include "WifiMgr.h"
#include "Prefs.h"

#include <Arduino.h>
#include <WiFi.h>
#include <string.h>

namespace wifimgr {
namespace {

State st = State::Off;
char ssidBuf[33] = {0};
char pskBuf[65] = {0};
uint32_t lastAttempt = 0;
uint32_t backoffMs = 5000;
bool psave = false;
IpConfig cfg = {true, 0xC0A80132u, 0xFFFFFF00u, 0xC0A80101u, 0xC0A80101u}; // 192.168.1.50/24 via .1

IPAddress toAddr(uint32_t v) { return IPAddress((uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v); }
uint32_t fromAddr(const IPAddress &a) { return ((uint32_t)a[0] << 24) | ((uint32_t)a[1] << 16) | ((uint32_t)a[2] << 8) | a[3]; }

void onEvent(WiFiEvent_t event) {
  if (event == ARDUINO_EVENT_WIFI_STA_GOT_IP) {
    st = State::Connected;
    backoffMs = 5000;
  } else if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
    if (st == State::Connected || st == State::Connecting) st = State::Failed;
  }
}

void connect() {
  if (!ssidBuf[0]) { st = State::Off; return; }
  st = State::Connecting;
  lastAttempt = millis();
  WiFi.disconnect(false);
  if (cfg.dhcp) WiFi.config(IPAddress(0, 0, 0, 0), IPAddress(0, 0, 0, 0), IPAddress(0, 0, 0, 0));
  else WiFi.config(toAddr(cfg.ip), toAddr(cfg.gw), toAddr(cfg.mask), toAddr(cfg.dns));
  if (pskBuf[0]) WiFi.begin(ssidBuf, pskBuf);
  else WiFi.begin(ssidBuf);
  WiFi.setSleep(psave);
}

} // namespace

void begin() {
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
    p.end();
  }
  WiFi.mode(WIFI_STA);
  WiFi.setHostname("eczas-mini");
  WiFi.onEvent(onEvent);
  if (ssidBuf[0]) connect();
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
  connect();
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
  WiFi.disconnect(false);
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
  WiFi.setSleep(psave);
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
    p.end();
  }
  backoffMs = 5000;
  if (ssidBuf[0]) connect();
}

uint32_t curIp() { return st == State::Connected ? fromAddr(WiFi.localIP()) : 0; }
uint32_t curMask() { return st == State::Connected ? fromAddr(WiFi.subnetMask()) : 0; }
uint32_t curGw() { return st == State::Connected ? fromAddr(WiFi.gatewayIP()) : 0; }
uint32_t curDns() { return st == State::Connected ? fromAddr(WiFi.dnsIP()) : 0; }

int scan(ScanResult *out, int max) {
  // a scan cannot run while the station is busy trying to associate
  bool resume = st == State::Connecting || st == State::Failed;
  if (resume) { st = State::Off; WiFi.disconnect(false); delay(100); }
  WiFi.mode(WIFI_STA);
  int n = WiFi.scanNetworks(false, false, false, 200); // blocking, 200 ms/channel
  int count = 0;
  for (int i = 0; i < n; i++) {
    String name = WiFi.SSID(i);
    if (!name.length()) continue; // hidden
    int rssi = WiFi.RSSI(i);
    int at = -1;
    for (int k = 0; k < count; k++) if (name == out[k].ssid) { at = k; break; }
    if (at >= 0) { // same SSID from another AP: keep the stronger
      if (rssi > out[at].rssi) out[at].rssi = rssi;
      continue;
    }
    if (count >= max) continue;
    strncpy(out[count].ssid, name.c_str(), 32);
    out[count].ssid[32] = 0;
    out[count].rssi = rssi;
    out[count].open = WiFi.encryptionType(i) == WIFI_AUTH_OPEN;
    count++;
  }
  WiFi.scanDelete();
  for (int i = 1; i < count; i++) { // insertion sort, strongest first
    ScanResult t = out[i];
    int k = i;
    while (k > 0 && out[k - 1].rssi < t.rssi) { out[k] = out[k - 1]; k--; }
    out[k] = t;
  }
  if (resume && ssidBuf[0]) connect();
  return count;
}

// reconnect logic, called from the UI tick (cheap)
void tick() {
  if (st == State::Failed && millis() - lastAttempt > backoffMs) {
    backoffMs = backoffMs < 30000 ? backoffMs * 2 : 30000;
    connect();
  }
}

} // namespace wifimgr
