#include "Alarm.h"
#include "Board.h"
#include "Eczas.h"
#include "Prefs.h"
#include "Radio.h"

#include <Arduino.h>
#include <driver/gpio.h>
#include <driver/i2s_pdm.h>
#include <driver/rtc_io.h>
#include <math.h>

namespace alarmclock {
namespace {

Alarm alarms[kCount];
bool isRinging = false;
int ringIdx = -1;
uint32_t ringStart = 0;
int32_t lastMinuteKey = -1;
uint8_t vol = 7;
bool muted = false;       // receiver muted and reception paused for the sound
uint32_t resumeAt = 0;

// ---- sound ----
constexpr int kRate = 16000;
volatile bool soundRun = false;   // ask the sound task to play / to finish
volatile bool soundAlive = false; // the task exists
volatile uint8_t soundVol = 7;

// Four beeps and a pause per second, alternating two pitches. Each beep is a
// sine with 8 ms raised-cosine edges: no clicks, no square-wave harshness.
float beepEnvelope(int n, int &pitch) { // n: sample within the 1 s pattern
  const int on = kRate * 110 / 1000, period = kRate * 160 / 1000, edge = kRate * 8 / 1000;
  int k = n / period, r = n % period;
  pitch = k & 1;
  if (k >= 4 || r >= on) return 0.0f;
  if (r < edge) return 0.5f - 0.5f * cosf((float)M_PI * r / edge);
  if (r >= on - edge) return 0.5f - 0.5f * cosf((float)M_PI * (on - r) / edge);
  return 1.0f;
}

void soundTask(void *) {
  const gpio_num_t pin = (gpio_num_t)PIN_ADC;
  i2s_chan_handle_t tx = nullptr;
  i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  cc.auto_clear = true;
  i2s_pdm_tx_config_t pc = {};
  pc.clk_cfg = I2S_PDM_TX_CLK_DEFAULT_CONFIG(kRate);
  pc.slot_cfg = I2S_PDM_TX_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO);
  pc.gpio_cfg.clk = I2S_GPIO_UNUSED;
  pc.gpio_cfg.dout = pin;

  rtc_gpio_deinit(pin); // the pin is the ADC input the rest of the time
  bool ok = i2s_new_channel(&cc, &tx, nullptr) == ESP_OK;
  ok = ok && i2s_channel_init_pdm_tx_mode(tx, &pc) == ESP_OK;
  ok = ok && i2s_channel_enable(tx) == ESP_OK;
  if (ok) {
    gpio_set_drive_capability(pin, GPIO_DRIVE_CAP_0); // the SI4732 output is on the same line
    static int16_t buf[256];
    const float w[2] = {2.0f * (float)M_PI * 1976.0f / kRate, 2.0f * (float)M_PI * 2637.0f / kRate};
    float phase = 0.0f, gain = 0.0f;
    int n = 0;
    uint32_t total = 0;
    bool ampOn = false;
    for (;;) {
      bool run = soundRun;
      // loudness follows the setting, starts gently and reaches it in 4 s
      float v = soundVol / 10.0f;
      float target = run ? 0.9f * v * v * (total < 4u * kRate ? 0.35f + 0.65f * total / (4.0f * kRate) : 1.0f) : 0.0f;
      for (int i = 0; i < 256; i++) {
        gain += (target - gain) * 0.002f;
        int pitch;
        float env = beepEnvelope(n, pitch);
        phase += w[pitch];
        if (phase > 2.0f * (float)M_PI) phase -= 2.0f * (float)M_PI;
        if (env == 0.0f) phase = 0.0f;
        buf[i] = (int16_t)(32000.0f * gain * env * sinf(phase));
        if (++n >= kRate) n = 0;
        total++;
      }
      size_t done = 0;
      i2s_channel_write(tx, buf, sizeof(buf), &done, pdMS_TO_TICKS(200));
      if (!ampOn && total > kRate / 20) { digitalWrite(PIN_AMP_EN, HIGH); ampOn = true; } // line settled at mid level
      if (!run && gain < 0.002f) break;
    }
  }
  digitalWrite(PIN_AMP_EN, LOW);
  vTaskDelay(pdMS_TO_TICKS(30));
  if (tx) {
    i2s_channel_disable(tx);
    i2s_del_channel(tx);
  }
  // back to an analog input
  gpio_set_direction(pin, GPIO_MODE_DISABLE);
  rtc_gpio_init(pin);
  rtc_gpio_set_direction(pin, RTC_GPIO_MODE_DISABLED);
  rtc_gpio_pullup_dis(pin);
  rtc_gpio_pulldown_dis(pin);
  soundAlive = false; // tick() unmutes the receiver (I2C belongs to the UI task)
  vTaskDelete(nullptr);
}

constexpr uint32_t kRingLimitMs = 5UL * 60UL * 1000UL;

void save() {
  Preferences p;
  if (prefs::open(p, false)) { p.putBytes("alarms", alarms, sizeof(alarms)); p.end(); }
}

bool dayMatches(uint8_t repeat, int wday) { // wday: 0 = Sunday
  if (repeat == Weekdays) return wday >= 1 && wday <= 5;
  if (repeat == Weekend) return wday == 0 || wday == 6;
  return true;
}

void start(int idx) {
  if (!isRinging) {
    while (soundAlive) delay(5); // the previous ring is still fading out
    eczas::setPaused(true);
    if (!muted) radio::setMute(true);
    muted = true;
    resumeAt = 0;
    soundVol = vol;
    soundRun = true;
    soundAlive = true;
    xTaskCreatePinnedToCore(soundTask, "alarm", 4096, nullptr, 5, nullptr, 1);
  }
  isRinging = true;
  ringIdx = idx;
  ringStart = millis();
}

} // namespace

