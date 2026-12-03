// Audio capture: SI4732 LOUT on IO11 (ADC2_CH0), hardware-timer sampled at 16 kHz,
// polyphase-resampled 3/8 to 6 kHz for the demodulator.
//
// Timing: the ISR counts raw samples (16 kHz, crystal-derived) and stores an
// (raw index, esp_timer us) anchor every 4096 samples. Any 6 kHz output index can
// be mapped back to raw time with sub-millisecond jitter (spec sec. 5.2, "dokladny"
// variant). ADC2 is shared with WiFi on the ESP32-S3: refused conversions repeat
// the previous sample and a despike filter drops WiFi-corrupted ones (same
// approach as the ats-mini firmware).
#pragma once

#include <stdint.h>

namespace capture {

// Called from the capture task with blocks of 6 kHz samples; absIdx0 is the
// absolute index of the first sample. onReset is called when a raw-ring overrun
// breaks sample continuity (the demodulator must be reset).
bool begin(void (*sink)(const float *x, int n, uint64_t absIdx0, void *ctx),
           void (*onReset)(void *ctx), void *ctx);

// Absolute index (fractional, includes the resampler group delay) of the raw
// 16 kHz sample that 6 kHz output index `n` represents.
double outIndexToRaw(uint64_t n);

// esp_timer microseconds of raw sample `rawIdx` (interpolated between anchors).
uint64_t rawToEspUs(double rawIdx);

// True when timer ticks were lost at or after raw sample `rawIdx`: a time taken
// from that sample is then wrong by the lost ticks and must not be used.
bool timingBroken(double rawIdx);

struct Stats {
  uint32_t badReads;   // ADC2 conversions refused by the WiFi arbiter
  uint32_t glitches;   // times timer ticks were lost (interrupts masked too long)
  int16_t rawMin, rawMax; // raw ADC range (12-bit) over the last full second
};
Stats stats();

} // namespace capture
