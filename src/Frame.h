// e-CzasPL frame decoder: RS(15,9) over GF(16), CRC-8, descrambling, field extraction.
// Portable C++ (no Arduino dependencies) - also compiled by tools/eczas_test.cpp on the host.
//
// Frame format (96 bits, MSB first per byte), see the e-CzasPL receiver spec, sec. 2:
//   bits  0-15  preamble 0x5555
//   bits 16-23  marker 0x60
//   bits 24-26  fixed 1 0 1
//   bits 27-56  S: 3-second periods since 2000-01-01 00:00:00 UTC (scrambled)
//   bits 57-63  TZ0 TZ1 LS LSS TZC SK0 SK1 (scrambled; bit 63 is NOT RS-protected)
//   bits 64-87  RS(15,9) parity P0..P5 (6 x 4-bit symbols)
//   bits 88-95  CRC-8 (poly 0x07, init 0x00) over bits 24-63 as transmitted
#pragma once

#include <stdint.h>

namespace eczas {

struct Frame {
  uint32_t epoch;   // UTC second of the frame start: 946684800 + 3*S
  uint8_t tz0, tz1; // raw TZ bits (do NOT derive local time from them)
  uint8_t ls, lss;  // leap-second announcement / sign
  uint8_t tzc;      // DST change announcement
  uint8_t sk0, sk1; // transmitter status
  uint8_t rsCorr;   // RS symbols corrected (0..3)
};

enum class FrameError : uint8_t {
  Ok = 0,
  BadSync,          // bits 8..23 differ from 0x5560 by more than 1 bit (e.g. RSM frames)
  BadMarker,        // bits 24..26 != 101
  RsUncorrectable,  // RS(15,9) decoder rejected the word
  BadCrc,           // CRC-8 mismatch
  TimeTooOld,       // 3*S before minEpoch (cannot be true)
};

// Decode 96 frame bits (0/1). Frames with epoch < minEpoch are rejected.
FrameError decodeFrame(const uint8_t bits[96], uint32_t minEpoch, Frame &out);

// The same with a second chance: when the hard decisions fail, the `flips` least
// reliable payload bits (smallest rel[]) are tried in all combinations.
FrameError decodeFrameSoft(const uint8_t bits[96], const float rel[96], int flips, uint32_t minEpoch, Frame &out);

// Encoder (used by the host test and self-checks). Fills out9 with bits 24..95
// (the 9 bytes that follow "55 55 60"). tz/ls/lss/tzc/sk are the raw field bits.
void encodeFrame(uint32_t epoch, uint8_t tz0, uint8_t tz1, uint8_t ls, uint8_t lss,
                 uint8_t tzc, uint8_t sk0, uint8_t sk1, uint8_t out9[9]);

const char *frameErrorName(FrameError e);

} // namespace eczas
