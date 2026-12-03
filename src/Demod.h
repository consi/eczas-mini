// e-Czas demodulator: 6 kHz audio -> 96-bit frames (spec sec. 4).
//
// Chain: tone search (FFT 8192) -> complex mixer -> channel filter
// H1 (120 taps LP 50 Hz @ 6 kHz) decimated by 12 -> 500 Hz differential detector with
// 1-bit delay -> residual-offset tracking -> H2 (10 taps @ 500 Hz) -> "bump" stream y.
// Frame find: 22-tap sign correlator on the sync pattern, peak hold. Bit
// decisions: coherent (integrated phase against a tracked midline), with the
// spec's threshold decisions (A/2 with hysteresis) as a second opinion.
// Portable C++ (no Arduino dependencies).
//
// Tone tracking: the SI4732 crystal is off by hundreds of ppm and drifts, and
// interference lines can be stronger than the carrier, so a one-shot search is
// not enough:
//   - while the detector is coherent, the mixer follows the carrier (frequency
//     loop driven by the residual-detuning estimate of step 4);
//   - when coherence is lost for 3 s the FFT search runs again;
//   - when the tone is coherent but nothing with an e-Czas/RSM preamble shows up
//     for noSignalTimeout, the search moves on to the next strongest line. The
//     frequency that last carried a preamble is preferred on every search.
#pragma once

#include <stdint.h>
#include <stddef.h>

namespace eczas {

class Demod {
public:
  // Delay from the frame's bit-0 boundary to the peak sample m0, for the filters
  // below (measured on the synthetic grid by tools/eczas_test; the spec's reference
  // implementation measures 558 ms to the bit-26 sample = 26*20 ms + 38 ms).
  static constexpr double kPeakDelayMs = 38.0;

  struct FrameEvent {
    uint8_t bits[96];    // coherent decisions (integrated phase, tracked midline)
    float soft[96];      // reliability of bits[]: distance from the midline, degrees
    uint8_t bitsAlt[96]; // spec decisions (bump threshold A/2 with hysteresis)
    uint64_t nPeak; // absolute 6 kHz input index of the peak sample m0
    float frac;     // sub-sample position of the peak, in 6 kHz samples (-6..6), add to nPeak
    float peak;     // correlator amplitude A in degrees
    float snrDb;    // half swing vs. residual of the coherent decisions
  };

  // Result of looking for a predicted frame (expectFrame).
  struct AidedEvent {
    uint32_t tag;
    double nPeak;     // absolute 6 kHz index of the bit-26 peak, fractional
    float rho;        // normalized correlation with the whole predicted frame, 0..1
    float rhoPayload; // the same over bits 27..95 only (tells the frame from other traffic)
    float amp;        // degrees
    // Good enough to take as the predicted frame (not noise, not other traffic).
    bool good() const { return rho > 0.5f && rhoPayload > 0.4f && amp > 8.0f; }
  };

  Demod();

  void begin();    // (re)start tone acquisition
  void reset();    // clear filters/correlator after a sample discontinuity (keeps tone)
  void process(const float *x, size_t n, uint64_t absIdx0);

  void setFrameCallback(void (*cb)(const FrameEvent &, void *), void *ctx) { cb_ = cb; ctx_ = ctx; }
  void setAidedCallback(void (*cb)(const AidedEvent &, void *), void *ctx) { acb_ = cb; actx_ = ctx; }

  // Known-frame search. Once the clock is set, the next frame is predictable bit
  // for bit and to a few ms: correlating the bump stream with all of it finds
  // frames far too noisy to decode, and still measures their arrival time.
  // nPeakExp: expected 6 kHz index of the bit-26 peak; searched +/- 20 ms.
  void expectFrame(double nPeakExp, const uint8_t bits[96], uint32_t tag);
  bool expecting() const { return exp_.active; }

  // Call when a candidate carried a valid preamble: this tone is the carrier.
  void noteSignal() { sinceSignal_ = 0; goodHz_ = f0_; }
  void setNoSignalTimeoutS(float s) { noSignalLimit_ = firstLimit_ = (uint32_t)(s * 500.0f); }

  bool tuned() const { return state_ == RUN; }
  float coherence() const { return coh_; }     // |mean differential phasor|^2, 0..1
  uint32_t retunes() const { return retunes_; } // FFT searches run so far
  float toneHz() const { return f0_; }
  // Live carrier-to-noise ratio in dB, noise taken in 50 Hz (the bit rate). The
  // carrier is the power in the channel filter, the noise is what the same
  // filter passes 200 Hz to either side of it (the quieter side, so that one
  // interference line does not count as noise). Averaged over about 2 s.
  float snrDb() const;

private:
  enum State : uint8_t { TUNE, RUN };
  State state_ = TUNE;

  // tone acquisition
  static constexpr int kTuneN = 8192;
  float tuneBuf_[kTuneN];
  int tuneFill_ = 0;
  float f0_ = 1000.0f;

  // tone tracking
  static constexpr int kCand = 4;
  float candHz_[kCand] = {0}, candDb_[kCand] = {0};
  int candN_ = 0, candIdx_ = 0;
  bool advance_ = false;        // next search: move on to the next candidate
  float goodHz_ = 0.0f;         // tone that last carried a preamble (0 = none)
  float coh_ = 0.0f;
  uint32_t trk_ = 0, cohLow_ = 0, sinceSignal_ = 0;
  uint32_t noSignalLimit_ = 45000; // 90 s at 500 Hz, for a tone that has carried a preamble
  uint32_t firstLimit_ = 12500;    // 25 s for one that never has
  uint32_t retunes_ = 0;
  void reacquire(bool nextCandidate);

  // mixer / H1 (per 6 kHz input sample)
  float phase_ = 0.0f, phaseStep_ = 0.0f;
  float h1_[120];
  float h1c_[120], h1s_[120]; // H1 moved by kNoiseHz: the noise channels
  float snrScale_ = 1.0f;     // H1 noise bandwidth / 50 Hz
  float pSig_ = 0.0f, pLo_ = 0.0f, pHi_ = 0.0f; // mean power: channel, noise below, noise above
  float xr_[120], xi_[120]; // mixer output ring
  int xHead_ = 0;
  int dec_ = 0;             // decimation counter 0..11
  uint64_t lastWn_ = 0;     // absolute input index of the newest sample in the H1 window

  // 500 Hz chain
  float wRe_[16], wIm_[16]; // w ring (need m-10)
  float ubr_ = 1.0f, ubi_ = 0.0f; // running mean of u
  float phi_[16];           // phase bump ring for H2
  float y_[2048];           // bump stream ring
  uint32_t m_ = 0;          // absolute 500 Hz index (wraps; differences stay valid)

  // correlator / frame state. A candidate is the correlator peak (held for
  // 40 samples); it waits in pend_ until its last bit has arrived. The search
  // never stops, so a noise trigger cannot hide the real frame behind it.
  struct Pending { uint32_t m0; float peak, frac; };
  static constexpr int kPend = 4;
  Pending pend_[kPend];
  int pendN_ = 0;
  bool cand_ = false, needRight_ = false;
  float cMax_ = 0.0f, cPrev_ = 0.0f, cLeft_ = 0.0f, cRight_ = 0.0f;
  uint32_t m0_ = 0;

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
