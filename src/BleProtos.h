// Bluetooth LE clock protocols for the clock setter of Ble.h.
// Each clock family has its own rule to find it and its own bytes to set the time.
// This file has no Bluetooth calls: it only examines names and makes bytes.
// Thus the host test (tools/eczas_test.cpp) can check it.
//
// The byte layouts are those of the bluetooth-clocks project (github.com/koenvervloesem/bluetooth-clocks).
#pragma once

#include <stdint.h>
#include <string.h>

namespace bleproto {

// The clock families.
//   Cts        Current Time Service, the Bluetooth standard. Example: PineTime with InfiniTime.
//   Pvvx       Thermometers with the PVVX firmware: LYWSD03MMC, MHO-C401, CGG1, CGDK2 and others.
//   Qingping   Qingping BT Clock Lite (CGC1).
//   ThermoPro  ThermoPro TP358 and TP393.
//   Lywsd02    Xiaomi LYWSD02.
//   Casio      Casio Bluetooth watches (G-Shock, Edifice and others). The bytes are those of the
//              gshock_api project (github.com/izivkov/gshock_api).
enum class Kind : uint8_t { None, Cts, Pvvx, Qingping, ThermoPro, Lywsd02, Casio };

// Returns true if `s` starts with `prefix`. Upper case and lower case are the same.
inline bool startsWith(const char *s, const char *prefix) {
  for (; *prefix; s++, prefix++) {
    char a = *s, b = *prefix;
    if (a >= 'a' && a <= 'z') a -= 32;
    if (b >= 'a' && b <= 'z') b -= 32;
    if (a != b) return false;
  }
  return true;
}

// Casio models that use a different protocol. The clock setter does not touch them.
inline bool casioOther(const char *model) {
  return startsWith(model, "GW-BX5600") || startsWith(model, "MTG-B") || startsWith(model, "OCW-T200");
}

// The data from the advertising of one device. Advertising: the broadcast that lets
// other devices find it.
struct Adv {
  const char *name; // the device name, "" if it has no name
  bool cts;         // the device lists the Current Time Service (0x1805)
  bool envData;     // the device sends data of the Environmental Sensing service (0x181A)
};

// Returns the family of a device, or Kind::None if it is not a known clock.
// The name decides first. A device with the PVVX firmware has no fixed name: its 0x181A data decides.
inline Kind recognize(const Adv &a) {
  const char *n = a.name ? a.name : "";
  if (!strcmp(n, "InfiniTime")) return Kind::Cts; // PineTime does not list 0x1805
  if (!strcmp(n, "Qingping BT Clock Lite")) return Kind::Qingping;
  if (!strncmp(n, "TP358", 5) || !strncmp(n, "TP393", 5)) return Kind::ThermoPro;
  if (!strcmp(n, "LYWSD02")) return Kind::Lywsd02;
  if (startsWith(n, "CASIO ")) return casioOther(n + 6) ? Kind::None : Kind::Casio;
  if (a.cts) return Kind::Cts;
  if (a.envData) return Kind::Pvvx;
  return Kind::None;
}

// Where to write the time. A UUID is the number of a service or of a characteristic (a data value).
// A text of 4 hex digits is a standard 16-bit UUID. A text of 36 characters is a full UUID.
struct Target {
  const char *service, *characteristic;
  bool withResponse; // true: the clock confirms the write
};

inline Target target(Kind k) {
  switch (k) {
    case Kind::Cts:       return {"1805", "2a2b", true};
    case Kind::Pvvx:      return {"1f10", "1f1f", false};
    case Kind::Qingping:  return {"22210000-554a-4546-5542-46534450464d", "0001", true};
    case Kind::ThermoPro: return {"00010203-0405-0607-0809-0a0b0c0d1910", "00010203-0405-0607-0809-0a0b0c0d2b11", false};
    case Kind::Lywsd02:   return {"ebe0ccb0-7a0a-4b0c-8a1a-6ff2997da3a6", "ebe0ccb7-7a0a-4b0c-8a1a-6ff2997da3a6", false};
    case Kind::Casio:     return {"26eb000d-b012-49a8-b1f8-394fb2032b0f", "26eb002d-b012-49a8-b1f8-394fb2032b0f", true};
    default:              return {nullptr, nullptr, false};
  }
}

// One moment, as UTC and as local time.
struct Moment {
  int64_t utc;     // seconds since 1970-01-01 UTC
  int32_t offsetS; // local time minus UTC, in seconds. This includes daylight saving time.
  int32_t dstS;    // the daylight saving part of offsetS: 0 or 3600
  int year, month, day, hour, minute, second; // local date and time
  int weekday;     // 1 = Monday .. 7 = Sunday
  int frac256;     // the part of the second, in units of 1/256 s
};

// Writes a 32-bit number, low byte first.
inline void put32(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

constexpr int kMaxPayload = 11;

// Makes the bytes that set a clock of family `k` to the moment `m`.
// Returns the number of bytes, 0 for Kind::None. `out` must have kMaxPayload bytes.
inline int payload(Kind k, const Moment &m, uint8_t *out) {
  // Local time as a number of seconds. Some clocks have no time zone and show this number.
  uint32_t localS = (uint32_t)(m.utc + m.offsetS);
  switch (k) {
    case Kind::Cts: // local date and time. The year uses 2 bytes, low byte first.
      out[0] = (uint8_t)m.year; out[1] = (uint8_t)(m.year >> 8);
      out[2] = (uint8_t)m.month; out[3] = (uint8_t)m.day;
      out[4] = (uint8_t)m.hour; out[5] = (uint8_t)m.minute; out[6] = (uint8_t)m.second;
      out[7] = (uint8_t)m.weekday; out[8] = (uint8_t)m.frac256;
      out[9] = 0; // adjust reason: none
      return 10;
    case Kind::Pvvx: // command 0x23 "set time", then the local seconds
      out[0] = 0x23;
      put32(out + 1, localS);
      return 5;
    case Kind::Qingping: // command 05 09, then the local seconds
      out[0] = 0x05; out[1] = 0x09;
      put32(out + 2, localS);
      return 6;
    case Kind::ThermoPro: // A5, local date and time, 1 = 24-hour display, 5A
      out[0] = 0xA5;
      out[1] = (uint8_t)(m.year % 100); out[2] = (uint8_t)m.month; out[3] = (uint8_t)m.day;
      out[4] = (uint8_t)m.hour; out[5] = (uint8_t)m.minute; out[6] = (uint8_t)m.second;
      out[7] = (uint8_t)m.weekday;
      out[8] = 1;
      out[9] = 0x5A;
      return 10;
    case Kind::Lywsd02: { // the UTC seconds, then the time zone in full hours (rounded down)
      put32(out, (uint32_t)m.utc);
      int32_t h = m.offsetS >= 0 ? m.offsetS / 3600 : -((-m.offsetS + 3599) / 3600);
      out[4] = (uint8_t)(int8_t)h;
      return 5;
    }
    case Kind::Casio: // command 09, the 9 time bytes of the Current Time Service, then 01
      out[0] = 0x09;
      out[1] = (uint8_t)m.year; out[2] = (uint8_t)(m.year >> 8);
      out[3] = (uint8_t)m.month; out[4] = (uint8_t)m.day;
      out[5] = (uint8_t)m.hour; out[6] = (uint8_t)m.minute; out[7] = (uint8_t)m.second;
      out[8] = (uint8_t)m.weekday; out[9] = (uint8_t)m.frac256;
      out[10] = 1;
      return 11;
    default:
      return 0;
  }
}

// ---- Casio ----
// A Casio watch accepts the time only after the client read its time zone settings and wrote
// them back. The settings are in numbered records ("registers"):
//   1D  the daylight saving state of two world cities    1E  the time zone of one world city
//   1F  the name of one world city
// The client asks for a register with a write to the request characteristic. The watch sends
// the register as a notification. The client writes the register back to the data characteristic.
constexpr const char *kCasioRequest = "26eb002c-b012-49a8-b1f8-394fb2032b0f"; // write without response

// The number of registers depends on the model. `model` is the device name after "CASIO ".
struct CasioModel {
  int cities;     // world cities: registers 1E 00.. and 1F 00..
  int dstStates;  // registers 1D 00, 1D 02, 1D 04
  bool cityNames; // false: the watch has no 1F registers. A request for one stops the session.
};

inline CasioModel casioModel(const char *model) {
  static const char *const big[] = {"GW", "GMW", "MRG", "GCW", "DW-B5600"};
  static const char *const noNames[] = {"EQB", "GBD", "ABL", "F-B100", "BSA"};
  for (const char *p : big)
    if (startsWith(model, p)) return {6, 3, true};
  for (const char *p : noNames)
    if (startsWith(model, p)) return {2, 1, false};
  return {2, 1, true};
}

// The steps of one session, in sequence. Returns the 2-byte request for step `i`
// and false after the last step.
inline bool casioStep(const CasioModel &cm, int i, uint8_t req[2]) {
  if (i < cm.dstStates) { req[0] = 0x1D; req[1] = (uint8_t)(i * 2); return true; }
  i -= cm.dstStates;
  if (i < cm.cities) { req[0] = 0x1E; req[1] = (uint8_t)i; return true; }
  i -= cm.cities;
  if (cm.cityNames && i < cm.cities) { req[0] = 0x1F; req[1] = (uint8_t)i; return true; }
  return false;
}

// Changes a register before the client writes it back. Only one bit changes:
// in register 1D 00, bit 0 of byte 3 says if the home city has daylight saving time now.
inline void casioAdjust(uint8_t *reg, int len, const Moment &m) {
  if (len > 3 && reg[0] == 0x1D && reg[1] == 0x00) reg[3] = (uint8_t)((reg[3] & ~1) | (m.dstS ? 1 : 0));
}

// Makes the Local Time Information value (0x2A0F) of the Current Time Service: 2 bytes.
inline void localInfo(const Moment &m, uint8_t out[2]) {
  out[0] = (uint8_t)(int8_t)((m.offsetS - m.dstS) / 900); // standard time offset, in units of 15 minutes
  out[1] = (uint8_t)(m.dstS / 900);                       // 0 = standard time, 4 = +1 h
}

// Makes the Time with DST value (0x2A11) of the Next DST Change Service: 8 bytes.
// `change` is the local date and time of the next change of daylight saving time (DST).
// `dstAfterS` is the DST part of the offset after the change: 0 or 3600.
// If `known` is false, the value is all zero with the DST code 255 ("not known").
inline void timeWithDst(bool known, const Moment &change, int32_t dstAfterS, uint8_t out[8]) {
  memset(out, 0, 8);
  out[7] = 255;
  if (!known) return;
  out[0] = (uint8_t)change.year; out[1] = (uint8_t)(change.year >> 8); // low byte first
  out[2] = (uint8_t)change.month; out[3] = (uint8_t)change.day;
  out[4] = (uint8_t)change.hour; out[5] = (uint8_t)change.minute; out[6] = (uint8_t)change.second;
  out[7] = (uint8_t)(dstAfterS / 900); // 0 = standard time, 4 = +1 h
}

// Makes the Time Update State value (0x2A17) of the Reference Time Update Service: 2 bytes.
// Byte 0: 0 = no update is in progress. Byte 1: the result of the last update.
// The ats-mini listens to its time signal continuously, thus it never has an update in progress.
inline void updateState(bool locked, uint8_t out[2]) {
  out[0] = 0;
  out[1] = locked ? 0 : 2; // 0 = successful, 2 = no connection to the reference
}

} // namespace bleproto
