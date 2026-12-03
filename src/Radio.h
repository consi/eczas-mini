// SI4732-A10 setup for e-Czas reception: USB at 224.000 kHz (1 kHz below the
// 225 kHz carrier), AFC disabled (DSP_AFCDIS=1, otherwise the tone wanders),
// SSB patch upload. Thin wrapper over the PU2CLR SI4735 library.
#pragma once

#include <stdint.h>

namespace radio {

// Powers up the chip, uploads the SSB patch, tunes. Returns false if the chip
// does not answer or the patch fails to verify.
bool begin();

// SI4732 output volume 0..63 (ADC tap level), persisted by the caller.
void setVolume(uint8_t vol);
uint8_t volume();

// Silence the line output (the alarm drives that line itself meanwhile).
void setMute(bool on);

// Patch verified on the chip (0x9D29 for the full SSB patch, 0 = none).
uint16_t patchId();

// I2C address the chip answered on (0x11 or 0x63; 0 = not found).
uint8_t i2cAddress();

} // namespace radio
