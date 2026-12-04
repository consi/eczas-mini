// NTP server task: opens the UDP sockets, answers client requests and sends the periodic time packets.
#include "NtpServer.h"
#include "Discipline.h"
#include "Prefs.h"
#include "WifiMgr.h"

#include <Arduino.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <string.h>
#include <sys/time.h>
#include <esp_timer.h>

namespace ntpserver {
namespace {

constexpr uint32_t kNtpEpochOffset = 2208988800UL; // seconds from 1900 (NTP epoch) to 1970 (Unix epoch)
uint32_t requests = 0, served = 0, sent = 0;
int sock4 = -1, sock6 = -1;
Config cfg = {true, false, false, 64};

// Largest estimated clock error, in microseconds, for a good clock. Above this limit the server
// tells the clients that the clock is not synchronised. This occurs after a long time with no signal.
constexpr int32_t kMaxErrorUs = 1000000;

// Writes the time of `agoS` seconds ago as a 64-bit NTP timestamp: 32 bits of seconds, 32 bits of fraction.
// In the Locked state the time is esp_timer plus the discipline offset, the same as for the PPS output
// (PPS: one pulse each second). In other states the time is the system clock.
void putAt(uint8_t *dst, uint64_t now, uint32_t agoS = 0) {
  uint64_t us;
  if (discipline::state() == discipline::State::Locked) {
    us = (uint64_t)((int64_t)now + discipline::offsetAtUs(now));
  } else {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    us = (uint64_t)tv.tv_sec * 1000000ULL + (uint64_t)tv.tv_usec;
  }
  uint32_t sec = htonl((uint32_t)(us / 1000000ULL + kNtpEpochOffset - agoS));
  uint32_t frac = htonl((uint32_t)(((us % 1000000ULL) << 32) / 1000000ULL));
  memcpy(dst, &sec, 4);
  memcpy(dst + 4, &frac, 4);
}

// Opens the sockets that are not open and have an address. Returns true if one socket or more is open.
// IPv4 and IPv6 each have their own socket. One shared IPv6 socket gives IPv4 clients as mapped addresses.
// Also, each protocol can get or lose its address at a different time.
bool openSockets() {
  if (sock4 < 0 && wifimgr::curIp()) {
    sock4 = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(123);
    if (sock4 >= 0 && bind(sock4, (struct sockaddr *)&addr, sizeof(addr)) < 0) { close(sock4); sock4 = -1; }
    if (sock4 >= 0) {
      int one = 1;
      setsockopt(sock4, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
      uint8_t ttl = 1; // TTL 1: multicast packets stay on the local network
      setsockopt(sock4, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
    }
  }
  uint8_t ll[16];
  if (sock6 < 0 && wifimgr::curIp6Local(ll)) {
    sock6 = socket(AF_INET6, SOCK_DGRAM, 0);
    int one = 1; // IPV6_V6ONLY: this socket does not accept IPv4
    if (sock6 >= 0) setsockopt(sock6, IPPROTO_IPV6, IPV6_V6ONLY, &one, sizeof(one));
    struct sockaddr_in6 addr = {};
    addr.sin6_family = AF_INET6;
    addr.sin6_port = htons(123);
    if (sock6 >= 0 && bind(sock6, (struct sockaddr *)&addr, sizeof(addr)) < 0) { close(sock6); sock6 = -1; }
  }
  return sock4 >= 0 || sock6 >= 0;
}

void closeSockets() {
  if (sock4 >= 0) { close(sock4); sock4 = -1; }
  if (sock6 >= 0) { close(sock6); sock6 = -1; }
}

// Writes the time of this moment.
void putNow(uint8_t *dst, uint32_t agoS = 0) { putAt(dst, (uint64_t)esp_timer_get_time(), agoS); }

// Fills a 48-byte NTP server packet. Mode 4 is an answer to `request`. Mode 5 is a broadcast packet
// and has no request. `rxUs` is the esp_timer value when the request came.
void fill(uint8_t pkt[48], int mode, const uint8_t *request, uint64_t rxUs = 0) {
  memset(pkt, 0, 48);
  if (request) putAt(&pkt[32], rxUs); // receive timestamp: the moment when the task woke for the packet
  int32_t est = discipline::estErrorUs();
  bool ok = est >= 0 && est < kMaxErrorUs;
  pkt[0] = (uint8_t)((ok ? 0x20 : 0xE0) | mode); // LI=0 (good) or 3 (not synchronised), VN=4
  pkt[1] = ok ? 1 : 16;            // stratum: 1 = primary source, 16 = not synchronised
  pkt[2] = request ? request[2] : (uint8_t)(cfg.intervalS >= 64 ? 6 : cfg.intervalS >= 32 ? 5 : 4); // poll, log2(s)
  pkt[3] = (uint8_t)-20;           // precision: 2^-20 s, about 1 us
  pkt[7] = 33;                     // root delay: 33/65536 s = 0.5 ms (16.16 fixed point)
  // Root dispersion (16.16 fixed point, seconds): the estimated error, 1 ms minimum. 1 s if the clock is bad.
  uint32_t disp = htonl(ok ? (uint32_t)((uint64_t)(est < 1000 ? 1000 : est) * 65536ULL / 1000000ULL) : 0x00010000UL);
  memcpy(&pkt[8], &disp, 4);
  memcpy(&pkt[12], ok ? "ECZA" : "INIT", 4); // reference ID: the name of the time source
  uint32_t age = discipline::lastFrameAgeS();
  if (ok && age != UINT32_MAX) putNow(&pkt[16], age); // reference: time of the last frame
  if (request) memcpy(&pkt[24], &request[40], 8);     // originate: transmit time of the request
  putNow(&pkt[40]);                // transmit timestamp: take it last
}

// Reads one packet from `sock`. Sends an answer if the packet is a client request and unicast is on.
void answer(int sock, uint64_t rxUs) {
  uint8_t buf[128];
  struct sockaddr_storage from;
  socklen_t fromLen = sizeof(from);
  int len = recvfrom(sock, buf, sizeof(buf), 0, (struct sockaddr *)&from, &fromLen);
  int mode = buf[0] & 7;
  // Mode 3 is a client and mode 0 is a very old client. Do not answer packets from other servers.
  if (len < 48 || (mode != 3 && mode != 0)) return;
  requests++;
  if (!cfg.unicast) return;
  uint8_t reply[48];
  fill(reply, 4, buf, rxUs);
  sendto(sock, reply, 48, 0, (struct sockaddr *)&from, fromLen);
  served++;
}

// Sends one time packet to each broadcast and multicast address that is on. Does nothing if the clock is bad.
void announce() {
  int32_t est = discipline::estErrorUs();
  if (est < 0 || est >= kMaxErrorUs) return; // the clock is bad
  uint8_t pkt[48];
  uint32_t ip = wifimgr::curIp(), mask = wifimgr::curMask();
  if (sock4 >= 0 && ip) {
    struct sockaddr_in to = {};
    to.sin_family = AF_INET;
    to.sin_port = htons(123);
    if (cfg.broadcast) {
      to.sin_addr.s_addr = htonl(ip | ~mask); // broadcast address of the subnet
      fill(pkt, 5, nullptr);
      if (sendto(sock4, pkt, 48, 0, (struct sockaddr *)&to, sizeof(to)) == 48) sent++;
    }
    if (cfg.multicast) {
      to.sin_addr.s_addr = htonl(0xE0000101UL); // 224.0.1.1
      fill(pkt, 5, nullptr);
      if (sendto(sock4, pkt, 48, 0, (struct sockaddr *)&to, sizeof(to)) == 48) sent++;
    }
  }
  if (sock6 >= 0 && cfg.multicast && wifimgr::ifIndex()) {
    struct sockaddr_in6 to = {};
    to.sin6_family = AF_INET6;
    to.sin6_port = htons(123);
    to.sin6_addr.s6_addr[0] = 0xFF; // ff02::101: all NTP hosts on the local link
    to.sin6_addr.s6_addr[1] = 0x02;
    to.sin6_addr.s6_addr[14] = 0x01;
    to.sin6_addr.s6_addr[15] = 0x01;
    to.sin6_scope_id = (uint32_t)wifimgr::ifIndex(); // a link-local address needs the interface number
    fill(pkt, 5, nullptr);
    if (sendto(sock6, pkt, 48, 0, (struct sockaddr *)&to, sizeof(to)) == 48) sent++;
  }
}

// The server task. It runs without end: keeps the sockets open, answers requests and sends the time packets.
void task(void *) {
  uint32_t lastAnnounce = 0;
  for (;;) {
    if (wifimgr::state() != wifimgr::State::Connected) {
      closeSockets();
      vTaskDelay(pdMS_TO_TICKS(1000));
      continue;
    }
    // The address of the second protocol can come later. Look for it one time each second.
    // The check is here, not in answer(), so it does not delay an answer.
    static uint32_t lastLook = 0;
    if ((sock4 < 0 && sock6 < 0) || millis() - lastLook >= 1000) {
      lastLook = millis();
      if (!openSockets()) {
        vTaskDelay(pdMS_TO_TICKS(2000));
        continue;
      }
    }
    // Wait for a packet on the two sockets, 1 s maximum.
    fd_set rd;
    FD_ZERO(&rd);
    if (sock4 >= 0) FD_SET(sock4, &rd);
    if (sock6 >= 0) FD_SET(sock6, &rd);
    struct timeval tv = {1, 0}; // the timeout lets the loop check the WiFi state and the interval
    int n = select((sock4 > sock6 ? sock4 : sock6) + 1, &rd, nullptr, nullptr, &tv);
    // Read the timer before all other work. This value is the receive timestamp.
    uint64_t rxUs = (uint64_t)esp_timer_get_time();
    if (n > 0) {
      if (sock4 >= 0 && FD_ISSET(sock4, &rd)) answer(sock4, rxUs);
      if (sock6 >= 0 && FD_ISSET(sock6, &rd)) answer(sock6, rxUs);
    }
    // Send the broadcast and multicast packets each `intervalS` seconds.
    if ((cfg.broadcast || cfg.multicast) && millis() - lastAnnounce >= cfg.intervalS * 1000UL) {
      lastAnnounce = millis();
      announce();
    }
  }
}

} // namespace

void begin() {
  // Load the saved configuration. A wrong interval becomes 64 s.
  Preferences p;
  if (prefs::open(p)) {
    cfg.unicast = p.getBool("ntpu", true);
    cfg.broadcast = p.getBool("ntpb", false);
    cfg.multicast = p.getBool("ntpm", false);
    int iv = p.getInt("ntpint", 64);
    cfg.intervalS = (uint8_t)(iv == 16 || iv == 32 ? iv : 64);
    p.end();
  }
  // Priority 19 is above lwIP (18): the task stamps a request immediately. It is below the PPS task (20).
  xTaskCreatePinnedToCore(task, "ntp", 4096, NULL, 19, NULL, 0);
}

Config config() { return cfg; }

void setConfig(const Config &c) {
  cfg = c;
  Preferences p;
  if (prefs::open(p, false)) {
    p.putBool("ntpu", cfg.unicast);
    p.putBool("ntpb", cfg.broadcast);
    p.putBool("ntpm", cfg.multicast);
    p.putInt("ntpint", cfg.intervalS);
    p.end();
  }
}

Stats stats() {
  Stats s;
  s.requests = requests;
  s.served = served;
  s.sent = sent;
  return s;
}

} // namespace ntpserver
