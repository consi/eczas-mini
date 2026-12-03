#include "NtpServer.h"
#include "Discipline.h"
#include "WifiMgr.h"

#include <Arduino.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <string.h>
#include <sys/time.h>
#include <esp_timer.h>

namespace ntpserver {
namespace {

constexpr uint32_t kNtpEpochOffset = 2208988800UL; // 1900 -> 1970
uint32_t requests = 0, served = 0;
int sock = -1;

// The clock is offered as a time source only while its estimated error is
// below this; in a long holdover clients are told "unsynchronised".
constexpr int32_t kMaxErrorUs = 1000000;

// 64-bit NTP timestamp (32.32) `agoS` seconds ago. Once locked this is the same
// esp_timer -> UTC mapping the PPS output uses, not the slewed system clock.
void putNow(uint8_t *dst, uint32_t agoS = 0) {
  uint64_t us;
  if (discipline::state() == discipline::State::Locked) {
    uint64_t now = (uint64_t)esp_timer_get_time();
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

bool bindSocket() {
  if (sock >= 0) return true;
  sock = socket(AF_INET, SOCK_DGRAM, 0);
  if (sock < 0) return false;
  struct sockaddr_in addr = {};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = INADDR_ANY;
  addr.sin_port = htons(123);
  if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
    close(sock);
    sock = -1;
    return false;
  }
  // 1 s receive timeout so the task can re-check the WiFi state
  struct timeval tv = {1, 0};
  setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  return true;
}

void task(void *) {
  uint8_t buf[128];
  for (;;) {
    if (wifimgr::state() != wifimgr::State::Connected) {
      if (sock >= 0) { close(sock); sock = -1; }
      vTaskDelay(pdMS_TO_TICKS(1000));
      continue;
    }
    if (!bindSocket()) {
      vTaskDelay(pdMS_TO_TICKS(2000));
      continue;
    }
    struct sockaddr_in from;
    socklen_t fromLen = sizeof(from);
    int len = recvfrom(sock, buf, sizeof(buf), 0, (struct sockaddr *)&from, &fromLen);
    if (len < 48) continue;
    requests++;

    uint8_t reply[48] = {0};
    putNow(&reply[32]); // receive: first thing

    int32_t est = discipline::estErrorUs();
    bool ok = est >= 0 && est < kMaxErrorUs;
    reply[0] = ok ? 0x24 : 0xE4;     // LI=0/3, VN=4, mode=4 (server)
    reply[1] = ok ? 1 : 16;          // stratum
    reply[2] = buf[2];               // poll
    reply[3] = (uint8_t)-20;         // precision: ~1 us
    reply[7] = 33;                   // root delay 0.5 ms (16.16 fixed point)
    // root dispersion: the estimated error, at least 1 ms
    uint32_t disp = htonl(ok ? (uint32_t)((uint64_t)(est < 1000 ? 1000 : est) * 65536ULL / 1000000ULL) : 0x00010000UL);
    memcpy(&reply[8], &disp, 4);
    memcpy(&reply[12], ok ? "ECZA" : "INIT", 4);
    uint32_t age = discipline::lastFrameAgeS();
    if (ok && age != UINT32_MAX) putNow(&reply[16], age); // reference: the last frame
    memcpy(&reply[24], &buf[40], 8); // originate = request transmit
    putNow(&reply[40]);              // transmit: as late as possible
    sendto(sock, reply, 48, 0, (struct sockaddr *)&from, fromLen);
    served++;
  }
}

} // namespace

void begin() {
  // above lwIP (18) so a request is stamped at once, below the PPS task (20)
  xTaskCreatePinnedToCore(task, "ntp", 3072, NULL, 19, NULL, 0);
}

Stats stats() {
  Stats s;
  s.requests = requests;
  s.served = served;
  return s;
}

} // namespace ntpserver
