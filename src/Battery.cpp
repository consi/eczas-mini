// Battery monitor: reads the battery voltage and converts it to a charge level for the display.
#include "Battery.h"
#include "Board.h"

#include <Arduino.h>
#include <math.h>

namespace battery {
namespace {

constexpr float kVoltsPerCount = 1.702f / 1000.0f; // divider and ADC scale at the default 11 dB range
constexpr float kExternalV = 4.3f;                 // no cell gives more than this: USB supplies the power
constexpr float kLevelV[3] = {3.68f, 3.78f, 3.88f}; // cell voltage at 25%, 50%, 75% charge
constexpr float kHystV = 0.02f;                    // hysteresis: the level changes only this far past a limit

float v = 0.0f;       // filtered voltage
int lvl = -1;         // charge level 0..3, -1 = not known
uint32_t lastMs = 0;  // millis() of the last reading
bool started = false;

// Returns the mean of n ADC readings, in volts.
float readV(int n) {
  uint32_t sum = 0;
  for (int i = 0; i < n; i++) sum += analogRead(PIN_VBAT);
  return (float)sum / n * kVoltsPerCount;
}

} // namespace

void tick() {
  uint32_t now = millis();
  if (started && now - lastMs < 2000) return;
  lastMs = now;
  // The first reading is the mean of 8 conversions. Each later reading is one conversion.
  // The ADC driver masks interrupts during a conversion. That delays the audio
  // sampling timer (src/Capture.cpp).
  if (!started) { started = true; v = readV(8); }
  else {
    float x = readV(1);
    // A step above 0.25 V means USB was connected or removed: use the new value immediately.
    // If not, move 1/4 of the way to the new value (low-pass filter).
    v = fabsf(x - v) > 0.25f ? x : v + 0.25f * (x - v);
  }
  // Set the first level directly. After that, change the level only past the hysteresis.
  if (lvl < 0) lvl = v > kLevelV[2] ? 3 : v > kLevelV[1] ? 2 : v > kLevelV[0] ? 1 : 0;
  while (lvl < 3 && v > kLevelV[lvl] + kHystV) lvl++;
  while (lvl > 0 && v < kLevelV[lvl - 1] - kHystV) lvl--;
}

float volts() { return v; }
int level() { return lvl < 0 ? 0 : lvl; }
bool external() { return v > kExternalV; }

} // namespace battery
