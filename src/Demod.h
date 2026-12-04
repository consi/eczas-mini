// e-Czas demodulator: changes 6 kHz audio samples into 96-bit frames (spec sec. 4).
// Portable C++ (no Arduino dependencies). Eczas.cpp feeds the samples and gets the frames.
//
// The signal chain:
//   1. Tone search: an FFT of 8192 samples finds the carrier, a tone in the audio.
//   2. Mixer: a complex multiplication moves the tone to 0 Hz.
//   3. Channel filter H1: 120 taps, low-pass 50 Hz at 6 kHz. Its output rate is 500 Hz (1 of 12).
//   4. Differential detector: it compares each sample with the sample one bit (20 ms) before.
//   5. Offset removal: it subtracts the mean phase step, which a small tone error causes.
//   6. Filter H2: 10 taps at 500 Hz. Its output is the bump stream y.
//      A bump is a short phase pulse at each bit change: positive for 0 to 1, negative for 1 to 0.
//   7. Frame search: a correlator compares y with the 22 bit changes of the sync pattern.
//   8. Bit decisions: the coherent method sums the bumps and compares the sum with a midline.
//      The spec method (threshold A/2 with hysteresis) gives a second set of bits.
//
// Tone tracking: the SI4732 crystal is wrong by hundreds of ppm and it drifts. Interference
// lines can be stronger than the carrier. Thus one tone search is not sufficient:
//   - While the detector is coherent, a frequency loop keeps the mixer on the carrier.
//   - If coherence stays low for 3 s, the FFT search runs again.
//   - If a coherent tone shows no e-Czas/RSM preamble for the no-signal timeout, the search
//     goes to the next strongest line.
//   - Each search prefers the frequency that last carried a preamble.
#pragma once

#include <stdint.h>
#include <stddef.h>

namespace eczas {

class Demod {
public:
  // Filter delay: the peak sample of a bit comes 38 ms after the start of that bit.
  // The peak sample m0 is the sample of bit 26, thus 26*20 ms + 38 ms = 558 ms after the frame
  // start. tools/eczas_test measures this value; the spec reference implementation gives 558 ms.
  static constexpr double kPeakDelayMs = 38.0;

  // One frame candidate with its two sets of bit decisions and its arrival time.
  struct FrameEvent {
    uint8_t bits[96];    // coherent decisions (summed phase against a tracked midline)
    float soft[96];      // reliability of bits[]: distance from the midline, degrees
    uint8_t bitsAlt[96]; // spec decisions (bump threshold A/2 with hysteresis)
    uint64_t nPeak; // absolute 6 kHz input index of the peak sample m0
    float frac;     // fine position of the peak in 6 kHz samples (-6..6). Add it to nPeak.
    float peak;     // correlator amplitude A in degrees
    float snrDb;    // half of the phase swing against the error of the coherent decisions
  };

  // Result of the search for a predicted frame (see expectFrame).
  struct AidedEvent {
    uint32_t tag;     // the tag given to expectFrame
    double nPeak;     // absolute 6 kHz index of the bit-26 peak, with a fraction
    float rho;        // normalized correlation with the full predicted frame, 0..1
    float rhoPayload; // the same for bits 27..95 only. It rejects other frames with the same sync.
    float amp;        // mean bump amplitude, degrees
    // True if the result is the predicted frame, and not noise or a different frame.
    bool good() const { return rho > 0.5f && rhoPayload > 0.4f && amp > 8.0f; }
  };

  // Calculates the H1 filter tables and calls begin().
  Demod();

  void begin();    // Starts the tone search again and forgets the preferred tone.
  void reset();    // Clears the filters and the frame search after a gap in the samples. Keeps the tone.
  // Processes n samples. absIdx0 is the absolute 6 kHz index of x[0]; it gives the frame time.
  void process(const float *x, size_t n, uint64_t absIdx0);

  // Set the functions that get each frame candidate and each result of expectFrame.
  void setFrameCallback(void (*cb)(const FrameEvent &, void *), void *ctx) { cb_ = cb; ctx_ = ctx; }
  void setAidedCallback(void (*cb)(const AidedEvent &, void *), void *ctx) { acb_ = cb; actx_ = ctx; }

  // Search for a known frame. When the clock is set, all 96 bits of the next frame are known.
  // Its arrival time is known to a few ms. A correlation with all 96 bits finds a frame
  // that has too much noise to decode, and it measures the arrival time.
  // nPeakExp: expected 6 kHz index of the bit-26 peak. The search window is +/- 20 ms.
  void expectFrame(double nPeakExp, const uint8_t bits[96], uint32_t tag);
  bool expecting() const { return exp_.active; }

