// Alarm clock of the ats-mini. It keeps 6 alarms in NVS (flash storage for settings).
// It compares the alarms with the local time each second and makes beeps in the speaker.
//
// Sound: the SI4732 line output feeds the speaker amplifier. The "1-pin mod" connects
// this audio line to IO11. For the beeps, the ESP32 drives the audio line with the I2S
// peripheral. The output is PDM (a 1-bit stream at about 2 MHz) and makes sine beeps.
//
// The audio line cannot carry the beeps and the time signal together. A time frame
// fills the first 1.92 s of each 3 s slot. When the clock is locked, the firmware knows
// the slot times. Then each slot gets one burst of beeps after the frame, and IO11 is an
// input again before the next frame. Thus reception continues during the alarm.
// When the clock is not locked, the beeps are continuous. The SI4732 output is muted
// and reception stops until the sound ends.
#pragma once

#include <stdint.h>
#include <time.h>

namespace alarmclock {

constexpr int kCount = 6; // number of alarms
// The days on which an alarm rings. Once: the alarm rings one time, then it goes off.
enum Repeat : uint8_t { Daily, Weekdays, Weekend, Once, kRepeatCount };

// One alarm. The time is local time. The struct is saved to NVS as raw bytes.
struct Alarm {
  uint8_t hour, minute;
  uint8_t enabled;
  uint8_t repeat; // a Repeat value
  uint8_t second;
};

// Load the alarms and the volume from NVS. Call this one time at start.
void begin();
Alarm get(int i);
void set(int i, const Alarm &a); // also saves all alarms to NVS

// Call this often, always from the same task. `local` is the local time now.
// Give null when the clock is not set. Then no alarm starts, but a ringing alarm continues.
void tick(const struct tm *local);

bool ringing();
int ringingIndex(); // index of the last alarm that started; -1 for the sound test
void stop();
void test();        // sound test: ring until stop() or until the 5 minute limit

// Volume from kVolumeMin to kVolumeMax. setVolume() saves it and also changes a ringing alarm.
constexpr uint8_t kVolumeMin = 1, kVolumeMax = 10;
uint8_t volume();
void setVolume(uint8_t v);

// Give the time of the first alarm in the 24 h after `local`. Return false if there is none.
bool next(const struct tm *local, uint8_t &hour, uint8_t &minute, uint8_t &second);

} // namespace alarmclock
