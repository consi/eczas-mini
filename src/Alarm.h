// Alarm clock: a few alarms in NVS, checked against local time once a minute,
// sounded through the speaker.
//
// Sound: the speaker amplifier is fed from the SI4732 line output, and the
// "1-pin mod" ties that line to IO11. While an alarm rings the SI4732 output is
// muted and the ESP32 drives the line itself with a 1-bit PDM stream (I2S
// peripheral, sigma-delta at ~2 MHz): clean sine beeps with soft edges instead
// of gated receiver noise. Reception pauses meanwhile; the clock runs on.
#pragma once

#include <stdint.h>
#include <time.h>

namespace alarmclock {

constexpr int kCount = 6;
enum Repeat : uint8_t { Daily, Weekdays, Weekend, Once, kRepeatCount };

struct Alarm {
  uint8_t hour, minute;
  uint8_t enabled;
  uint8_t repeat; // Repeat
};

void begin();
Alarm get(int i);
void set(int i, const Alarm &a); // saves

// Call often from one task. `local` is the current local time, or null while
// the clock is not set (alarms cannot fire then, a ringing one keeps ringing).
void tick(const struct tm *local);

bool ringing();
int ringingIndex(); // -1 for the sound test
void stop();
void test();        // ring until stopped (or the 5 minute limit)

// Loudness kVolumeMin..kVolumeMax, saved. setVolume while ringing applies at once.
constexpr uint8_t kVolumeMin = 1, kVolumeMax = 10;
uint8_t volume();
void setVolume(uint8_t v);

// Next alarm due within 24 h of `local`; false if none is enabled.
bool next(const struct tm *local, uint8_t &hour, uint8_t &minute);

} // namespace alarmclock
