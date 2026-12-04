// Alarm clock: the alarm list, the check against the local time, and the beep sound.
// A separate task makes the sound on the audio line (IO11). Alarm.h gives the overview.
#include "Alarm.h"
#include "Board.h"
#include "Discipline.h"
#include "Eczas.h"
#include "Prefs.h"
#include "Radio.h"

#include <Arduino.h>
#include <driver/gpio.h>
#include <driver/i2s_pdm.h>
#include <driver/rtc_io.h>
#include <esp_timer.h>
#include <math.h>

namespace alarmclock {
namespace {

Alarm alarms[kCount];
bool isRinging = false;
int ringIdx = -1;            // alarm that rings; -1 for the sound test
uint32_t ringStart = 0;      // millis() at the start of the ring
int32_t lastSod = -1;        // second of the day at the last check; -1 before the first check
uint8_t vol = 7;
bool muted = false;       // the SI4732 output is muted and reception is paused for the sound
uint32_t resumeAt = 0;    // millis() time to resume reception; 0 when not set

// ---- sound ----
constexpr int kRate = 16000; // audio samples in one second
// The flags below go between the sound task and the task that calls tick().
volatile bool soundRun = false;   // true: the sound task plays; false: the sound task must stop
volatile bool soundAlive = false; // the sound task exists
volatile bool soundSlotted = false; // true: one burst after each time frame, reception continues
volatile uint8_t soundVol = 7;

// A burst is four beeps. The beeps alternate between two pitches.
// A beep is 110 ms of sine each 160 ms. The 8 ms raised-cosine edges prevent clicks.
// All lengths are in samples.
constexpr int kBeepOn = kRate * 110 / 1000, kBeepPeriod = kRate * 160 / 1000, kBeepEdge = kRate * 8 / 1000;
constexpr int kBurstLen = 3 * kBeepPeriod + kBeepOn; // from the start of beep 1 to the end of beep 4

// Return the beep amplitude (0 to 1) at sample n of the burst. Set `pitch` to 0 or 1.
float beepEnvelope(int n, int &pitch) { // n: sample number from the start of the burst
  int k = n / kBeepPeriod, r = n % kBeepPeriod;
  pitch = k & 1;
  if (k >= 4 || r >= kBeepOn) return 0.0f;
  if (r < kBeepEdge) return 0.5f - 0.5f * cosf((float)M_PI * r / kBeepEdge);
  if (r >= kBeepOn - kBeepEdge) return 0.5f - 0.5f * cosf((float)M_PI * (kBeepOn - r) / kBeepEdge);
  return 1.0f;
}

// Slot length and burst start, in microseconds. Time 0 is the moment when the first
// bit of the frame comes to the audio line. The demodulator needs the audio up to 1.95 s.
// The samples come to the demodulator up to 30 ms late, thus the burst can start at 2.00 s.
// The burst and the return of the pin use 0.82 s. The receiver then has 0.18 s to become stable.
// The SI4732 output is muted during the burst.
constexpr int64_t kSlotUs = 3000000, kBurstAtUs = 2000000;

// Return the time in microseconds until the next burst can start.
int64_t untilBurstUs() {
  uint64_t now = (uint64_t)esp_timer_get_time();
  if (discipline::state() == discipline::State::Searching) return 0; // the slot times are not known
  // Position in the slot: UTC time minus tauUs() (calibration and propagation delay).
  int64_t inSlot = ((int64_t)now + discipline::offsetAtUs(now) - eczas::tauUs()) % kSlotUs;
  if (inSlot < 0) inSlot += kSlotUs;
  int64_t wait = kBurstAtUs - inSlot;
  if (wait < -20000) wait += kSlotUs; // too late for this slot: use the next slot
  return wait < 0 ? 0 : wait;
}

// Make the audio pin a PDM output of the I2S peripheral. Return null if this fails.
// PDM: a fast 1-bit stream; the average level of the stream is the audio signal.
i2s_chan_handle_t pdmOpen() {
  const gpio_num_t pin = (gpio_num_t)PIN_ADC;
  i2s_chan_handle_t tx = nullptr;
  i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  cc.auto_clear = true;
  i2s_pdm_tx_config_t pc = {};
  pc.clk_cfg = I2S_PDM_TX_CLK_DEFAULT_CONFIG(kRate);
  pc.slot_cfg = I2S_PDM_TX_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO);
  pc.gpio_cfg.clk = I2S_GPIO_UNUSED;
  pc.gpio_cfg.dout = pin;

