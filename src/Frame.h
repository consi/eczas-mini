// Decoder and encoder for the e-Czas frame. e-Czas is the Polish time signal on 225 kHz.
// The decoder corrects bit errors, checks the CRC-8 and reads the time and the status bits.
// This file uses no Arduino code. The host test tools/eczas_test.cpp compiles it too.
//
// Frame format (96 bits, MSB first in each byte). See the e-CzasPL receiver spec, sec. 2:
//   bits  0-15  preamble 0x5555
//   bits 16-23  marker 0x60
//   bits 24-26  fixed 1 0 1
//   bits 27-56  S: 3-second periods since 2000-01-01 00:00:00 UTC (scrambled)
//   bits 57-63  TZ0 TZ1 LS LSS TZC SK0 SK1 (scrambled; RS does NOT protect bit 63)
//   bits 64-87  RS(15,9) parity P0..P5 (6 x 4-bit symbols)
//   bits 88-95  CRC-8 (poly 0x07, init 0x00) over bits 24-63 as transmitted
// Scrambled: the transmitter XORs the bits with a fixed bit sequence.
// RS(15,9): Reed-Solomon code with 9 data symbols and 6 parity symbols. It corrects up to 3 symbols.
#pragma once

#include <stdint.h>

namespace eczas {

// The fields of one decoded frame.
struct Frame {
  uint32_t epoch;   // UTC second of the frame start: 946684800 + 3*S
  uint8_t tz0, tz1; // raw time zone bits (do NOT calculate local time from them)
  uint8_t ls, lss;  // leap second: announcement bit and sign bit
  uint8_t tzc;      // announcement of a summer/winter time change
  uint8_t sk0, sk1; // transmitter status
  uint8_t rsCorr;   // number of symbols that RS corrected (0..3)
};

// The result of a decode. Each value after Ok names the check that failed.
enum class FrameError : uint8_t {
  Ok = 0,
  BadSync,          // bits 8..23 differ from 0x5560 in more than 1 bit (example: RSM frames)
  BadMarker,        // bits 24..26 are not 1 0 1
  RsUncorrectable,  // the RS(15,9) decoder cannot correct the frame
  BadCrc,           // the CRC-8 does not agree
  TimeTooOld,       // the frame time is before minEpoch (such a time cannot be true)
};

// Decode 96 frame bits (each 0 or 1) into `out`. Reject a frame with a time before minEpoch.
FrameError decodeFrame(const uint8_t bits[96], uint32_t minEpoch, Frame &out);

// Decode as decodeFrame does. If the RS, CRC or time check fails, try again with flipped bits.
// rel[] gives the reliability of each bit. The function picks the `flips` (maximum 6) bits with
// the smallest rel[] from bits 27..95. It tries all combinations of these bits.
FrameError decodeFrameSoft(const uint8_t bits[96], const float rel[96], int flips, uint32_t minEpoch, Frame &out);

// Encode a frame. The firmware uses it to predict the next frame. The host test uses it too.
// The function fills out9 with bits 24..95 (the 9 bytes after "55 55 60").
// tz0..sk1 are the raw field bits. epoch is a UTC second, 946684800 or later.
void encodeFrame(uint32_t epoch, uint8_t tz0, uint8_t tz1, uint8_t ls, uint8_t lss,
                 uint8_t tzc, uint8_t sk0, uint8_t sk1, uint8_t out9[9]);

// Return a short text name for the error.
const char *frameErrorName(FrameError e);

} // namespace eczas
