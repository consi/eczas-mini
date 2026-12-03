#include "Battery.h"
#include "Board.h"

#include <Arduino.h>
#include <math.h>

namespace battery {
namespace {

constexpr float kVoltsPerCount = 1.702f / 1000.0f; // divider and ADC scale at the default 11 dB range
constexpr float kExternalV = 4.3f;                 // above any cell voltage: USB power
constexpr float kLevelV[3] = {3.68f, 3.78f, 3.88f}; // 25%, 50%, 75%
constexpr float kHystV = 0.02f;

float v = 0.0f;
int lvl = -1;
uint32_t lastMs = 0;
bool started = false;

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
  // One conversion per reading: the ADC driver masks interrupts while it
  // converts, which delays the audio sampling timer (src/Capture.cpp).
  if (!started) { started = true; v = readV(8); }
  else {
    float x = readV(1);
    // plugging or unplugging USB moves the voltage at once: follow it
    v = fabsf(x - v) > 0.25f ? x : v + 0.25f * (x - v);
  }
  if (lvl < 0) lvl = v > kLevelV[2] ? 3 : v > kLevelV[1] ? 2 : v > kLevelV[0] ? 1 : 0;
  while (lvl < 3 && v > kLevelV[lvl] + kHystV) lvl++;
  while (lvl > 0 && v < kLevelV[lvl - 1] - kHystV) lvl--;
}

float volts() { return v; }
int level() { return lvl < 0 ? 0 : lvl; }
bool external() { return v > kExternalV; }

} // namespace battery
