#include "SerialOut.h"
#include "Battery.h"
#include "Discipline.h"
#include "Eczas.h"

#include <Arduino.h>
#include <esp_timer.h>
#include <esp_system.h>
#include <time.h>
#include <stdio.h>
#include <stdlib.h>

#include "tusb.h"

// NMEA and PPS output task, host commands, and the USB descriptor that PPS on DCD needs.
//
// PPS on DCD uses the notification endpoint of USB CDC ACM (the USB serial port class).
// The Arduino core puts this endpoint on IN endpoint 5. The ESP32-S3 USB controller has
// transmit FIFOs only for IN endpoints 0 to 4, thus a notification on endpoint 5 never leaves.
// The core declares its configuration descriptor callback as weak. This file replaces it.
// The new descriptor has the same single CDC port, with the notification endpoint on 0x81.
// String 4 is the "TinyUSB CDC" interface name that the core registers.
//
// The TinyUSB build of the core does not include tud_cdc_n_notify_uart_state().
// Thus dcdSet() sends the SERIAL_STATE notification directly with usbd_edpt_xfer().
namespace {
constexpr uint8_t kCdcNotifyEp = 0x81;
const uint8_t kConfigDescriptor[TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN] = {
  TUD_CONFIG_DESCRIPTOR(1, 2, 0, TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN, TUSB_DESC_CONFIG_ATT_SELF_POWERED, 500),
  TUD_CDC_DESCRIPTOR(0, 4, kCdcNotifyEp, CFG_TUD_ENDOINT_SIZE, 0x03, 0x84, CFG_TUD_ENDOINT_SIZE),
};
} // namespace

// TinyUSB calls this to get the configuration descriptor. It replaces the weak callback of the core.
extern "C" uint8_t const *tud_descriptor_configuration_cb(uint8_t index) {
  (void)index;
  return kConfigDescriptor;
}

// TinyUSB functions that the core headers do not declare.
extern "C" {
bool usbd_edpt_xfer(uint8_t rhport, uint8_t ep_addr, uint8_t *buffer, uint16_t total_bytes);
bool usbd_edpt_claim(uint8_t rhport, uint8_t ep_addr);
bool tud_mounted(void);
}

extern bool radioOk; // defined in eczas-mini.ino
#include "Capture.h"
#include "Ui.h"