  rtc_gpio_deinit(pin);
  bool ok = i2s_new_channel(&cc, &tx, nullptr) == ESP_OK;
  ok = ok && i2s_channel_init_pdm_tx_mode(tx, &pc) == ESP_OK;
  ok = ok && i2s_channel_enable(tx) == ESP_OK;
  if (ok) {
    gpio_set_drive_capability(pin, GPIO_DRIVE_CAP_0); // weakest drive: the SI4732 output is on the same line
    return tx;
  }
  if (tx) i2s_del_channel(tx);
  return nullptr;
}

// Set the amplifier to off, stop the PDM output and make the pin an analog input again.
void pdmClose(i2s_chan_handle_t tx) {
  const gpio_num_t pin = (gpio_num_t)PIN_ADC;
  digitalWrite(PIN_AMP_EN, LOW);
  vTaskDelay(pdMS_TO_TICKS(30));
  if (tx) {
    i2s_channel_disable(tx);
    i2s_del_channel(tx);
  }
  gpio_set_direction(pin, GPIO_MODE_DISABLE);
  rtc_gpio_init(pin);
  rtc_gpio_set_direction(pin, RTC_GPIO_MODE_DISABLED);
  rtc_gpio_pullup_dis(pin);
  rtc_gpio_pulldown_dis(pin);
}

// Play beeps until soundRun is false, or play one burst if `oneBurst` is true.
// `total` counts the beep samples of the full ring. The volume starts at 35 % of the
// setting and increases to 100 % in 16 beeps (kRampLen samples).
constexpr uint32_t kRampLen = 16u * kBeepOn;
void play(i2s_chan_handle_t tx, bool oneBurst, uint32_t &total) {
  static int16_t buf[256];
  // Phase step for each sample of the two pitches: 1976 Hz and 2637 Hz.
  const float w[2] = {2.0f * (float)M_PI * 1976.0f / kRate, 2.0f * (float)M_PI * 2637.0f / kRate};
  const int lead = kRate / 20; // 50 ms of silence first: the line goes to mid level before the amplifier is on
  float phase = 0.0f, gain = 0.0f;
  int n = -lead;
  bool ampOn = false;
  for (;;) {
    bool run = soundRun && !(oneBurst && n >= kBurstLen);
    float v = soundVol / 10.0f;
    // Gain target: the square of the volume setting, times the start ramp. 0 when the sound stops.
    float target = run ? 0.9f * v * v * (total < kRampLen ? 0.35f + 0.65f * total / (float)kRampLen : 1.0f) : 0.0f;
    // Fill one buffer of 256 samples. The gain moves slowly to the target, without steps.
    for (int i = 0; i < 256; i++) {
      gain += (target - gain) * 0.002f;
      int pitch = 0;
      float env = n >= 0 ? beepEnvelope(n, pitch) : 0.0f;
      phase += w[pitch];
      if (phase > 2.0f * (float)M_PI) phase -= 2.0f * (float)M_PI;
      if (env == 0.0f) phase = 0.0f;
      else total++;
      buf[i] = (int16_t)(32000.0f * gain * env * sinf(phase));
      if (++n >= kRate && !oneBurst) n = 0; // continuous sound: the burst starts again each second
    }
    size_t done = 0;
    i2s_channel_write(tx, buf, sizeof(buf), &done, pdMS_TO_TICKS(200));
    if (!ampOn && n >= 0) { digitalWrite(PIN_AMP_EN, HIGH); ampOn = true; }
    // One burst: add 120 ms of silence, because the driver buffer still holds sound.
    // Continuous sound: stop when the gain is almost 0.
    if (!run && (oneBurst ? n >= kBurstLen + kRate * 120 / 1000 : gain < 0.002f)) break;
  }
}

// The sound task. It plays continuous sound, or one burst in each slot, until soundRun is false.
void soundTask(void *) {
  uint32_t total = 0;
  if (!soundSlotted) {
    i2s_chan_handle_t tx = pdmOpen();
    if (tx) play(tx, false, total);
    pdmClose(tx);
  } else {
    while (soundRun) {
      // Wait for the burst time. Sleep in short steps when the time is near.
      int64_t wait = untilBurstUs();
      if (wait > 15000) { vTaskDelay(pdMS_TO_TICKS(wait > 60000 ? 50 : 5)); continue; }
      uint64_t t0 = (uint64_t)esp_timer_get_time();
      // Blank: the demodulator gets silence while this task drives the pin.
      // Mute the SI4732 output for the burst. If not, the receiver audio mixes with the
      // beeps on the shared line and the sound is rough.
      eczas::setBlank(true);
      radio::setMute(true);
      i2s_chan_handle_t tx = pdmOpen();
      if (tx) play(tx, true, total);
      pdmClose(tx);
      radio::setMute(false);
      vTaskDelay(pdMS_TO_TICKS(50)); // the receiver has the line again: wait until it is stable
      eczas::setBlank(false);
      // Wait 1.5 s, to prevent two bursts in one slot.
      // If the slot times are not known, wait one full slot (3 s) from the burst start.
      while (soundRun && (uint64_t)esp_timer_get_time() - t0 < 1500000ULL) vTaskDelay(pdMS_TO_TICKS(20));
      if (discipline::state() == discipline::State::Searching)
        while (soundRun && (uint64_t)esp_timer_get_time() - t0 < (uint64_t)kSlotUs) vTaskDelay(pdMS_TO_TICKS(20));
    }
  }
  soundAlive = false; // tick() removes the mute: only the UI task can use the I2C bus
  vTaskDelete(nullptr);
}

constexpr uint32_t kRingLimitMs = 5UL * 60UL * 1000UL; // a ring stops after 5 minutes

// Save all alarms to NVS.
void save() {
  Preferences p;
  if (prefs::open(p, false)) { p.putBytes("alarms", alarms, sizeof(alarms)); p.end(); }
}

// Return true if an alarm with this repeat mode rings on this day of the week.
bool dayMatches(uint8_t repeat, int wday) { // wday: 0 = Sunday
  if (repeat == Weekdays) return wday >= 1 && wday <= 5;
  if (repeat == Weekend) return wday == 0 || wday == 6;
  return true;
}

// Start the ring for alarm `idx` (-1: sound test). If a ring is active, only change the index
// and start the 5 minute limit again.
void start(int idx) {
  if (!isRinging) {
    while (soundAlive) delay(5); // wait until the sound task of the last ring ends
    // Locked clock: one burst after each time frame, reception continues.
    // Other states: continuous sound; pause reception and mute the SI4732 output.
    soundSlotted = discipline::state() == discipline::State::Locked;
    if (!soundSlotted) {
      eczas::setPaused(true);
      if (!muted) radio::setMute(true);
      muted = true;
    }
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
  for (int i = 0; i < kCount; i++) alarms[i] = Alarm{7, 0, 0, Daily, 0};
  Preferences p;
  if (prefs::open(p)) {
    size_t len = p.getBytesLength("alarms");
    if (len == sizeof(alarms)) p.getBytes("alarms", alarms, sizeof(alarms));
    else if (len == kCount * 4) { // old format: four bytes for each alarm, without the second
      uint8_t old[kCount * 4];
      p.getBytes("alarms", old, sizeof(old));
      for (int i = 0; i < kCount; i++) alarms[i] = Alarm{old[4 * i], old[4 * i + 1], old[4 * i + 2], old[4 * i + 3], 0};
    }
    int v = p.getInt("alvol", 7);
    vol = (uint8_t)(v < kVolumeMin ? kVolumeMin : v > kVolumeMax ? kVolumeMax : v);
    p.end();
  }
  for (int i = 0; i < kCount; i++) { // stored bytes can be bad: replace values out of range
    if (alarms[i].hour > 23) alarms[i].hour = 7;
    if (alarms[i].minute > 59) alarms[i].minute = 0;
    if (alarms[i].second > 59) alarms[i].second = 0;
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
    int32_t sod = local->tm_hour * 3600 + local->tm_min * 60 + local->tm_sec;
    if (sod != lastSod) {
      // `gone`: the number of seconds to examine, back from this second. Usually this is 1.
      // If the loop missed up to 30 seconds, all of them are examined.
      // At the first check, the last 30 seconds are examined. Thus an alarm that became
      // due a moment before the clock was set still rings.
      // After a larger time jump, only this second is examined.
      int32_t gone = lastSod < 0 ? 30 : ((sod - lastSod) % 86400 + 86400) % 86400;
      if (gone > 30) gone = 1;
      lastSod = sod;
      bool changed = false;
      for (int i = 0; i < kCount; i++) {
        Alarm &a = alarms[i];
        if (!a.enabled) continue;
        int32_t at = a.hour * 3600 + a.minute * 60 + a.second;
        int32_t ago = ((sod - at) % 86400 + 86400) % 86400; // seconds since the alarm time
        if (ago >= gone) continue;
        int wday = at > sod ? (local->tm_wday + 6) % 7 : local->tm_wday; // the alarm time was yesterday
        if (!dayMatches(a.repeat, wday)) continue;
        start(i);
        if (a.repeat == Once) { a.enabled = 0; changed = true; }
      }
      if (changed) save();
    }
  }

  // Stop a ring at the time limit. After continuous sound, start reception again.
  if (isRinging) {
    uint32_t el = millis() - ringStart;
    if (el > kRingLimitMs) stop();
  } else if (muted && !soundAlive) {
    // The sound task ended and the pin is an input again.
    // Remove the mute first. Resume reception 150 ms later.
    if (!resumeAt) { radio::setMute(false); resumeAt = millis() + 150; }
    else if ((int32_t)(millis() - resumeAt) >= 0) { eczas::setPaused(false); muted = false; resumeAt = 0; }
  }
}

bool ringing() { return isRinging; }
int ringingIndex() { return ringIdx; }

void stop() {
  if (!isRinging) return;
  isRinging = false;
  soundRun = false; // the sound task ends the sound and releases the pin; tick() does the rest
}

uint8_t volume() { return vol; }

void setVolume(uint8_t v) {
  vol = v < kVolumeMin ? kVolumeMin : v > kVolumeMax ? kVolumeMax : v;
  soundVol = vol;
  prefs::putInt("alvol", vol);
}

void test() { start(-1); }

bool next(const struct tm *local, uint8_t &hour, uint8_t &minute, uint8_t &second) {
  // For each enabled alarm, calculate the seconds until it rings. Keep the smallest value.
  int now = local->tm_hour * 3600 + local->tm_min * 60 + local->tm_sec;
  int best = -1;
  for (int i = 0; i < kCount; i++) {
    const Alarm &a = alarms[i];
    if (!a.enabled) continue;
    int delta = a.hour * 3600 + a.minute * 60 + a.second - now;
    int wday = local->tm_wday;
    // An alarm time that is not after `now` is for tomorrow.
    if (delta <= 0) { delta += 86400; wday = (wday + 1) % 7; }
    if (!dayMatches(a.repeat, wday)) continue;
    if (best < 0 || delta < best) { best = delta; hour = a.hour; minute = a.minute; second = a.second; }
  }
  return best >= 0;
}

} // namespace alarmclock
