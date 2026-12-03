#include "Capture.h"
#include "Board.h"

#include <Arduino.h>
#include <esp_timer.h>
#include <soc/sens_struct.h>
#include <hal/adc_ll.h>
#include <hal/misc.h>
#include <esp_private/sar_periph_ctrl.h>
#include <math.h>

namespace capture {
namespace {

constexpr int kAdcRate = 16000;    // raw sample rate (80 MHz / 5 / 1000)
constexpr uint32_t kTimerHz = 1000u * kAdcRate; // sampling timer: 1000 counts per sample
constexpr int kRawRing = 2048;     // 128 ms
constexpr int kTaps = 96;          // taps per polyphase branch (288-tap prototype @ 48 kHz)
constexpr int kAnchorEvery = 4096; // raw samples between time anchors
// Prototype group delay in raw samples: (288 - 1) / 2 grid steps at 48 kHz = 47.83 raw
constexpr double kGroupDelayRaw = 143.5 / 3.0;

volatile uint16_t rawRing[kRawRing];
volatile uint32_t rawHead = 0;     // absolute count of raw samples written

// (raw index, esp_timer) anchors, seqlock-protected. A ring of 4 lets the reader
// sanity-check the interval between consecutive anchors: both clocks derive from
// the same crystal, so 4096 raw samples are exactly 256 ms of esp_timer time.
// An anchor delayed by a masked interrupt (flash write, WiFi calibration) shows
// up as a wrong interval and is skipped.
constexpr int kAnchors = 4;
volatile uint32_t anchorSeq = 0;
volatile uint32_t anchorRaw[kAnchors];
volatile uint64_t anchorUs[kAnchors];

// Timer ticks lost while interrupts were masked (flash write): the raw index no
// longer advances with time across that point. Seen as two anchor intervals
// that together took longer than 512 ms.
volatile uint32_t glitchRaw = 0;
volatile uint32_t glitches = 0;

volatile uint32_t badReads = 0;
volatile int16_t rawMin = 0, rawMax = 0; // last complete 1 s window

// 16 kHz timer ISR: pipelined ADC2 read (start now, read next time), repeat last
// good sample when the WiFi arbiter refuses the conversion.
void IRAM_ATTR adcIsr() {
  uint32_t r = HAL_FORCE_READ_U32_REG_FIELD(SENS.sar_meas2_ctrl2, meas2_data_sar);
  static uint16_t lastGood = 2048;
  if (SENS.sar_meas2_ctrl2.meas2_done_sar && (r >> 14) == 0) lastGood = r & 0x0FFF;
  else badReads = badReads + 1;
  // reselect pin and 0 dB attenuation: other ADC users clear the channel bitmap
  SENS.sar_atten2 = SENS.sar_atten2 & ~(0x3u << (ADC2_CH * 2));
  SENS.sar_meas2_ctrl2.sar2_en_pad = 1u << ADC2_CH;
  SENS.sar_meas2_ctrl2.meas2_start_sar = 0;
  SENS.sar_meas2_ctrl2.meas2_start_sar = 1;

  uint32_t h = rawHead;
  rawRing[h & (kRawRing - 1)] = lastGood;
  rawHead = h + 1;
  if ((h & (kAnchorEvery - 1)) == 0) {
    uint32_t s = anchorSeq;
    uint64_t t = (uint64_t)esp_timer_get_time();
    const uint64_t two = 2ULL * kAnchorEvery * 1000000ULL / kAdcRate;
    if (s >= 2 && t - anchorUs[(s - 2) & (kAnchors - 1)] > two + 50) {
      glitchRaw = h;
      glitches = glitches + 1;
    }
    anchorRaw[s & (kAnchors - 1)] = h;
    anchorUs[s & (kAnchors - 1)] = t;
    anchorSeq = s + 1;
  }
}

// WiFi activity corrupts some ADC2 conversions without flagging them: a sample far
// outside the recent signal level is replaced by the last good one (as the ats-mini firmware does).
float despike(float s) {
  static float mean = 2048.0f, dev = 100.0f, good = 2048.0f;
  static int held = 0;
  float d = fabsf(s - mean);
  if (d > fmaxf(6.0f * dev, 100.0f) && held < 64) {
    held++;
    return good;
  }
  if (held >= 64) { mean = s; d = 0.0f; }
  held = 0;
  mean += (s - mean) * (1.0f / 256.0f);
  dev += (d - dev) * (1.0f / 1024.0f);
  return good = s;
}

// Polyphase resampler 16 kHz -> 6 kHz: y[n] = sum_q c[(8n)%3][q] * x[floor(8n/3) - q]
float taps[3][kTaps];
float hist[kTaps];
int histPos = 0, histCount = 0;

void makeTaps() {
  // 288-tap windowed-sinc prototype at the 48 kHz interpolation grid, fc 2.5 kHz
  double h[288];
  for (int k = 0; k < 288; k++) {
    double u = 2.0 * 2500.0 / 48000.0 * (k - 143.5);
    double sinc = u == 0.0 ? 1.0 : sin(M_PI * u) / (M_PI * u);
    h[k] = sinc * (0.54 - 0.46 * cos(2.0 * M_PI * k / 287.0));
  }
  for (int p = 0; p < 3; p++) {
    double s = 0;
    for (int q = 0; q < kTaps; q++) { taps[p][q] = (float)h[p + 3 * q]; s += taps[p][q]; }
    for (int q = 0; q < kTaps; q++) taps[p][q] = (float)(taps[p][q] / s); // unity DC per phase
  }
}

void (*sinkCb)(const float *, int, uint64_t, void *) = nullptr;
void (*resetCb)(void *) = nullptr;
void *cbCtx = nullptr;
uint32_t inBase = 0;               // raw index corresponding to output index 0
uint64_t outIdx = 0;

// Output indices restart from 0; the demodulator is reset via resetCb so its
// sample counting restarts too.
void resamplerReset(uint32_t tail) {
  inBase = tail;
  outIdx = 0;
  histCount = 0;
  histPos = 0;
  if (resetCb) resetCb(cbCtx);
}

void task(void *) {
  uint32_t tail = rawHead;
  inBase = tail;
  float block[64];
  int blockLen = 0;
  uint64_t blockIdx0 = 0;

  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(2));
    uint32_t head = rawHead;
    if (head - tail > kRawRing - 64) { // overrun: jump ahead, break continuity
      tail = head;
      resamplerReset(tail);
      blockLen = 0;
    }
    while (tail != head) {
      float raw = despike((float)rawRing[tail & (kRawRing - 1)]);
      int16_t rv = (int16_t)raw;
      static int16_t winMin = 4095, winMax = 0;
      static int winN = 0;
      if (rv < winMin) winMin = rv;
      if (rv > winMax) winMax = rv;
      if (++winN >= kAdcRate) { rawMin = winMin; rawMax = winMax; winMin = 4095; winMax = 0; winN = 0; }
      hist[histPos] = raw;
      histPos = (histPos + 1) % kTaps;
      if (histCount < kTaps) histCount++;
      uint32_t newest = tail;
      tail++;

      // emit every output whose newest needed input (floor(8n/3)) is available
      for (;;) {
        uint32_t m = (uint32_t)((outIdx * 8) / 3);
        if ((int32_t)(m - (newest - inBase)) > 0) break;
        uint64_t absN = outIdx;
        outIdx++;
        if (histCount < kTaps) continue;
        int phase = (int)((absN * 8) % 3);
        float acc = 0.0f;
        int k = (histPos + kTaps - 1) % kTaps;
        for (int q = 0; q < kTaps; q++) {
          acc += taps[phase][q] * hist[k];
          k = (k + kTaps - 1) % kTaps;
        }
        if (blockLen == 0) blockIdx0 = absN;
        block[blockLen++] = acc;
        if (blockLen == 64) {
          if (sinkCb) sinkCb(block, 64, blockIdx0, cbCtx);
          blockLen = 0;
        }
      }
    }
  }
}

} // namespace

