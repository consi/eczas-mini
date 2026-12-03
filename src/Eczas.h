// e-Czas service: wires capture -> demodulator -> frame decoder -> discipline.
// Owns the receiver-delay settings and the reception statistics.
#pragma once

#include <stdint.h>
#include "Frame.h"

namespace eczas {

void begin();

// Receiver delay (spec sec. 5.1, tau_odb) = device calibration + propagation.
//   calibration: delay of this unit (SI4732 DSP, audio path), microseconds;
//                measured once against NTP, see tools/verify_time.py
//   propagation: light time from the transmitter in Solec Kujawski (JO93DA) to
//                the Maidenhead locator set by the user
void setCalUs(int32_t us);
int32_t calUs();
bool setLocator(const char *loc); // 6 characters, e.g. "JN99MT"; false if not valid
const char *locator();
int32_t propUs();
float distanceKm();
int32_t tauUs();                  // calibration + propagation
void setTauUs(int32_t us);        // sets the calibration so that the total is `us`

// Limits of the device calibration, microseconds (serial commands, UI editor).
constexpr int32_t kCalMinUs = -50000, kCalMaxUs = 100000;
// The ground wave travels at the speed of light: km per microsecond.
constexpr double kKmPerUs = 0.299792458;

float locatorDistanceKm(const char *loc); // < 0 if not valid

// Stop feeding the demodulator while something else drives the audio pin.
void setPaused(bool paused);

struct Stats {
  uint32_t framesOk;    // decoded (sync, RS, CRC all good)
  uint32_t framesAided; // too noisy to decode, but matched the predicted frame
  uint32_t framesBad;   // e-Czas frames (sync word seen) that failed 101/RS/CRC/age
  uint32_t framesOther; // RSM frames and noise triggers: not e-Czas, not errors
  float lastPeak;       // correlator amplitude A of the last frame, degrees
  float lastMatch;      // correlation of the last aided frame with its prediction, 0..1
  float marginDb;       // decision margin of the last decoded frames
  float toneHz;
  float snrDb;          // live carrier-to-noise ratio, noise in 50 Hz
  float coherence;      // carrier coherence 0..1 (near 1 = clean carrier)
  uint32_t retunes;     // tone searches so far
  uint32_t signalAgeS;  // seconds since a frame passed sync+marker (UINT32_MAX = never)
  uint8_t lastRsCorr;
  uint8_t tz0, tz1, ls, lss, tzc, sk0, sk1; // raw status bits of the last frame
};
Stats stats();

// Signal quality for people: how many of the transmitted time frames arrive.
// About a quarter of the 3 s slots carry one (the rest is other traffic).
//   0 no signal, 1 carrier only, 2 weak, 3 fair, 4 good, 5 excellent
int quality();
const char *qualityName(int q);

// Reception history, 30 s per bin, oldest first, the last entry is the bin in
// progress. good = frames used for the clock, bad = e-Czas frames lost to noise.
constexpr int kHistoryBins = 60;
constexpr int kHistoryBinS = 30;
void history(uint8_t good[kHistoryBins], uint8_t bad[kHistoryBins]);

} // namespace eczas
