// SI4732-A10 radio chip setup for e-Czas reception. The chip receives in USB (upper
// sideband) mode at 224.000 kHz, 1 kHz below the 225 kHz carrier. AFC (automatic frequency
// control) is off (DSP_AFCDIS=1), because AFC moves the tone. SSB needs a patch upload.
// This is a thin wrapper around the PU2CLR SI4735 library.
#pragma once

#include <stdint.h>

namespace radio {

// Powers up the chip, uploads the SSB patch and tunes the chip.
// Returns false if the chip does not answer or the patch is not on the chip.
bool begin();

// Sets the SI4732 output volume, 0..63. This is the signal level at the ADC.
// The caller saves the value.
void setVolume(uint8_t vol);
uint8_t volume();

// Mutes the line output of the chip. The alarm does this when it drives that line itself.
void setMute(bool on);

// Returns the patch ID that the chip reports (0x9D29 for the full SSB patch, 0 = no patch).
uint16_t patchId();

// Returns the I2C address where the chip answered (0x11 or 0x63, 0 = not found).
uint8_t i2cAddress();

} // namespace radio
