#include "SerialOut.h"
#include "Battery.h"
#include "Discipline.h"
#include "Eczas.h"

#include <Arduino.h>
#include <esp_timer.h>
#include <time.h>
#include <stdio.h>
#include <stdlib.h>

#include "tusb.h"

// PPS on DCD needs the CDC ACM notification endpoint. The core's descriptor puts
// it on IN endpoint 5, but the ESP32-S3 USB controller only has transmit FIFOs
// for IN endpoints 0..4: a notification queued there never leaves the chip. The
// core declares its configuration-descriptor callback weak, so it is replaced
// here with the same single-CDC configuration, notification endpoint on 0x81.
// (String 4 is the "TinyUSB CDC" interface name the core still registers.)
//
// tud_cdc_n_notify_uart_state() is not compiled into the core's TinyUSB, so the
// SERIAL_STATE notification is sent by hand with usbd_edpt_xfer().
namespace {
constexpr uint8_t kCdcNotifyEp = 0x81;
const uint8_t kConfigDescriptor[TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN] = {
  TUD_CONFIG_DESCRIPTOR(1, 2, 0, TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN, TUSB_DESC_CONFIG_ATT_SELF_POWERED, 500),
  TUD_CDC_DESCRIPTOR(0, 4, kCdcNotifyEp, CFG_TUD_ENDOINT_SIZE, 0x03, 0x84, CFG_TUD_ENDOINT_SIZE),
};
} // namespace

extern "C" uint8_t const *tud_descriptor_configuration_cb(uint8_t index) {
  (void)index;
  return kConfigDescriptor;
}

extern "C" {
bool usbd_edpt_xfer(uint8_t rhport, uint8_t ep_addr, uint8_t *buffer, uint16_t total_bytes);
bool usbd_edpt_claim(uint8_t rhport, uint8_t ep_addr);
bool tud_mounted(void);
}

extern bool radioOk; // eczas-mini.ino
#include "Capture.h"
#include "Ui.h"