void begin() {
  for (int i = 0; i < kCount; i++) alarms[i] = Alarm{7, 0, 0, Daily};
  Preferences p;
  if (prefs::open(p)) {
    if (p.getBytesLength("alarms") == sizeof(alarms)) p.getBytes("alarms", alarms, sizeof(alarms));
    int v = p.getInt("alvol", 7);
    vol = (uint8_t)(v < kVolumeMin ? kVolumeMin : v > kVolumeMax ? kVolumeMax : v);
    p.end();
  }
  for (int i = 0; i < kCount; i++) { // never trust stored bytes
    if (alarms[i].hour > 23) alarms[i].hour = 7;
    if (alarms[i].minute > 59) alarms[i].minute = 0;
    if (alarms[i].repeat >= kRepeatCount) alarms[i].repeat = Daily;
    alarms[i].enabled = alarms[i].enabled ? 1 : 0;
  }
}

Alarm get(int i) { return alarms[i]; }

void set(int i, const Alarm &a) {
  alarms[i] = a;
  save();
}

void tick(const struct tm *local) {
  if (local) {
    int32_t key = local->tm_yday * 1440 + local->tm_hour * 60 + local->tm_min;
    if (key != lastMinuteKey) {
      bool first = lastMinuteKey < 0;
      lastMinuteKey = key;
      // A minute that was already running when the clock got set still counts,
      // but only in its first half: no surprise alarm from a late lock.
      if (!first || local->tm_sec < 30) {
        bool changed = false;
        for (int i = 0; i < kCount; i++) {
          Alarm &a = alarms[i];
          if (!a.enabled || a.hour != local->tm_hour || a.minute != local->tm_min) continue;
          if (!dayMatches(a.repeat, local->tm_wday)) continue;
          start(i);
          if (a.repeat == Once) { a.enabled = 0; changed = true; }
        }
        if (changed) save();
      }
    }
  }

  if (isRinging) {
    uint32_t el = millis() - ringStart;
    if (el > kRingLimitMs) stop();
  } else if (muted && !soundAlive) {
    // the sound has faded out and the pin is an input again
    if (!resumeAt) { radio::setMute(false); resumeAt = millis() + 150; }
    else if ((int32_t)(millis() - resumeAt) >= 0) { eczas::setPaused(false); muted = false; resumeAt = 0; }
  }
}

bool ringing() { return isRinging; }
int ringingIndex() { return ringIdx; }

void stop() {
  if (!isRinging) return;
  isRinging = false;
  soundRun = false; // the sound task fades out, frees the pin and resumes reception
}

uint8_t volume() { return vol; }

void setVolume(uint8_t v) {
  vol = v < kVolumeMin ? kVolumeMin : v > kVolumeMax ? kVolumeMax : v;
  soundVol = vol;
  prefs::putInt("alvol", vol);
}

void test() { start(-1); }

bool next(const struct tm *local, uint8_t &hour, uint8_t &minute) {
  int nowMin = local->tm_hour * 60 + local->tm_min;
  int best = -1;
  for (int i = 0; i < kCount; i++) {
    const Alarm &a = alarms[i];
    if (!a.enabled) continue;
    int at = a.hour * 60 + a.minute;
    int delta = at - nowMin;
    int wday = local->tm_wday;
    if (delta <= 0) { delta += 1440; wday = (wday + 1) % 7; }
    if (!dayMatches(a.repeat, wday)) continue;
    if (best < 0 || delta < best) { best = delta; hour = a.hour; minute = a.minute; }
  }
  return best >= 0;
}

} // namespace alarmclock
