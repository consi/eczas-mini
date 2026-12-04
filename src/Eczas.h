// e-Czas service: connects capture -> demodulator -> frame decoder -> discipline.
// Capture supplies the audio samples. Discipline sets the clock from the decoded frames.
// This file also holds the receiver delay settings and the reception statistics.
#pragma once

#include <stdint.h>
#include "Frame.h"

namespace eczas {

// Call this one time at start. It loads the settings and starts the capture.
void begin();

// Receiver delay (spec sec. 5.1, tau_odb) = calibration + propagation, in microseconds.
//   calibration: the delay of this ats-mini (SI4732 DSP, audio path).
//                Measure it one time against NTP, see tools/verify_time.py.
//   propagation: the travel time of the radio wave from the transmitter in Solec Kujawski
//                (JO93DA) to the Maidenhead locator (grid square code) that the user sets.
void setCalUs(int32_t us);
int32_t calUs();
bool setLocator(const char *loc); // 6 characters, example "JN99MT"; false if not valid
const char *locator();
void position(double &lat, double &lon); // the centre of the locator square, degrees (north, east)
int32_t propUs();
float distanceKm();
int32_t tauUs();                  // calibration + propagation
void setTauUs(int32_t us);        // sets the calibration to make the total equal to `us`

// Limits of the calibration, in microseconds. The serial commands and the UI editor use them.
constexpr int32_t kCalMinUs = -50000, kCalMaxUs = 100000;
// The ground wave moves at the speed of light. Unit: km for each microsecond.
constexpr double kKmPerUs = 0.299792458;

float locatorDistanceKm(const char *loc); // km from the transmitter; < 0 if not valid

// Pause: the demodulator gets no samples. Use it while other code drives the audio pin.
void setPaused(bool paused);
// Blank: the demodulator gets silence. Use it for a fraction of a second.
// The sample count, the tone tracking and the search for the predicted frame continue.
void setBlank(bool blank);

// Reception statistics. toneHz is the audio frequency of the carrier.
// lastRsCorr is the number of symbols that Reed-Solomon (RS) corrected in the last frame.
struct Stats {
  uint32_t framesOk;    // decoded frames (sync, RS and CRC are all good)
  uint32_t framesAided; // frames with too much noise to decode that matched the predicted frame
  uint32_t framesBad;   // e-Czas frames (sync word found) that failed the 101, RS, CRC or age check
  uint32_t framesOther; // RSM frames and noise triggers: not e-Czas, not errors
  float lastPeak;       // correlator amplitude A of the last frame, degrees
  float lastMatch;      // correlation of the last aided frame with its prediction, 0..1
  float marginDb;       // decision margin of the decoded frames, a moving average, dB
  float toneHz;
  float snrDb;          // live ratio of carrier power to noise power, noise in 50 Hz
  float coherence;      // carrier coherence 0..1 (near 1 = clean carrier)
  uint32_t retunes;     // number of tone searches
  uint32_t signalAgeS;  // seconds since a frame passed the sync and 101 checks (UINT32_MAX = never)
  uint8_t lastRsCorr;
  uint8_t tz0, tz1, ls, lss, tzc, sk0, sk1; // raw status bits of the last frame
};
Stats stats();

// Signal quality for the user. It shows how many of the transmitted time frames arrive.
// About one in four of the 3 s slots contains a time frame. The other slots contain other traffic.
//   0 no signal, 1 carrier only, 2 weak, 3 fair, 4 good, 5 excellent
int quality();
const char *qualityName(int q);

// Reception history. Each bin is 30 s. The oldest bin is first. The last bin is in progress.
// good = frames used for the clock, bad = e-Czas frames lost to noise.
constexpr int kHistoryBins = 60;
constexpr int kHistoryBinS = 30;
void history(uint8_t good[kHistoryBins], uint8_t bad[kHistoryBins]);

} // namespace eczas