namespace serialout {
namespace {

constexpr uint32_t kPpsWidthMs = 100;

uint32_t ppsCount = 0;
int64_t lastEdgeErrUs = 0;

// CDC ACM SERIAL_STATE notification: bmRequestType 0xA1, code 0x20, wIndex 0 (CDC
// interface), 2 payload bytes; bit 0 = bRxCarrier = DCD.
void dcdSet(bool on) {
  static uint8_t buf[10] __attribute__((aligned(4)));
  // claim: this runs outside the USB task; fails while a notification is pending
  if (!tud_mounted() || !usbd_edpt_claim(0, kCdcNotifyEp)) return;
  buf[0] = 0xA1; buf[1] = 0x20;
  buf[2] = 0; buf[3] = 0;       // wValue
  buf[4] = 0; buf[5] = 0;       // wIndex: interface 0
  buf[6] = 2; buf[7] = 0;       // wLength
  buf[8] = on ? 1 : 0; buf[9] = 0;
  usbd_edpt_xfer(0, kCdcNotifyEp, buf, 10);
}

uint8_t nmeaChecksum(const char *s) {
  uint8_t cs = 0;
  for (; *s; s++) cs ^= (uint8_t)*s;
  return cs;
}

// $GNRMC + $GNZDA for the UTC second `epoch` (no position: null fields, as timing
// receivers do). Written right after the PPS rising edge. `valid` = the clock is
// within kValidUs of the signal; otherwise status V / mode N, as a GPS without a fix.
constexpr int32_t kValidUs = 100000;

int buildNmea(char *buf, uint32_t epoch, bool valid) {
  time_t t = (time_t)epoch;
  struct tm tm;
  gmtime_r(&t, &tm);
  int n = 0;
  char body[96];
  snprintf(body, sizeof(body), "GNRMC,%02d%02d%02d.00,%c,,,,,,,%02d%02d%02d,,,%c",
           tm.tm_hour, tm.tm_min, tm.tm_sec, valid ? 'A' : 'V', tm.tm_mday, tm.tm_mon + 1, (tm.tm_year + 1900) % 100,
           valid ? 'A' : 'N');
  n += snprintf(buf + n, 110, "$%s*%02X\r\n", body, nmeaChecksum(body));
  snprintf(body, sizeof(body), "GNZDA,%02d%02d%02d.00,%02d,%02d,%04d,00,00",
           tm.tm_hour, tm.tm_min, tm.tm_sec, tm.tm_mday, tm.tm_mon + 1, tm.tm_year + 1900);
  n += snprintf(buf + n, 110, "$%s*%02X\r\n", body, nmeaChecksum(body));
  return n;
}

// '#'-prefixed status line: NMEA parsers ignore it
void statusLine() {
  eczas::Stats es = eczas::stats();
  discipline::Stats ds = discipline::stats();
  Serial.printf("# state=%s radio=%d frames=%lu ok/%lu aided/%lu err/%lu other signal=%s tone=%.1fHz snr=%.0fdB lock=%d%% "
                "ppm=%.2f err=%ldus est=%ldus edge=%ldus glitch=%lu tau=%ldus cal=%ldus loc=%s dist=%.0fkm bat=%.2fV\n",
                discipline::stateName(), (int)radioOk, (unsigned long)es.framesOk, (unsigned long)es.framesAided,
                (unsigned long)es.framesBad, (unsigned long)es.framesOther, eczas::qualityName(eczas::quality()),
                es.toneHz, es.snrDb, (int)(es.coherence * 100.0f + 0.5f), discipline::ppm(), (long)ds.lastErrUs,
                (long)discipline::estErrorUs(), (long)lastEdgeErrUs, (unsigned long)capture::stats().glitches,
                (long)eczas::tauUs(), (long)eczas::calUs(), eczas::locator(),
                eczas::distanceKm(), battery::volts());
}

// Rest of a command line ("T9300\n"): the number after the command letter.
bool readNumber(char *num, int size) {
  int n = 0;
  uint32_t t0 = millis();
  while (n < size - 1 && millis() - t0 < 200) {
    if (!Serial.available()) { vTaskDelay(1); continue; }
    int d = Serial.read();
    if (d == '\n' || d == '\r') break;
    num[n++] = (char)d;
  }
  num[n] = 0;
  return n > 0;
}

// Host commands (calibration, see tools/verify_time.py):
//   s                 status line
//   T<microseconds>   set the total receiver delay (adjusts the device calibration;
//                     the propagation part follows from the locator)
//   C<microseconds>   set the device calibration
//   L<locator>        set the Maidenhead locator, e.g. LJN99MT
//   D<ppm>            set the crystal drift, e.g. D-33.5
void handleCommand(int c, uint64_t now) {
  static uint64_t lastStatus = 0;
  char num[16];
  if (c == 's') { // rate limit: a tty with echo on feeds our own text back
    if (now - lastStatus > 500000ULL) { lastStatus = now; statusLine(); }
  } else if (c == 'T' || c == 'C') {
    if (readNumber(num, sizeof(num))) {
      long v = atol(num);
      if (v >= eczas::kCalMinUs && v <= eczas::kCalMaxUs) {
        if (c == 'T') eczas::setTauUs((int32_t)v);
        else eczas::setCalUs((int32_t)v);
      }
    }
    Serial.printf("# tau=%ldus cal=%ldus\n", (long)eczas::tauUs(), (long)eczas::calUs());
  } else if (c == 'L') {
    bool ok = readNumber(num, sizeof(num)) && eczas::setLocator(num);
    Serial.printf("# loc=%s dist=%.0fkm tau=%ldus%s\n", eczas::locator(), eczas::distanceKm(), (long)eczas::tauUs(),
                  ok ? "" : " (not a valid locator)");
  } else if (c == 'D') {
    if (readNumber(num, sizeof(num))) discipline::setPpm(atof(num));
    Serial.printf("# ppm=%.2f\n", discipline::ppm());
  }
#ifdef ECZAS_DEBUG // make DEBUG=1: UI remote control (tools/remote.py)
  else if (c == '+' || c == '-' || c == 'e' || c == 'h' || c == 'p' || c == 'a') ui::remote((char)c);
#endif
}

// PPS edge and NMEA once a second while locked. Everything that can take time
// (host commands, flash writes) runs only in the quiet part of the second, well
// away from the edge.
void task(void *) {
  char nmea[128];
  int nmeaLen = 0;
  uint32_t nmeaFor = 0;

  for (;;) {
    uint64_t now = (uint64_t)esp_timer_get_time();
    bool locked = discipline::state() == discipline::State::Locked;
    int64_t edge = 0, toGo = INT64_MAX;
    uint32_t second = 0;

    if (locked) {
      // next UTC second boundary in the esp_timer domain (two fixed-point
      // iterations over the ppm extrapolation converge to sub-us)
      int64_t utcNow = (int64_t)now + discipline::offsetAtUs(now);
      uint64_t targetUs = ((uint64_t)utcNow / 1000000ULL + 1) * 1000000ULL;
      edge = (int64_t)targetUs - discipline::offsetAtUs(now);
      edge = (int64_t)targetUs - discipline::offsetAtUs((uint64_t)edge);
      toGo = edge - (int64_t)now;
      second = (uint32_t)(targetUs / 1000000ULL);
    }

    if (toGo > 250000) {
      while (Serial.available()) handleCommand(Serial.read(), now);
      discipline::service();
      vTaskDelay(pdMS_TO_TICKS(20));
      continue;
    }

    if (nmeaFor != second) { // prebuild the sentence
      int32_t est = discipline::estErrorUs();
      nmeaLen = buildNmea(nmea, second, est >= 0 && est < kValidUs);
      nmeaFor = second;
    }
    if (toGo > 3000) {
      vTaskDelay(pdMS_TO_TICKS((toGo - 2000) / 1000));
      continue;
    }
    if (toGo > 1500) {
      vTaskDelay(pdMS_TO_TICKS(1));
      continue;
    }

    // final spin: microseconds matter here
    while ((int64_t)esp_timer_get_time() < edge) { }

    lastEdgeErrUs = (int64_t)esp_timer_get_time() - edge;
    dcdSet(true);
    ppsCount++;
    Serial.write((const uint8_t *)nmea, nmeaLen);
    vTaskDelay(pdMS_TO_TICKS(kPpsWidthMs));
    dcdSet(false);
  }
}

} // namespace

void begin() {
  xTaskCreatePinnedToCore(task, "serialout", 4096, NULL, 20, NULL, 0);
}

Stats stats() {
  Stats s;
  s.pps = ppsCount;
  s.lastEdgeErrUs = lastEdgeErrUs;
  return s;
}

} // namespace serialout