namespace serialout {
namespace {

constexpr uint32_t kPpsWidthMs = 100; // time that DCD stays on for each pulse

uint32_t ppsCount = 0;     // number of PPS pulses sent
int64_t lastEdgeErrUs = 0; // delay of the last edge after its planned time, microseconds

// Set the DCD bit on the host with a CDC ACM SERIAL_STATE notification.
// The notification has bmRequestType 0xA1, code 0x20, wIndex 0 (the CDC interface) and
// 2 data bytes. Bit 0 of the data is bRxCarrier, which is DCD.
void dcdSet(bool on) {
  static uint8_t buf[10] __attribute__((aligned(4)));
  // This code runs outside the USB task, thus it must claim the endpoint first.
  // The claim fails while a notification is pending. Then this change of DCD is lost.
  if (!tud_mounted() || !usbd_edpt_claim(0, kCdcNotifyEp)) return;
  buf[0] = 0xA1; buf[1] = 0x20;
  buf[2] = 0; buf[3] = 0;       // wValue
  buf[4] = 0; buf[5] = 0;       // wIndex: interface 0
  buf[6] = 2; buf[7] = 0;       // wLength: 2 data bytes
  buf[8] = on ? 1 : 0; buf[9] = 0;
  usbd_edpt_xfer(0, kCdcNotifyEp, buf, 10);
}

// NMEA checksum: XOR of all characters between '$' and '*'.
uint8_t nmeaChecksum(const char *s) {
  uint8_t cs = 0;
  for (; *s; s++) cs ^= (uint8_t)*s;
  return cs;
}

// Largest estimated clock error for which the sentences say "valid", microseconds.
constexpr int32_t kValidUs = 100000;

// Write $GNRMC and $GNZDA for the UTC second `epoch` into `buf`. Return the text length.
// The position fields are empty, as in the output of a timing receiver.
// If `valid` is false, $GNRMC has status V and mode N, as a GPS without a fix.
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

// Print one status line. It starts with '#', thus NMEA parsers ignore it.
// `up` is the time since start in seconds. `rst` is the cause of the last start
// (esp_reset_reason: 1 = power on, 3 = software, 4 = crash, 5 to 7 = watchdog, 9 = low voltage).
void statusLine() {
  eczas::Stats es = eczas::stats();
  discipline::Stats ds = discipline::stats();
  Serial.printf("# state=%s radio=%d frames=%lu ok/%lu aided/%lu err/%lu other signal=%s tone=%.1fHz snr=%.0fdB lock=%d%% "
                "ppm=%.2f err=%ldus est=%ldus edge=%ldus glitch=%lu tau=%ldus cal=%ldus loc=%s dist=%.0fkm bat=%.2fV up=%lus rst=%d\n",
                discipline::stateName(), (int)radioOk, (unsigned long)es.framesOk, (unsigned long)es.framesAided,
                (unsigned long)es.framesBad, (unsigned long)es.framesOther, eczas::qualityName(eczas::quality()),
                es.toneHz, es.snrDb, (int)(es.coherence * 100.0f + 0.5f), discipline::ppm(), (long)ds.lastErrUs,
                (long)discipline::estErrorUs(), (long)lastEdgeErrUs, (unsigned long)capture::stats().glitches,
                (long)eczas::tauUs(), (long)eczas::calUs(), eczas::locator(),
                eczas::distanceKm(), battery::volts(),
                (unsigned long)(esp_timer_get_time() / 1000000), (int)esp_reset_reason());
}

// Read the remainder of a command line into `num`, for example "9300" from "T9300\n".
// Stop at the line end, when `num` is full, or after 200 ms. Return true if there is text.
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

// Do one host command. `c` is the command letter and `now` is the esp_timer time.
// tools/verify_time.py uses these commands for calibration:
//   s                 print the status line
//   T<microseconds>   set the total receiver delay. This changes the device calibration.
//                     The propagation part comes from the locator.
//   C<microseconds>   set the device calibration
//   L<locator>        set the Maidenhead locator (grid square of the ats-mini), for example LJN99MT
//   D<ppm>            set the crystal drift, for example D-33.5
// Each command except 's' prints the new values. T and C ignore a value that is out of range.
void handleCommand(int c, uint64_t now) {
  static uint64_t lastStatus = 0;
  char num[16];
  if (c == 's') { // At most one line each 500 ms: a tty with echo on sends this text back as commands.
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
#ifdef ECZAS_DEBUG // "make DEBUG=1" build: keys that control the UI (tools/remote.py)
  else if (c == '+' || c == '-' || c == 'e' || c == 'h' || c == 'p' || c == 'a') ui::remote((char)c);
#endif
}

// Output task. While the clock is locked, it sends one PPS edge and the NMEA text each second.
// Slow work (host commands, flash writes) runs only in the first 750 ms after an edge.
// While the clock is not locked, the task only does the slow work.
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
      // Find the esp_timer time of the next UTC second. The offset changes slowly with time (ppm).
      // Thus calculate it two times: at `now`, then at the first result. The error is below 1 us.
      int64_t utcNow = (int64_t)now + discipline::offsetAtUs(now);
      uint64_t targetUs = ((uint64_t)utcNow / 1000000ULL + 1) * 1000000ULL;
      edge = (int64_t)targetUs - discipline::offsetAtUs(now);
      edge = (int64_t)targetUs - discipline::offsetAtUs((uint64_t)edge);
      toGo = edge - (int64_t)now;
      second = (uint32_t)(targetUs / 1000000ULL);
    }

    // More than 250 ms before the edge: do host commands and the delayed flash write.
    if (toGo > 250000) {
      while (Serial.available()) handleCommand(Serial.read(), now);
      discipline::service();
      vTaskDelay(pdMS_TO_TICKS(20));
      continue;
    }

    if (nmeaFor != second) { // build the NMEA text one time, before the edge
      int32_t est = discipline::estErrorUs();
      nmeaLen = buildNmea(nmea, second, est >= 0 && est < kValidUs);
      nmeaFor = second;
    }
    // Sleep until 2 ms before the edge, then in 1 ms steps until 1.5 ms before it.
    if (toGo > 3000) {
      vTaskDelay(pdMS_TO_TICKS((toGo - 2000) / 1000));
      continue;
    }
    if (toGo > 1500) {
      vTaskDelay(pdMS_TO_TICKS(1));
      continue;
    }

    // Poll esp_timer without sleep until the edge. A sleep is not accurate to microseconds.
    while ((int64_t)esp_timer_get_time() < edge) { }

    // The edge: set DCD, send the NMEA text, then clear DCD after the pulse width.
    lastEdgeErrUs = (int64_t)esp_timer_get_time() - edge;
    dcdSet(true);
    ppsCount++;
    Serial.write((const uint8_t *)nmea, nmeaLen);
    vTaskDelay(pdMS_TO_TICKS(kPpsWidthMs));
    dcdSet(false);
  }
}

} // namespace

// The task runs on core 0 with priority 20 and a stack of 4096 bytes.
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