bool begin(void (*sink)(const float *, int, uint64_t, void *),
           void (*onReset)(void *), void *ctx) {
  sinkCb = sink;
  resetCb = onReset;
  cbCtx = ctx;
  makeTaps();

  // one regular read configures the pin's channel, attenuation and the RTC controller
  analogSetPinAttenuation(PIN_ADC, ADC_0db);
  analogRead(PIN_ADC);
  sar_periph_ctrl_adc_oneshot_power_acquire();
  adc_ll_set_controller(ADC_UNIT_2, ADC_LL_CTRL_ARB);

  hw_timer_t *timer = timerBegin(kTimerHz);
  if (!timer) return false;
  timerAttachInterrupt(timer, &adcIsr);
  // auto-reload lands one count after the alarm: period is alarm + 1 ticks
  timerAlarm(timer, kTimerHz / kAdcRate - 1, true, 0);

  xTaskCreatePinnedToCore(task, "capture", 4096, NULL, 10, NULL, 1);
  return true;
}

double outIndexToRaw(uint64_t n) {
  return (double)inBase + (double)n * 8.0 / 3.0 - kGroupDelayRaw;
}

uint64_t rawToEspUs(double rawIdx) {
  uint32_t raw[kAnchors];
  uint64_t us[kAnchors];
  uint32_t seq;
  do { // seqlock snapshot of all anchors
    uint32_t s1 = anchorSeq;
    for (int i = 0; i < kAnchors; i++) { raw[i] = anchorRaw[i]; us[i] = anchorUs[i]; }
    seq = anchorSeq;
    if (s1 == seq) break;
  } while (true);

  // newest anchor whose interval from its predecessor is the exact 256 ms
  int newest = (int)(seq - 1) & (kAnchors - 1);
  int pick = newest;
  for (int back = 0; back < kAnchors - 1; back++) {
    int cur = (newest - back) & (kAnchors - 1);
    int prev = (newest - back - 1) & (kAnchors - 1);
    if (raw[cur] - raw[prev] != kAnchorEvery) continue; // not consecutive (startup)
    int64_t dt = (int64_t)(us[cur] - us[prev]);
    int64_t want = (int64_t)kAnchorEvery * 1000000 / kAdcRate;
    if (dt > want - 100 && dt < want + 100) { pick = cur; break; }
  }
  // Signed: the peak typically lies ~1.4 s BEFORE the newest anchor. The ISR's
  // sample counter is 32 bits (it wraps every 74.6 h) while rawIdx keeps
  // counting: take the difference modulo 2^32.
  double delta = remainder(rawIdx - (double)raw[pick], 4294967296.0);
  int64_t deltaUs = (int64_t)(delta * (1000000.0 / kAdcRate));
  return (uint64_t)((int64_t)us[pick] + deltaUs);
}

bool timingBroken(double rawIdx) {
  if (!glitches) return false;
  uint32_t head = rawHead;
  return head - glitchRaw <= head - (uint32_t)(uint64_t)rawIdx;
}

Stats stats() {
  Stats s;
  s.badReads = badReads;
  s.glitches = glitches;
  s.rawMin = rawMin;
  s.rawMax = rawMax;
  return s;
}

} // namespace capture
