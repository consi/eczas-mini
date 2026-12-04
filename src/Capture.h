// Audio capture. The SI4732 audio output LOUT goes to pin IO11 (ADC2_CH0).
// A hardware timer samples it at 16 kHz ("raw" samples). A polyphase resampler
// converts them by 3/8 to 6 kHz for the demodulator.
//
// Timing: the ISR (interrupt routine) counts the raw samples. Each 4096 samples it stores
// an anchor: a pair (raw index, esp_timer microseconds). With the anchors, each 6 kHz
// output index maps to a time with jitter below 1 ms (spec sec. 5.2, "dokladny" variant).
// On the ESP32-S3, WiFi also uses ADC2. A refused conversion repeats the previous
// sample. A despike filter removes the samples that WiFi corrupts.
#pragma once

#include <stdint.h>

namespace capture {

// Starts the capture. The capture task calls sink with blocks of 6 kHz samples.
// absIdx0 is the absolute index of the first sample in the block.
// The task calls onReset after a raw ring overrun: samples are lost, so reset the demodulator.
bool begin(void (*sink)(const float *x, int n, uint64_t absIdx0, void *ctx),
           void (*onReset)(void *ctx), void *ctx);

// Returns the raw 16 kHz index that the 6 kHz output index `n` represents.
// The result has a fraction and includes the group delay of the resampler.
double outIndexToRaw(uint64_t n);

// Returns the esp_timer microseconds of raw sample `rawIdx` (calculated from an anchor).
uint64_t rawToEspUs(double rawIdx);

// Returns true when the timer lost ticks at or after raw sample `rawIdx`.
// A time taken from that sample is then wrong. Do not use it.
bool timingBroken(double rawIdx);

struct Stats {
  uint32_t badReads;   // ADC2 conversions that the WiFi arbiter refused
  uint32_t glitches;   // times the timer lost ticks (interrupts masked too long)
  int16_t rawMin, rawMax; // raw ADC range (12-bit) in the last full second
};
Stats stats();

} // namespace capture
