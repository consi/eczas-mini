// Selects the radio link in use: none, Bluetooth or WiFi. Only one link operates at a time.
// Thus the two links do not share the antenna, and at most one of them disturbs the audio ADC.
// The mode is saved in NVS (flash storage for settings).
#pragma once

#include <stdint.h>

namespace conn {

// kCount is the number of modes. It is not a mode.
enum class Mode : uint8_t { Off, Bluetooth, Wifi, kCount };

void begin();          // Loads the mode and starts that link. Call this one time at start.
Mode mode();
void setMode(Mode m);  // Saves the mode. Stops the old link and starts the new link.

} // namespace conn
