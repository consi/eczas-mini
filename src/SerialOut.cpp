#include "SerialOut.h"
#include "Battery.h"
#include "Discipline.h"
#include "Eczas.h"
#include "Ota.h"

#include <Arduino.h>
#include <esp_timer.h>
#include <esp_system.h>
#include <math.h>
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
// Older cores spell the TinyUSB endpoint size macro CFG_TUD_ENDOINT_SIZE. Newer cores use
// CFG_TUD_ENDPOINT_SIZE. Accept both.
#ifndef CFG_TUD_ENDOINT_SIZE
#define CFG_TUD_ENDOINT_SIZE CFG_TUD_ENDPOINT_SIZE
#endif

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
// Time from the edge to the NMEA text. The text must arrive clearly after its pulse.
// USB sends DCD (interrupt endpoint) and the text (bulk endpoint) separately. When the two left
// together, the text sometimes arrived first, and gpsd then gave the pulse the next second.
// GPS receivers also send the text some time after the pulse.
constexpr uint32_t kNmeaDelayMs = 50;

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

// Write one angle as NMEA "ddmm.mmmmm,H" (latitude, degDigits 2) or "dddmm.mmmmm,H"
// (longitude, degDigits 3). `pos` and `neg` are the hemisphere letters.
void nmeaAngle(char *out, size_t size, double deg, int degDigits, char pos, char neg) {
  char h = deg < 0 ? neg : pos;
  if (deg < 0) deg = -deg;
  long scaled = lround(deg * 60.0 * 100000.0); // 1e-5 minutes
  long d = scaled / (60L * 100000L);
  long m = scaled % (60L * 100000L);
  snprintf(out, size, "%0*ld%02ld.%05ld,%c", degDigits, d, m / 100000L, m % 100000L, h);
}

// Append "$<body>*CS\r\n" to `buf` at `n`. Return the new length.
int nmeaAppend(char *buf, int n, int size, const char *body) {
  int w = snprintf(buf + n, size - n, "$%s*%02X\r\n", body, nmeaChecksum(body));
  return w > 0 && n + w < size ? n + w : n;
}

// Write $GNRMC, $GNGGA and $GNZDA for the UTC second `epoch` into `buf`. Return the text length.
// If `valid` is true, the position is the centre of the locator square and the fix quality is 1.
// gpsd gives time to chronyd only with a fix, thus the sentences carry this fixed position.
// If `valid` is false, the position fields are empty, $GNRMC has status V and mode N,
// and $GNGGA has quality 0, as a GPS without a fix.
int buildNmea(char *buf, int size, uint32_t epoch, bool valid) {
  time_t t = (time_t)epoch;
  struct tm tm;
  gmtime_r(&t, &tm);
  char lat[24] = ",", lon[24] = ",";
  if (valid) {
    double la, lo;
    eczas::position(la, lo);
    nmeaAngle(lat, sizeof(lat), la, 2, 'N', 'S');
    nmeaAngle(lon, sizeof(lon), lo, 3, 'E', 'W');
  }
  int n = 0;
  char body[112];
  snprintf(body, sizeof(body), "GNRMC,%02d%02d%02d.00,%c,%s,%s,,,%02d%02d%02d,,,%c",
           tm.tm_hour, tm.tm_min, tm.tm_sec, valid ? 'A' : 'V', lat, lon, tm.tm_mday, tm.tm_mon + 1,
           (tm.tm_year + 1900) % 100, valid ? 'A' : 'N');
  n = nmeaAppend(buf, n, size, body);
  snprintf(body, sizeof(body), "GNGGA,%02d%02d%02d.00,%s,%s,%d,00,,,M,,M,,",
           tm.tm_hour, tm.tm_min, tm.tm_sec, lat, lon, valid ? 1 : 0);
  n = nmeaAppend(buf, n, size, body);
  snprintf(body, sizeof(body), "GNZDA,%02d%02d%02d.00,%02d,%02d,%04d,00,00",
           tm.tm_hour, tm.tm_min, tm.tm_sec, tm.tm_mday, tm.tm_mon + 1, tm.tm_year + 1900);
  n = nmeaAppend(buf, n, size, body);
  return n;
}

// Print one status line. It starts with '#', thus NMEA parsers ignore it.
// `up` is the time since start in seconds. `rst` is the cause of the last start
// (esp_reset_reason: 1 = power on, 3 = software, 4 = crash, 5 to 7 = watchdog, 9 = low voltage).
void statusLine() {
  eczas::Stats es = eczas::stats();
  discipline::Stats ds = discipline::stats();
  Serial.printf("# state=%s radio=%d frames=%lu ok/%lu aided/%lu err/%lu other signal=%s tone=%.1fHz snr=%.0fdB lock=%d%% "
                "ppm=%.2f err=%ldus est=%ldus edge=%ldus glitch=%lu tau=%ldus cal=%ldus loc=%s dist=%.0fkm bat=%.2fV up=%lus rst=%d ota=%s\n",
                discipline::stateName(), (int)radioOk, (unsigned long)es.framesOk, (unsigned long)es.framesAided,
                (unsigned long)es.framesBad, (unsigned long)es.framesOther, eczas::qualityName(eczas::quality()),
                es.toneHz, es.snrDb, (int)(es.coherence * 100.0f + 0.5f), discipline::ppm(), (long)ds.lastErrUs,
                (long)discipline::estErrorUs(), (long)lastEdgeErrUs, (unsigned long)capture::stats().glitches,
                (long)eczas::tauUs(), (long)eczas::calUs(), eczas::locator(),
                eczas::distanceKm(), battery::volts(),
                (unsigned long)(esp_timer_get_time() / 1000000), (int)esp_reset_reason(), ota::enabled() ? "on" : "off");
}