  // Call this when a frame candidate has a valid preamble. It marks the tone as the carrier.
  void noteSignal() { sinceSignal_ = 0; goodHz_ = f0_; }
  // Sets the time without a preamble before the search goes to the next line. 500 samples = 1 s.
  void setNoSignalTimeoutS(float s) { noSignalLimit_ = firstLimit_ = (uint32_t)(s * 500.0f); }

  bool tuned() const { return state_ == RUN; }
  float coherence() const { return coh_; }     // |mean differential phasor|^2, 0..1 (1 = clean tone)
  uint32_t retunes() const { return retunes_; } // number of FFT searches since start
  float toneHz() const { return f0_; }
  // Live SNR (carrier power to noise power) in dB. The noise bandwidth is 50 Hz (the bit rate).
  // The carrier is the power in the channel filter. The noise is the power that the same filter
  // passes 200 Hz below and above the carrier. The function uses the smaller of the two values,
  // thus one interference line does not count as noise. The average time is about 2 s.
  float snrDb() const;

private:
  // TUNE: collect samples for the tone search. RUN: demodulate.
  enum State : uint8_t { TUNE, RUN };
  State state_ = TUNE;

  // Tone search
  static constexpr int kTuneN = 8192; // FFT size: 1.37 s of samples, 0.73 Hz for each bin
  float tuneBuf_[kTuneN];
  int tuneFill_ = 0;
  float f0_ = 1000.0f;                // mixer frequency, Hz

  // Tone tracking
  static constexpr int kCand = 4;     // maximum number of candidate lines from one search
  float candHz_[kCand] = {0}, candDb_[kCand] = {0};
  int candN_ = 0, candIdx_ = 0;
  bool advance_ = false;        // the next search goes to the next candidate
  float goodHz_ = 0.0f;         // tone that last carried a preamble (0 = none)
  float coh_ = 0.0f;
  // Counters of 500 Hz samples: loop period, time with low coherence, time since a preamble.
  uint32_t trk_ = 0, cohLow_ = 0, sinceSignal_ = 0;
  uint32_t noSignalLimit_ = 45000; // 90 s at 500 Hz, for a tone that has carried a preamble
  uint32_t firstLimit_ = 12500;    // 25 s for a tone that has not
  uint32_t retunes_ = 0;
  void reacquire(bool nextCandidate);

  // Mixer and H1 (run for each 6 kHz input sample)
  float phase_ = 0.0f, phaseStep_ = 0.0f;
  float h1_[120];
  float h1c_[120], h1s_[120]; // H1 moved by kNoiseHz: the noise channels
  float snrScale_ = 1.0f;     // H1 noise bandwidth / 50 Hz
  float pSig_ = 0.0f, pLo_ = 0.0f, pHi_ = 0.0f; // mean power: channel, noise below, noise above
  float xr_[120], xi_[120]; // ring buffer of the mixer output
  int xHead_ = 0;
  int dec_ = 0;             // decimation counter 0..11
  uint64_t lastWn_ = 0;     // absolute input index of the newest sample in the H1 window

  // 500 Hz chain
  float wRe_[16], wIm_[16]; // ring buffer of the H1 output w (the detector reads w[m-10])
  float ubr_ = 1.0f, ubi_ = 0.0f; // moving mean of the detector output u
  float phi_[16];           // ring buffer of the phase values for H2
  float y_[2048];           // ring buffer of the bump stream (4.1 s)
  uint32_t m_ = 0;          // absolute 500 Hz index. It can wrap; differences stay valid.

  // Frame search. A candidate is a correlator peak with no larger value in the next 40 samples.
  // The candidate waits in pend_ until its last bit arrives. The search does not stop
  // during this time, thus a noise peak cannot hide the real frame after it.
  struct Pending { uint32_t m0; float peak, frac; };
  static constexpr int kPend = 4;
  Pending pend_[kPend];
  int pendN_ = 0;
  // State of the peak search: the peak value, its two neighbours, and its index m0_.
  bool cand_ = false, needRight_ = false;
  float cMax_ = 0.0f, cPrev_ = 0.0f, cLeft_ = 0.0f, cRight_ = 0.0f;
  uint32_t m0_ = 0;

  // The predicted frame: t[] holds its bit changes (+1, -1, 0). nEval is the input index
  // at which all its samples are in y_.
  struct { bool active; double nPeak; uint64_t nEval; int8_t t[96]; uint32_t tag; } exp_ = {};
  void evalExpected();

  void findTone();
  void sample(float x, uint64_t n);
  void decide(const Pending &p);

  void (*cb_)(const FrameEvent &, void *) = nullptr;
  void *ctx_ = nullptr;
  void (*acb_)(const AidedEvent &, void *) = nullptr;
  void *actx_ = nullptr;
};

} // namespace eczas
