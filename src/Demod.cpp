#include "Demod.h"
#include "Fft.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#ifdef ARDUINO
#include <esp_heap_caps.h>
#endif

namespace eczas {
namespace {

constexpr float kFs = 6000.0f;      // input sample rate
constexpr float kDeg = 57.29577951f;
constexpr float kToneLoHz = 500.0f, kToneHiHz = 1500.0f;
constexpr float kNoiseHz = 200.0f;  // noise is measured this far from the carrier

// H2: 10-tap LP (sinc*Hamming, 100 Hz @ 500 Hz), spec sec. 4.4 step 5
const float kH2[10] = {
  -0.003328f, -0.016239f, 0.000000f, 0.155507f, 0.364061f,
   0.364061f,  0.155507f, 0.000000f, -0.016239f, -0.003328f,
};

// Sign pattern of the sync word for bits 0..26 (55 55 60 + "101", idle state 1
// before the frame), spec sec. 4.5. 22 nonzero entries.
const int8_t kSyncT[27] = {
  -1, +1, -1, +1, -1, +1, -1, +1, -1, +1, -1, +1, -1, +1, -1, +1, -1, +1,
   0, -1,  0,  0,  0,  0, +1, -1, +1,
};

float sincf(float u) { return u == 0.0f ? 1.0f : sinf((float)M_PI * u) / ((float)M_PI * u); }

} // namespace

Demod::Demod() {
  // H1: 120-tap LP, 50 Hz @ 6 kHz, sinc * Hamming, normalized to sum 1 (spec sec. 4.4)
  float sum = 0.0f;
  for (int k = 0; k < 120; k++) {
    h1_[k] = sincf(2.0f * 50.0f / kFs * (k - 59.5f)) * (0.54f - 0.46f * cosf(2.0f * (float)M_PI * k / 119.0f));
    sum += h1_[k];
  }
  float sum2 = 0.0f;
  for (int k = 0; k < 120; k++) {
    h1_[k] /= sum;
    sum2 += h1_[k] * h1_[k];
    h1c_[k] = h1_[k] * cosf(2.0f * (float)M_PI * kNoiseHz / kFs * k);
    h1s_[k] = h1_[k] * sinf(2.0f * (float)M_PI * kNoiseHz / kFs * k);
  }
  snrScale_ = sum2 * kFs / 50.0f;
  begin();
}

void Demod::begin() {
  goodHz_ = 0.0f;
  candIdx_ = 0;
  advance_ = false;
  state_ = TUNE;
  tuneFill_ = 0;
  reset();
}

float Demod::snrDb() const {
  float n = pLo_ < pHi_ ? pLo_ : pHi_;
  if (n <= 0.0f) return 0.0f;
  float r = (pSig_ - n) / n * snrScale_;
  if (r < 0.01f) r = 0.01f; // no carrier: the difference is just estimation noise
  return 10.0f * log10f(r);
}

void Demod::reacquire(bool nextCandidate) {
  advance_ = nextCandidate;
  state_ = TUNE;
  tuneFill_ = 0;
}

void Demod::reset() {
  memset(xr_, 0, sizeof(xr_));
  memset(xi_, 0, sizeof(xi_));
  memset(wRe_, 0, sizeof(wRe_));
  memset(wIm_, 0, sizeof(wIm_));
  memset(phi_, 0, sizeof(phi_));
  memset(y_, 0, sizeof(y_));
  xHead_ = 0;
  dec_ = 0;
  ubr_ = 1.0f;
  ubi_ = 0.0f;
  m_ = 0;
  pendN_ = 0;
  cand_ = false;
  needRight_ = false;
  cPrev_ = 0.0f;
  exp_.active = false;
  trk_ = 0;
  cohLow_ = 0;
  sinceSignal_ = 0;
  phase_ = 0.0f;
  phaseStep_ = 2.0f * (float)M_PI * f0_ / kFs;
  if (state_ != TUNE) state_ = RUN;
}

void Demod::process(const float *x, size_t n, uint64_t absIdx0) {
  for (size_t i = 0; i < n; i++) {
    if (state_ == TUNE) {
      tuneBuf_[tuneFill_++] = x[i];
      if (tuneFill_ >= kTuneN) findTone();
    } else {
      sample(x[i], absIdx0 + i);
    }
  }
}

void Demod::findTone() {
  // Hann window + FFT, strongest lines in 500..1500 Hz, parabolic interpolation
  // on log magnitudes (spec sec. 4.3). One-shot 64 KB scratch: prefer PSRAM on
  // the device so internal RAM stays free for WiFi; plain malloc on the host.
  float *re, *im;
#ifdef ARDUINO
  re = (float *)heap_caps_malloc(kTuneN * 4, MALLOC_CAP_SPIRAM);
  im = (float *)heap_caps_malloc(kTuneN * 4, MALLOC_CAP_SPIRAM);
  if (!re || !im) { free(re); free(im); re = (float *)malloc(kTuneN * 4); im = (float *)malloc(kTuneN * 4); }
#else
  re = (float *)malloc(kTuneN * 4);
  im = (float *)malloc(kTuneN * 4);
#endif
  retunes_++;
  if (!re || !im) { free(re); free(im); state_ = RUN; reset(); return; }
  for (int i = 0; i < kTuneN; i++) {
    float w = 0.5f * (1.0f - cosf(2.0f * (float)M_PI * i / (kTuneN - 1)));
    re[i] = tuneBuf_[i] * w;
    im[i] = 0.0f;
  }
  fft(re, im, kTuneN);

  const int bLo = (int)(kToneLoHz * kTuneN / kFs + 0.5f);
  const int bHi = (int)(kToneHiHz * kTuneN / kFs + 0.5f);
  // power spectrum of the band into re[] (im[] keeps a copy for interpolation)
  float sumP = 0.0f;
  for (int b = bLo - 1; b <= bHi + 1; b++) {
    re[b] = re[b] * re[b] + im[b] * im[b];
    im[b] = re[b];
    if (b >= bLo && b <= bHi) sumP += re[b];
  }
  float meanP = sumP / (bHi - bLo + 1);

  // up to kCand strongest lines, at least 15 Hz apart
  const int guard = (int)(15.0f * kTuneN / kFs);
  candN_ = 0;
  for (int c = 0; c < kCand; c++) {
    int peak = bLo;
    float peakP = 0.0f;
    for (int b = bLo; b <= bHi; b++) if (re[b] > peakP) { peakP = re[b]; peak = b; }
    if (peakP <= 0.0f) break;
    float db = meanP > 0 ? 10.0f * log10f(peakP / meanP) : 0.0f;
    if (c > 0 && db < 10.0f) break; // not a line, just the noise floor
    float delta = 0.0f;
    float l0 = logf(im[peak - 1] + 1e-12f), l1 = logf(peakP + 1e-12f), l2 = logf(im[peak + 1] + 1e-12f);
    float den = l0 - 2.0f * l1 + l2;
    if (fabsf(den) > 1e-9f) delta = 0.5f * (l0 - l2) / den;
    if (delta > 0.5f) delta = 0.5f;
    if (delta < -0.5f) delta = -0.5f;
    candHz_[candN_] = (peak + delta) * kFs / kTuneN;
    candDb_[candN_] = db;
    candN_++;
    for (int b = peak - guard; b <= peak + guard; b++) if (b >= bLo - 1 && b <= bHi + 1) re[b] = 0.0f;
  }
  free(re);
  free(im);

  // the tone that last carried a preamble goes first
  if (goodHz_ > 0.0f) {
    for (int c = 1; c < candN_; c++) {
      if (fabsf(candHz_[c] - goodHz_) < 30.0f) {
        float h = candHz_[c], d = candDb_[c];
        for (int k = c; k > 0; k--) { candHz_[k] = candHz_[k - 1]; candDb_[k] = candDb_[k - 1]; }
        candHz_[0] = h; candDb_[0] = d;
        break;
      }
    }
  }
  if (candN_ > 0) {
    candIdx_ = advance_ ? (candIdx_ + 1) % candN_ : 0;
    f0_ = candHz_[candIdx_];
  }
  advance_ = false;
  state_ = RUN;
  reset();
}

void Demod::sample(float x, uint64_t n) {
  // 1. mix to baseband: z = x * e^(-j 2 pi f0 n / fs)
  float mc = cosf(phase_), ms = sinf(phase_);
  phase_ += phaseStep_;
  if (phase_ >= 2.0f * (float)M_PI) phase_ -= 2.0f * (float)M_PI;
  xr_[xHead_] = x * mc;
  xi_[xHead_] = -x * ms;
  xHead_ = (xHead_ + 1) % 120;
  lastWn_ = n;

  // 2. H1 + decimate by 12 -> w[m] at 500 Hz
  if (++dec_ < 12) return;
  dec_ = 0;
  float ar = 0.0f, ai = 0.0f;
  float cr = 0.0f, ci = 0.0f, sr = 0.0f, si = 0.0f; // the noise channels' sums
  int k = (xHead_ + 119) % 120; // newest first
  for (int t = 0; t < 120; t++) {
    ar += h1_[t] * xr_[k];
    ai += h1_[t] * xi_[k];
    cr += h1c_[t] * xr_[k];
    ci += h1c_[t] * xi_[k];
    sr += h1s_[t] * xr_[k];
    si += h1s_[t] * xi_[k];
    k = (k + 119) % 120;
  }
  // 2a. signal-to-noise: power in the channel and kNoiseHz below and above it
  {
    const float a = 1.0f / 1024.0f;
    float lr = cr - si, li = sr + ci, hr = cr + si, hi = ci - sr;
    pSig_ += (ar * ar + ai * ai - pSig_) * a;
    pLo_ += (lr * lr + li * li - pLo_) * a;
    pHi_ += (hr * hr + hi * hi - pHi_) * a;
  }

  uint32_t m = m_++;
  wRe_[m % 16] = ar;
  wIm_[m % 16] = ai;

  // 3. differential detector with 1-bit (10 samples) delay
  float pr = wRe_[(m - 10) % 16], pi = wIm_[(m - 10) % 16];
  float dr = ar * pr + ai * pi;
  float di = ai * pr - ar * pi;
  float mag = sqrtf(dr * dr + di * di);
  float ur, ui;
  if (mag < 1e-9f) { ur = ubr_; ui = ubi_; }
  else { ur = dr / mag; ui = di / mag; }

  // 4. residual detuning removal
  ubr_ += (ur - ubr_) * (1.0f / 1024.0f);
  ubi_ += (ui - ubi_) * (1.0f / 1024.0f);
  float er = ur * ubr_ + ui * ubi_;
  float ei = ui * ubr_ - ur * ubi_;
  float phiDeg = atan2f(ei, er) * kDeg;

  // 4a. tone tracking. arg(u_mean) is the detuning (7.2 deg per Hz): steer the
  // mixer slowly toward it while the detector is coherent. Loop gain 0.25/s
  // against the 2 s estimator lag is well damped; a frequency step this small
  // moves the differential phase by a fraction of a degree.
  float coh2 = ubr_ * ubr_ + ubi_ * ubi_;
  coh_ = coh2;
  sinceSignal_++;
  if (coh2 < 0.09f) cohLow_++; else cohLow_ = 0;
  if (++trk_ >= 100) {
    trk_ = 0;
    if (coh2 > 0.25f) {
      float df = atan2f(ubi_, ubr_) * (1.0f / (2.0f * (float)M_PI * 0.020f));
      f0_ += 0.05f * df;
      if (f0_ < kToneLoHz) f0_ = kToneLoHz;
      if (f0_ > kToneHiHz) f0_ = kToneHiHz;
      phaseStep_ = 2.0f * (float)M_PI * f0_ / kFs;
    }
  }
  // never abandon a frame in progress
  if (pendN_ == 0 && !cand_) {
    if (cohLow_ > 1500) { reacquire(false); return; }
    if (sinceSignal_ > (goodHz_ > 0.0f ? noSignalLimit_ : firstLimit_)) { reacquire(true); return; }
  }

  // 5. H2
  phi_[m % 16] = phiDeg;
  float y = 0.0f;
  for (int j = 0; j < 10; j++) y += kH2[j] * phi_[(m - j) % 16];
  y_[m % 2048] = y;

  // 6. correlator on the sync pattern (spec sec. 4.5)
  if (m < 260) return;
  float c = 0.0f;
  for (int k2 = 0; k2 < 27; k2++) {
    if (kSyncT[k2]) c += kSyncT[k2] * y_[(m - 260 + 10 * k2) % 2048];
  }
  c *= (1.0f / 22.0f);

  // frames whose last bit has arrived
  while (pendN_ > 0 && m >= pend_[0].m0 + 695) {
    Pending p = pend_[0];
    pendN_--;
    for (int i = 0; i < pendN_; i++) pend_[i] = pend_[i + 1];
    decide(p);
    if (state_ != RUN) return; // the callback restarted the search
  }
  if (exp_.active && n >= exp_.nEval) evalExpected();

  // peak search: a candidate is the largest c with nothing larger for 40 samples
  if (!cand_) {
    if (c > 12.0f) { cand_ = true; cMax_ = c; m0_ = m; cLeft_ = cPrev_; cRight_ = c; needRight_ = true; }
  } else {
    if (needRight_ && m == m0_ + 1) { cRight_ = c; needRight_ = false; }
    if (c > cMax_) { cMax_ = c; m0_ = m; cLeft_ = cPrev_; cRight_ = c; needRight_ = true; }
    else if (m - m0_ >= 40) {
      cand_ = false;
      // payload bits of a frame already waiting can look a little like the sync
      // pattern: ignore peaks much weaker than a frame they fall into
      bool shadowed = false;
      for (int i = 0; i < pendN_; i++)
        if (m0_ - pend_[i].m0 < 700 && cMax_ < 0.6f * pend_[i].peak) shadowed = true;
      if (!shadowed) {
        if (pendN_ == kPend) { pendN_--; for (int i = 0; i < pendN_; i++) pend_[i] = pend_[i + 1]; }
        float den = cLeft_ - 2.0f * cMax_ + cRight_;
        float frac = den < -1e-6f ? 0.5f * (cLeft_ - cRight_) / den : 0.0f;
        if (frac > 0.5f) frac = 0.5f;
        if (frac < -0.5f) frac = -0.5f;
        pend_[pendN_++] = Pending{m0_, cMax_, frac};
      }
    }
  }
  cPrev_ = c;
}

void Demod::decide(const Pending &p) {
  FrameEvent ev;
  float v[96];
  for (int k = 0; k < 96; k++) v[k] = y_[(p.m0 + 10 * (k - 26)) % 2048];

  // 7a. spec decisions: threshold A/2 with hysteresis, state before the frame is 1
  float thr = p.peak * 0.5f;
  uint8_t s = 1;
  for (int k = 0; k < 96; k++) {
    if (v[k] > thr) s = 1;
    else if (v[k] < -thr) s = 0;
    ev.bitsAlt[k] = s;
  }

  // 7b. coherent decisions. The bumps are phase differences over one bit, so
  // their running sum is the carrier phase itself (relative to the phase before
  // the frame): two levels instead of three, and the noise of each bit no
  // longer counts twice. The 0101.. preamble gives the two levels; the midline
  // then follows the decisions, which takes out what is left of the detuning.
  float ph[96], acc = 0.0f;
  for (int k = 0; k < 96; k++) { acc += v[k]; ph[k] = acc; }
  float hi = 0.0f, lo = 0.0f;
  for (int k = 0; k < 16; k += 2) { lo += ph[k]; hi += ph[k + 1]; }
  hi *= 0.125f;
  lo *= 0.125f;
  float half = 0.5f * (hi - lo);
  if (half < 0.25f * p.peak) half = 0.25f * p.peak; // not a preamble: any sane value
  // A detuning the tone tracker has not caught up with is a constant in the
  // bumps and a ramp here: the midline gets a slope too, first from the two
  // halves of the preamble, then from the decisions.
  float h1 = 0.0f, h2 = 0.0f;
  for (int k = 0; k < 8; k++) { h1 += ph[k]; h2 += ph[k + 8]; }
  float slope = (h2 - h1) * (0.5f / 64.0f); // half weight: 16 bits make a noisy slope
  float mid = 0.5f * (hi + lo) - 7.5f * slope; // midline at bit 0
  float res2 = 0.0f;
  for (int k = 0; k < 96; k++) {
    float d = ph[k] - mid;
    uint8_t b = d > 0.0f;
    ev.bits[k] = b;
    ev.soft[k] = fabsf(d);
    float r = d - (b ? half : -half);
    res2 += r * r;
    mid += slope;
    if (k >= 15) { mid += r * 0.15f; slope += r * 0.008f; }
  }
  float rms = sqrtf(res2 / 96.0f);
  ev.snrDb = rms > 1e-6f ? 20.0f * log10f(half / rms) : 60.0f;

  ev.nPeak = lastWn_ - 12ULL * (uint64_t)(m_ - 1 - p.m0);
  ev.frac = p.frac * 12.0f;
  ev.peak = p.peak;
  if (cb_) cb_(ev, ctx_);
}

void Demod::expectFrame(double nPeakExp, const uint8_t bits[96], uint32_t tag) {
  uint8_t prev = 1; // idle state
  for (int k = 0; k < 96; k++) { exp_.t[k] = (int8_t)((int)bits[k] - (int)prev); prev = bits[k]; }
  exp_.nPeak = nPeakExp;
  exp_.nEval = (uint64_t)(nPeakExp + 12.0 * (690 + 10 + 3));
  exp_.tag = tag;
  exp_.active = true;
}

void Demod::evalExpected() {
  exp_.active = false;
  const int W = 10; // +/- 20 ms
  double mExp = (double)(m_ - 1) - ((double)lastWn_ - exp_.nPeak) / 12.0;
  if (mExp < 260 + W + 2) return;
  uint32_t mi = (uint32_t)llround(mExp);
  int nT = 0, nTP = 0;
  for (int k = 0; k < 96; k++) if (exp_.t[k]) { nT++; if (k >= 27) nTP++; }
  if (nT < 20 || nTP < 10) return;
  float cs[2 * W + 1];
  int best = 0;
  for (int o = -W; o <= W; o++) {
    float a = 0.0f;
    for (int k = 0; k < 96; k++)
      if (exp_.t[k]) a += exp_.t[k] * y_[(mi + o + 10 * (k - 26)) % 2048];
    cs[o + W] = a;
    if (a > cs[best]) best = o + W;
  }
  if (best == 0 || best == 2 * W) return; // peak at the edge of the window: not ours
  float e2 = 0.0f, e2p = 0.0f, cp = 0.0f;
  for (int k = 0; k < 96; k++) {
    float yv = y_[(mi + best - W + 10 * (k - 26)) % 2048];
    e2 += yv * yv;
    if (k >= 27) { e2p += yv * yv; cp += exp_.t[k] * yv; }
  }
  AidedEvent ev;
  ev.tag = exp_.tag;
  ev.rho = e2 > 0.0f ? cs[best] / sqrtf(nT * e2) : 0.0f;
  ev.rhoPayload = e2p > 0.0f ? cp / sqrtf(nTP * e2p) : 0.0f;
  ev.amp = cs[best] / nT;
  float den = cs[best - 1] - 2.0f * cs[best] + cs[best + 1];
  float frac = den < -1e-6f ? 0.5f * (cs[best - 1] - cs[best + 1]) / den : 0.0f;
  if (frac > 0.5f) frac = 0.5f;
  if (frac < -0.5f) frac = -0.5f;
  ev.nPeak = exp_.nPeak + ((double)mi + (best - W) + frac - mExp) * 12.0;
  if (acb_) acb_(ev, actx_);
}

} // namespace eczas