// Read the remainder of a command line into `num`, for example "9300" from "T9300\n".
// Stop at the line end or after 200 ms. Return true if there is text.
// A line longer than `num` is not valid: discard the rest of it (so that it cannot give commands)
// and return an empty `num`. If `longLine` is given, it tells this case apart from an empty line.
bool readNumber(char *num, int size, bool *longLine = nullptr) {
  int n = 0;
  bool tooLong = false;
  uint32_t t0 = millis();
  while (millis() - t0 < 200) {
    if (!Serial.available()) { vTaskDelay(1); continue; }
    int d = Serial.read();
    if (d == '\n' || d == '\r') break;
    if (n < size - 1) num[n++] = (char)d;
    else tooLong = true;
  }
  if (tooLong) n = 0;
  num[n] = 0;
  if (longLine) *longLine = tooLong;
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
//   P<password>       set the password of the firmware update over WiFi (8 to 32 characters).
//                     "P" alone switches the update off. The reply does not show the password.
// Each command except 's' prints the new values. T, C and D ignore a value that is not a whole
// number (a decimal number for D) or that is out of range.
//
// A command letter counts only at the start of a line: after a line end, after a one-letter
// command, or at start. A line that starts with any other character is skipped to its end.
// All output of this firmware starts with '$' or '#'. Thus a tty with echo on, which sends that
// output back, cannot give commands. (Before this rule, the 'C' of "$GNRMC," set the calibration to 0.)
void handleCommand(int c, uint64_t now) {
  static uint64_t lastStatus = 0;
  static bool atLineStart = true;
  char num[16];
  char *end;
  if (c == '\n' || c == '\r') { atLineStart = true; return; }
  if (!atLineStart) return;
  if (c == 's') { // At most one line each 500 ms.
    if (now - lastStatus > 500000ULL) { lastStatus = now; statusLine(); }
  } else if (c == 'T' || c == 'C') {
    if (readNumber(num, sizeof(num))) {
      long v = strtol(num, &end, 10);
      if (*end == 0 && v >= eczas::kCalMinUs && v <= eczas::kCalMaxUs) {
        if (c == 'T') eczas::setTauUs((int32_t)v);
        else eczas::setCalUs((int32_t)v);
      }
    }
    Serial.printf("# tau=%ldus cal=%ldus\n", (long)eczas::tauUs(), (long)eczas::calUs());
  } else if (c == 'L') {
    bool ok = readNumber(num, sizeof(num)) && strlen(num) == 6 && eczas::setLocator(num);
    Serial.printf("# loc=%s dist=%.0fkm tau=%ldus%s\n", eczas::locator(), eczas::distanceKm(), (long)eczas::tauUs(),
                  ok ? "" : " (not a valid locator)");
  } else if (c == 'P') {
    char pw[ota::kMaxLen + 2];
    bool longLine;
    bool ok = readNumber(pw, sizeof(pw), &longLine) ? ota::setPassword(pw)  // P<password>
              : !longLine && ota::setPassword("");                           // P alone: off
    // A too long line gives ok = false and changes nothing.
    Serial.printf("# ota=%s%s\n", ota::enabled() ? "on" : "off", ok ? "" : " (not a valid password)");
  } else if (c == 'D') {
    if (readNumber(num, sizeof(num))) {
      double v = strtod(num, &end);
      if (*end == 0 && end != num) discipline::setPpm(v);
    }
    Serial.printf("# ppm=%.2f\n", discipline::ppm());
  }
#ifdef ECZAS_DEBUG // "make DEBUG=1" build: keys that control the UI (tools/remote.py)
  else if (c == '+' || c == '-' || c == 'e' || c == 'h' || c == 'p' || c == 'a') ui::remote((char)c);
#endif
  else atLineStart = false; // not a command: skip the rest of the line
}

// Output task. While the clock is locked, it sends one PPS edge and the NMEA text each second.
// Slow work (host commands, flash writes) runs only in the first 750 ms after an edge.
// While the clock is not locked, the task only does the slow work.
void task(void *) {
  char nmea[256];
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
      nmeaLen = buildNmea(nmea, sizeof(nmea), second, est >= 0 && est < kValidUs);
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

    // The edge: set DCD. Send the NMEA text after kNmeaDelayMs, then clear DCD after the pulse width.
    lastEdgeErrUs = (int64_t)esp_timer_get_time() - edge;
    dcdSet(true);
    ppsCount++;
    vTaskDelay(pdMS_TO_TICKS(kNmeaDelayMs));
    Serial.write((const uint8_t *)nmea, nmeaLen);
    vTaskDelay(pdMS_TO_TICKS(kPpsWidthMs - kNmeaDelayMs));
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
