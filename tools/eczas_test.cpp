// Host test for the e-Czas frame decoder, the demodulator, the IPv6 text functions
// the Bluetooth clock protocols and the astronomy of the home panels.
// It runs on a PC, not on the ats-mini. The frame vectors come from the e-CzasPL receiver spec, sec. 7.
// The demodulator test makes a synthetic signal as in sec. 6: 20 frames, phase 0/-35.2 deg,
// linear ramps of 19 ms, white noise. SNR is the tone power divided by the noise power in 50 Hz.
//
// Build and run: make test
#include "../src/Frame.h"
#include "../src/Demod.h"
#include "../src/Ip6Text.h"
#include "../src/BleProtos.h"
#include "../src/Astro.h"
#include <algorithm>
#include <initializer_list>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <vector>

// CHECK counts a failure and prints the file, the line and a message when `cond` is false.
static int failures = 0;
#define CHECK(cond, ...) do { \
  if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } \
} while (0)

// ---------------- helpers ----------------

// Expand bytes to bits, one bit in each output byte. The most significant bit goes first.
static void bytesToBits(const uint8_t *bytes, int nBytes, uint8_t *bits) {
  for (int i = 0; i < nBytes * 8; i++) bits[i] = (bytes[i / 8] >> (7 - (i % 8))) & 1;
}

// Convert a UTC date and time text to epoch seconds (seconds since 1970-01-01).
static uint32_t utc(const char *iso) { // "2026-11-12 19:48:57"
  struct tm tm = {};
  sscanf(iso, "%d-%d-%d %d:%d:%d", &tm.tm_year, &tm.tm_mon, &tm.tm_mday, &tm.tm_hour, &tm.tm_min, &tm.tm_sec);
  tm.tm_year -= 1900;
  tm.tm_mon -= 1;
  return (uint32_t)timegm(&tm);
}

// Write the epoch as UTC text into buf. buf must have room for 32 characters.
static void fmtUtc(uint32_t epoch, char *buf) {
  time_t t = epoch;
  struct tm tm;
  gmtime_r(&t, &tm);
  strftime(buf, 32, "%Y-%m-%d %H:%M:%S", &tm);
}

// Decode a frame from its last 9 bytes. The function adds the fixed first bytes 55 55 60.
// The decoder rejects a time before minEpoch.
static eczas::FrameError decode9(const uint8_t b9[9], eczas::Frame &out, uint32_t minEpoch = 1700000000) {
  uint8_t full[12] = {0x55, 0x55, 0x60};
  memcpy(full + 3, b9, 9);
  uint8_t bits[96];
  bytesToBits(full, 12, bits);
  return eczas::decodeFrame(bits, minEpoch, out);
}

// ---------------- frame decoder tests (spec sec. 7) ----------------

// Test the frame decoder and the frame encoder with the vectors of the spec.
// rsCorr and corr: the number of symbols that the Reed-Solomon code corrected.
static void testVectors() {
  printf("== frame decoder: antenna vectors (7.1)\n");
  struct { const char *hex; const char *when; } ant[] = {
    {"A2 2B 76 3C 8B 16 81 BB D4", "2026-11-12 19:48:57"},
    {"A2 2B 76 3F 8B 42 6E 81 EB", "2026-11-12 19:49:03"},
    {"A2 2B 76 34 0B FF B1 58 F5", "2026-11-12 19:49:42"},
    {"AD 3C AF DC 0B 3F 18 C6 3E", "2023-11-15 19:58:30"},
  };
  for (auto &v : ant) {
    uint8_t b9[9];
    sscanf(v.hex, "%hhx %hhx %hhx %hhx %hhx %hhx %hhx %hhx %hhx",
           &b9[0], &b9[1], &b9[2], &b9[3], &b9[4], &b9[5], &b9[6], &b9[7], &b9[8]);
    eczas::Frame f;
    eczas::FrameError e = decode9(b9, f);
    char got[32];
    fmtUtc(f.epoch, got);
    CHECK(e == eczas::FrameError::Ok, "%s -> %s", v.hex, eczas::frameErrorName(e));
    CHECK(f.epoch == utc(v.when), "%s -> %s, want %s", v.hex, got, v.when);
    CHECK(f.rsCorr == 0, "%s: rsCorr %d", v.hex, f.rsCorr);
    CHECK(f.tz0 == 0 && f.tz1 == 1, "%s: TZ %d%d", v.hex, f.tz0, f.tz1);
    printf("  %s -> %s UTC ok (TZ=%d%d)\n", v.hex, got, f.tz0, f.tz1);
  }

  printf("== frame decoder: synthetic vectors (7.2)\n");
  struct { const char *hex; const char *when; int tz0, tz1, ls, tzc, sk0, sk1; } syn[] = {
    {"A2 37 68 AD 8B 65 07 8C 21", "2026-12-01 12:00:03", 0, 1, 0, 0, 0, 0},
    {"A2 D9 E3 F2 FB 66 AE C3 FE", "2027-06-30 23:59:57", 1, 0, 1, 0, 0, 0},
    {"A3 3C 04 8D 0C C0 12 EB C4", "2030-03-31 00:00:00", 0, 1, 0, 1, 1, 1},
  };
  for (auto &v : syn) {
    uint8_t b9[9];
    sscanf(v.hex, "%hhx %hhx %hhx %hhx %hhx %hhx %hhx %hhx %hhx",
           &b9[0], &b9[1], &b9[2], &b9[3], &b9[4], &b9[5], &b9[6], &b9[7], &b9[8]);
    eczas::Frame f;
    eczas::FrameError e = decode9(b9, f);
    CHECK(e == eczas::FrameError::Ok, "%s -> %s", v.hex, eczas::frameErrorName(e));
    CHECK(f.epoch == utc(v.when), "%s: epoch mismatch", v.hex);
    CHECK(f.tz0 == v.tz0 && f.tz1 == v.tz1 && f.ls == v.ls && f.tzc == v.tzc && f.sk0 == v.sk0 && f.sk1 == v.sk1,
          "%s: field bits mismatch", v.hex);
    printf("  %s -> %s ok\n", v.hex, v.when);
  }

  printf("== frame decoder: error cases (7.3)\n");
  struct { const char *hex; eczas::FrameError want; int corr; } err[] = {
    {"B0 2B 76 3C 8B 16 81 BB D4", eczas::FrameError::Ok, 1},
    {"A2 2A 96 3C 8B 16 80 BB D4", eczas::FrameError::Ok, 2},
    {"A2 AB 76 3D 8B 16 81 BD D4", eczas::FrameError::Ok, 3},
    {"A0 2F 76 5C 8B 12 81 BB D4", eczas::FrameError::RsUncorrectable, 0},
    {"A2 2B 76 3C 8B 16 81 BB 54", eczas::FrameError::BadCrc, 0},
    {"A2 2B 76 3C 8A 16 81 BB D4", eczas::FrameError::BadCrc, 0},
  };
  for (auto &v : err) {
    uint8_t b9[9];
    sscanf(v.hex, "%hhx %hhx %hhx %hhx %hhx %hhx %hhx %hhx %hhx",
           &b9[0], &b9[1], &b9[2], &b9[3], &b9[4], &b9[5], &b9[6], &b9[7], &b9[8]);
    eczas::Frame f;
    eczas::FrameError e = decode9(b9, f);
    CHECK(e == v.want, "%s -> %s, want %s", v.hex, eczas::frameErrorName(e), eczas::frameErrorName(v.want));
    if (e == eczas::FrameError::Ok) {
      CHECK(f.epoch == utc("2026-11-12 19:48:57"), "%s: corrected epoch wrong", v.hex);
      CHECK(f.rsCorr == v.corr, "%s: rsCorr %d, want %d", v.hex, f.rsCorr, v.corr);
    }
    printf("  %s -> %s (want %s)%s\n", v.hex, eczas::frameErrorName(e), eczas::frameErrorName(v.want),
           e == eczas::FrameError::Ok ? " time ok" : "");
  }

  printf("== frame decoder: RSM frame rejected\n");
  {
    // RSM: a different frame type on the same carrier. This RSM frame is from the antenna.
    // Its bits 8..23 are 0x551F, not the e-Czas sync word 0x5560.
    uint8_t full[12] = {0x55, 0x55, 0x1F, 0x35, 0x60, 0x42, 0x6F, 0x00, 0xD7, 0x93, 0x1C, 0x07};
    uint8_t bits[96];
    bytesToBits(full, 12, bits);
    eczas::Frame f;
    CHECK(eczas::decodeFrame(bits, 1700000000, f) == eczas::FrameError::BadSync, "RSM not rejected at sync");
    printf("  RSM -> BadSync ok\n");
  }

  printf("== encoder reproduces antenna frames bit-exactly\n");
  {
    uint8_t b9[9];
    eczas::encodeFrame(utc("2026-11-12 19:48:57"), 0, 1, 0, 0, 0, 0, 0, b9);
    const uint8_t want[9] = {0xA2, 0x2B, 0x76, 0x3C, 0x8B, 0x16, 0x81, 0xBB, 0xD4};
    CHECK(memcmp(b9, want, 9) == 0, "encode(2026-11-12 19:48:57) mismatch: %02X %02X %02X ...",
          b9[0], b9[1], b9[2]);
    eczas::encodeFrame(utc("2023-11-15 19:58:30"), 0, 1, 0, 0, 0, 0, 0, b9);
    const uint8_t want2[9] = {0xAD, 0x3C, 0xAF, 0xDC, 0x0B, 0x3F, 0x18, 0xC6, 0x3E};
    CHECK(memcmp(b9, want2, 9) == 0, "encode(2023-11-15 19:58:30) mismatch");
    printf("  bit-exact vs antenna ok\n");
  }
}

// ---------------- synthetic demodulator test (spec sec. 6) ----------------

// Gaussian noise from a fixed seed, so each run gets the same samples.
// A 64-bit linear congruential generator gives two uniform numbers for the Box-Muller formula.
static uint64_t rngState = 0x243F6A8885A308D3ULL;
static double gauss() {
  rngState = rngState * 6364136223846793005ULL + 1442695040888963407ULL;
  double u1 = ((rngState >> 11) & 0x1FFFFFFFFFFFFFULL) / double(1ULL << 53);
  rngState = rngState * 6364136223846793005ULL + 1442695040888963407ULL;
  double u2 = ((rngState >> 11) & 0x1FFFFFFFFFFFFFULL) / double(1ULL << 53);
  return sqrt(-2.0 * log(u1 + 1e-300)) * cos(2.0 * M_PI * u2);
}

// Results of one synthetic transmission. frames: decoded frames. wrongTime: frames with a wrong time.
// Known-frame search: the demodulator looks for a frame that the test predicts bit for bit.
struct DemodRun {
  int frames = 0;
  int wrongTime = 0;
  int specFrames = 0;   // frames that decode from the threshold decisions of the spec
  float snrDb = 0;      // SNR that the demodulator measures near the end of the transmission
  int aided = 0;        // slots where the known-frame search finds its frame
  int aidedFalse = 0;   // times it finds a frame in the RSM slot (must stay 0)
  std::vector<double> aidedErr; // timing error of each found frame, in 6 kHz samples
  std::vector<int64_t> peakDelay; // nPeak - (bit-0 boundary + 26*120), in samples; expect about 228
};

// Make one synthetic transmission and run the demodulator on it.
// The signal has `nFrames` e-Czas frames in 3 s slots. The first slot starts at sample `guard`.
// One RSM frame is in the middle slot. Then the carrier continues for 1 s without modulation.
// Options: tone drift in Hz/s, an interference line (jamHz, jamAmp), silence from a ringing alarm.
static DemodRun runSynth(double snrDb, double toneHz, int nFrames, uint32_t epoch0,
                         double driftHzPerS = 0.0, double jamHz = 0.0, double jamAmp = 0.0, bool alarm = false) {
  // The sample rate is 6 kHz. One bit is 120 samples (20 ms).
  const int fs = 6000;
  const int guard = 24000;              // 4 s: the tone search needs 1.37 s
  const int slot = 18000;               // 3 s
  const int slots = nFrames + 1;        // one more for the RSM frame
  const int total = guard + slots * slot + 6000;
  std::vector<float> sig(total);

  // Phase in degrees at sample n. State 1 and idle are 0 deg. State 0 is -35.2 deg.
  // Each change is a linear ramp of 19 ms (114 samples) that starts at the bit boundary.
  // With these filters, this gives the 558 ms from bit 0 to the peak that the spec measures.
  auto phaseAt = [&](int n) -> double {
    if (n < guard || n >= guard + slots * slot) return 0.0;
    int rel = n - guard;
    int frame = rel / slot;
    int fr = rel % slot;
    // Make the 96 bits of this slot: the RSM frame or the e-Czas frame for this time.
    uint8_t full[12] = {0x55, 0x55, 0x60};
    bool rsm = (frame == nFrames / 2);
    if (rsm) {
      const uint8_t r[12] = {0x55, 0x55, 0x1F, 0x35, 0x60, 0x42, 0x6F, 0x00, 0xD7, 0x93, 0x1C, 0x07};
      memcpy(full, r, 12);
    } else {
      uint8_t b9[9];
      int eczasIdx = frame - (frame > nFrames / 2 ? 1 : 0);
      eczas::encodeFrame(epoch0 + 3u * eczasIdx, 0, 1, 0, 0, 0, 0, 0, b9);
      memcpy(full + 3, b9, 9);
    }
    uint8_t bits[96];
    bytesToBits(full, 12, bits);
    auto ph = [&](int bit) { return bit < 0 || bit > 95 ? 0.0 : (bits[bit] ? 0.0 : -35.2); };
    if (fr >= 96 * 120) { // tail of the slot: ramp back to idle, then stay at state 1
      int r = fr - 96 * 120;
      if (r < 114) return ph(95) + (0.0 - ph(95)) * r / 114.0;
      return 0.0;
    }
    int k = fr / 120;
    int r = fr % 120;
    if (r < 114) { // ramp from the previous state (idle before bit 0)
      double prev = ph(k - 1), cur = ph(k);
      return prev + (cur - prev) * r / 114.0;
    }
    return ph(k);
  };

  double sigma = sqrt(0.5 * 3000.0 / 50.0 / pow(10.0, snrDb / 10.0)); // tone amplitude 1, noise in 0..3000 Hz
  double carrier = 0.0; // carrier phase; the sum of the steps lets the tone drift
  for (int n = 0; n < total; n++) {
    carrier += 2.0 * M_PI * (toneHz + driftHzPerS * n / fs) / fs;
    double ph = carrier + phaseAt(n) * M_PI / 180.0;
    sig[n] = (float)(cos(ph) + jamAmp * cos(2.0 * M_PI * jamHz * n / fs) + sigma * gauss());
  }

  // A ringing alarm uses the audio line for beeps in the last second of each slot.
  // The demodulator gets silence from 2.0 s to 2.8 s.
  if (alarm)
    for (int k = 0; k < slots; k++)
      for (int n = guard + k * slot + 12000; n < guard + k * slot + 16800; n++) sig[n] = 0.0f;

  DemodRun res;
  eczas::Demod demod;
  // With an interference line: go to the next tone after 8 s without a preamble.
  if (jamAmp > 0) demod.setNoSignalTimeoutS(8.0f);
  struct Ctx { DemodRun *res; uint32_t epoch0; int guard, slot, rsmSlot; eczas::Demod *d; } ctx{&res, epoch0, guard, slot, nFrames / 2, &demod};
  // Frame callback: decode each candidate and compare its time with the time of its slot.
  demod.setFrameCallback([](const eczas::Demod::FrameEvent &ev, void *vctx) {
    Ctx *c = (Ctx *)vctx;
    // A preamble (0x5555) with at most 1 wrong bit shows that this tone is the carrier.
    uint16_t pre = 0;
    for (int i = 0; i < 16; i++) pre = (uint16_t)((pre << 1) | ev.bits[i]);
    if (__builtin_popcount(pre ^ 0x5555) <= 1) c->d->noteSignal();
    // As the firmware does: use the coherent decisions first, then the threshold decisions.
    eczas::Frame f, fs;
    bool specOk = eczas::decodeFrame(ev.bitsAlt, 1700000000, fs) == eczas::FrameError::Ok;
    if (specOk) c->res->specFrames++;
    eczas::FrameError e = eczas::decodeFrameSoft(ev.bits, ev.soft, 4, 1700000000, f);
    if (e != eczas::FrameError::Ok) {
      if (!specOk) return; // RSM and noise candidates stop here
      f = fs;
    }
    c->res->frames++;
    // Find the slot of this frame. The e-Czas index does not count the RSM slot.
    int64_t bit0 = (int64_t)llround((double)ev.nPeak - 26.0 * 120.0 - eczas::Demod::kPeakDelayMs * 6.0);
    int frame = (int)((bit0 - c->guard + c->slot / 2) / c->slot);
    int eczasIdx = frame - (frame > c->rsmSlot ? 1 : 0);
    uint32_t wantEpoch = c->epoch0 + 3u * eczasIdx;
    if (f.epoch != wantEpoch) { c->res->wrongTime++; return; }
    c->res->peakDelay.push_back((int64_t)ev.nPeak - (c->guard + (int64_t)frame * c->slot) - 26 * 120);
  }, &ctx);
  // Known-frame search, as the firmware runs it when the clock is set. Record each timing error.
  demod.setAidedCallback([](const eczas::Demod::AidedEvent &ev, void *vctx) {
    Ctx *c = (Ctx *)vctx;
    if (!ev.good()) return;
    int frame = (int)ev.tag;
    if (frame == c->rsmSlot) { c->res->aidedFalse++; return; }
    c->res->aided++;
    c->res->aidedErr.push_back(ev.nPeak - (c->guard + (double)frame * c->slot + 26 * 120 + eczas::Demod::kPeakDelayMs * 6.0));
  }, &ctx);
  int nextSlot = 0;

  // Feed the signal in chunks of different sizes (137 to 207 samples), as the firmware does.
  size_t pos = 0;
  while (pos < sig.size()) {
    size_t chunk = 137 + (pos % 71);
    if (chunk > sig.size() - pos) chunk = sig.size() - pos;
    if (nextSlot < slots && pos + 1800 >= (size_t)(guard + nextSlot * slot) && demod.tuned() && !demod.expecting()) {
      // 0.3 s before each slot: predict its e-Czas frame, with the clock 3 ms off.
      // The RSM slot gets a prediction too. The search must not find a frame there.
      int eczasIdx = nextSlot - (nextSlot > nFrames / 2 ? 1 : 0);
      uint8_t full[12] = {0x55, 0x55, 0x60}, bits[96];
      eczas::encodeFrame(epoch0 + 3u * eczasIdx, 0, 1, 0, 0, 0, 0, 0, full + 3);
      bytesToBits(full, 12, bits);
      demod.expectFrame(guard + (double)nextSlot * slot + 26 * 120 + eczas::Demod::kPeakDelayMs * 6.0 + 18.0, bits, (uint32_t)nextSlot);
      nextSlot++;
    }
    demod.process(sig.data() + pos, chunk, pos);
    pos += chunk;
    if (pos <= (size_t)(guard + slots * slot)) res.snrDb = demod.snrDb();
  }
  // The demodulator must be tuned, and its tone must be near the tone at the end of the signal.
  CHECK(demod.tuned(), "demod did not tune");
  double endHz = toneHz + driftHzPerS * total / fs;
  CHECK(fabs(demod.toneHz() - endHz) < 2.0 + 4.5 * fabs(driftHzPerS) /* loop lag = drift rate / loop gain 0.25 */, "tone %.2f Hz, want %.1f", demod.toneHz(), endHz);
  return res;
}

// Spec sec. 6: 20 frames at each SNR. Also check the measured SNR and the peak delay.
static void testDemod() {
  const uint32_t epoch0 = utc("2026-11-12 19:48:57");
  struct { double snr; int want; int slack; } cases[] = {
    {30, 20, 0}, {25, 20, 1}, {22, 14, 1}, {20, 10, 2}, {18, 1, 1},
  };
  // `want`: the frames that the reference of the spec decodes (threshold decisions).
  // The test must decode `want` - `slack` frames or more, and not fewer than the threshold decisions.
  printf("== demodulator: synthetic 20 frames, tone 1000 Hz (spec sec. 6)\n");
  for (auto &c : cases) {
    DemodRun r = runSynth(c.snr, 1000.0, 20, epoch0);
    CHECK(r.frames >= c.want - c.slack, "SNR %.0f dB: %d frames, want >= %d", c.snr, r.frames, c.want - c.slack);
    CHECK(r.wrongTime == 0, "SNR %.0f dB: %d wrong times", c.snr, r.wrongTime);
    double mean = 0;
    for (auto d : r.peakDelay) mean += d;
    if (!r.peakDelay.empty()) mean /= r.peakDelay.size();
    CHECK(r.frames >= r.specFrames, "SNR %.0f dB: coherent %d < threshold decisions %d", c.snr, r.frames, r.specFrames);
    CHECK(fabs(r.snrDb - c.snr) < 2.0, "SNR %.0f dB: measured as %.1f dB", c.snr, r.snrDb);
    printf("  SNR %4.1f dB: %2d/20 frames (threshold decisions %2d, spec %2d), wrong %d, peak delay %.1f samples (%.1f ms), measured %.1f dB\n",
           c.snr, r.frames, r.specFrames, c.want, r.wrongTime, mean, mean / 6.0, r.snrDb);
    if (c.snr == 25 && !r.peakDelay.empty()) {
      // spec: 558 ms from the bit-0 boundary to the bit-26 sample = 3348 samples = 26*120 + 228
      CHECK(fabs(mean - 228.0) < 12.0, "peak delay %.1f samples, want ~228 (38 ms)", mean);
    }
  }

  printf("== demodulator: detuned tone (spec: 976 and 1015 Hz also 20/20)\n");
  for (double f : {976.0, 1015.0}) {
    DemodRun r = runSynth(25, f, 20, epoch0);
    CHECK(r.frames >= 19, "tone %.0f Hz: %d/20 frames", f, r.frames);
    CHECK(r.wrongTime == 0, "tone %.0f Hz: %d wrong times", f, r.wrongTime);
    printf("  tone %5.0f Hz: %2d/20 frames, wrong %d\n", f, r.frames, r.wrongTime);
  }
}

// Test that the demodulator follows a tone that drifts, and that it leaves an interference line.
// Interference line: a constant tone that is not the carrier.
static void testTracking() {
  const uint32_t epoch0 = utc("2026-11-12 19:48:57");
  printf("== demodulator: tone tracking\n");
  { // 0.8 Hz/s is 54 Hz in the run. A fixed mixer tolerates only +/-25 Hz.
    DemodRun r = runSynth(25, 1300.0, 20, epoch0, 0.8);
    CHECK(r.frames >= 19, "drifting tone: %d/20 frames", r.frames);
    CHECK(r.wrongTime == 0, "drifting tone: %d wrong times", r.wrongTime);
    printf("  drift 0.8 Hz/s from 1300 Hz: %2d/20 frames, wrong %d\n", r.frames, r.wrongTime);
  }
  { // interference line 6 dB above the carrier: the second search finds the carrier
    DemodRun r = runSynth(25, 1000.0, 20, epoch0, 0.0, 1320.0, 2.0);
    CHECK(r.frames >= 14, "jammed: %d/20 frames", r.frames);
    CHECK(r.wrongTime == 0, "jammed: %d wrong times", r.wrongTime);
    printf("  carrier 1000 Hz + line at 1320 Hz (+6 dB): %2d/20 frames, wrong %d\n", r.frames, r.wrongTime);
  }
}

// Weak signal, 60 frames. Before the clock is set, the coherent decisions decode more frames.
// After that, the known-frame search finds frames that are too noisy to decode.
static void testWeak() {
  const uint32_t epoch0 = utc("2026-11-12 19:48:57");
  printf("== demodulator: weak signal, 60 frames\n");
  struct { double snr; int minFrames, minAided; double maxJitterMs; } cases[] = {
    {18, 36, 60, 1.0}, {16, 20, 60, 1.2}, {12, 0, 58, 2.0}, {8, 0, 40, 3.5},
  };
  for (auto &c : cases) {
    DemodRun r = runSynth(c.snr, 1000.0, 60, epoch0);
    // Mean and standard deviation (jitter) of the timing error. 6 samples are 1 ms.
    double m = 0, s = 0;
    for (double e : r.aidedErr) m += e;
    if (!r.aidedErr.empty()) m /= r.aidedErr.size();
    for (double e : r.aidedErr) s += (e - m) * (e - m);
    double jitterMs = r.aidedErr.size() > 1 ? sqrt(s / (r.aidedErr.size() - 1)) / 6.0 : 0.0;
    CHECK(r.frames >= c.minFrames, "SNR %.0f dB: %d decoded, want >= %d", c.snr, r.frames, c.minFrames);
    CHECK(r.aided >= c.minAided, "SNR %.0f dB: %d aided, want >= %d", c.snr, r.aided, c.minAided);
    CHECK(r.aidedFalse == 0, "SNR %.0f dB: predicted frame found in the RSM slot", c.snr);
    CHECK(r.wrongTime == 0, "SNR %.0f dB: %d wrong times", c.snr, r.wrongTime);
    CHECK(jitterMs <= c.maxJitterMs, "SNR %.0f dB: aided timing jitter %.2f ms", c.snr, jitterMs);
    CHECK(fabs(m / 6.0) < 1.0, "SNR %.0f dB: aided timing offset %.2f ms", c.snr, m / 6.0);
    printf("  SNR %4.1f dB: decoded %2d/60 (threshold decisions %2d), known-frame search %2d/60, timing %+.2f ms +/- %.2f ms\n",
           c.snr, r.frames, r.specFrames, r.aided, m / 6.0, jitterMs);
  }
}

// Run each SNR without and with the alarm silence.
// The alarm must not cause a wrong frame, and it must not cost more than 3 frames.
static void testAlarm() {
  printf("== demodulator: alarm ringing between the frames, 60 frames\n");
  const uint32_t epoch0 = utc("2026-11-12 19:48:57");
  struct { double snr; } cases[] = {{25}, {18}, {12}};
  for (auto &c : cases) {
    DemodRun quiet = runSynth(c.snr, 1000.0, 60, epoch0);
    DemodRun ring = runSynth(c.snr, 1000.0, 60, epoch0, 0.0, 0.0, 0.0, true);
    CHECK(ring.wrongTime == 0 && ring.aidedFalse == 0, "SNR %.0f dB: wrong frames while ringing", c.snr);
    CHECK(ring.frames >= quiet.frames - 3, "SNR %.0f dB: %d decoded while ringing, %d without", c.snr, ring.frames, quiet.frames);
    CHECK(ring.aided >= quiet.aided - 3, "SNR %.0f dB: %d aided while ringing, %d without", c.snr, ring.aided, quiet.aided);
    printf("  SNR %4.1f dB: decoded %2d/60 (without alarm %2d), known-frame search %2d/60 (%2d)\n",
           c.snr, ring.frames, quiet.frames, ring.aided, quiet.aided);
  }
}

// Test the IPv6 text functions of src/Ip6Text.h: parse, format, partial and shortForm.
// Check the Bluetooth clock protocols: the family of a device and the bytes for each family.
// The moment is 2026-12-04 10:52:27 local time, UTC+1, a Friday.
static void testBleProtos() {
  using namespace bleproto;
  auto kind = [](const char *name, bool cts, bool env) { return recognize(Adv{name, cts, env}); };
  CHECK(kind("InfiniTime", false, false) == Kind::Cts, "ble: InfiniTime");
  CHECK(kind("", true, false) == Kind::Cts, "ble: 0x1805");
  CHECK(kind("ATC_1234", false, true) == Kind::Pvvx, "ble: PVVX");
  CHECK(kind("Qingping BT Clock Lite", false, false) == Kind::Qingping, "ble: Qingping");
  CHECK(kind("TP358 (52C6)", false, false) == Kind::ThermoPro, "ble: TP358");
  CHECK(kind("TP393", false, false) == Kind::ThermoPro, "ble: TP393");
  CHECK(kind("LYWSD02", false, false) == Kind::Lywsd02, "ble: LYWSD02");
  CHECK(kind("LYWSD02MMC", false, false) == Kind::None, "ble: other name");
  CHECK(kind("phone", false, false) == Kind::None, "ble: not a clock");
  CHECK(kind("CASIO GW-B5600", false, false) == Kind::Casio, "ble: Casio");
  CHECK(kind("CASIO GW-BX5600", false, false) == Kind::None, "ble: Casio with another protocol");
  // Casio sessions: GW-B5600 has 3 + 6 + 6 registers, GA-B2100 1 + 2 + 2, GBD-200 1 + 2.
  auto steps = [](const char *model) {
    CasioModel cm = casioModel(model);
    uint8_t r[2];
    int n = 0;
    while (casioStep(cm, n, r)) n++;
    return n;
  };
  CHECK(steps("GW-B5600") == 15, "ble: Casio GW steps");
  CHECK(steps("GA-B2100") == 5, "ble: Casio GA steps");
  CHECK(steps("GBD-200") == 3, "ble: Casio GBD steps");
  {
    CasioModel cm = casioModel("GW-B5600");
    uint8_t r[2];
    casioStep(cm, 2, r);
    CHECK(r[0] == 0x1D && r[1] == 4, "ble: Casio third DST register");
    casioStep(cm, 14, r);
    CHECK(r[0] == 0x1F && r[1] == 5, "ble: Casio last city name");
    uint8_t reg[14] = {0x1D, 0, 1, 2, 0};
    Moment summer = {0, 7200, 3600, 2026, 7, 1, 12, 0, 0, 3, 0};
    casioAdjust(reg, 14, summer);
    CHECK(reg[3] == 3, "ble: Casio DST bit");
  }

  Moment m = {1796377947, 3600, 0, 2026, 12, 4, 10, 52, 27, 5, 128};
  uint8_t b[kMaxPayload];
  auto same = [&](Kind k, std::initializer_list<uint8_t> want) {
    int n = payload(k, m, b);
    return n == (int)want.size() && std::equal(want.begin(), want.end(), b);
  };
  CHECK(same(Kind::Cts, {0xEA, 0x07, 12, 4, 10, 52, 27, 5, 128, 0}), "ble: CTS bytes");
  CHECK(same(Kind::Pvvx, {0x23, 0x6B, 0x9B, 0x12, 0x6B}), "ble: PVVX bytes");
  CHECK(same(Kind::Qingping, {0x05, 0x09, 0x6B, 0x9B, 0x12, 0x6B}), "ble: Qingping bytes");
  CHECK(same(Kind::ThermoPro, {0xA5, 26, 12, 4, 10, 52, 27, 5, 1, 0x5A}), "ble: ThermoPro bytes");
  CHECK(same(Kind::Casio, {0x09, 0xEA, 0x07, 12, 4, 10, 52, 27, 5, 128, 1}), "ble: Casio bytes");
  CHECK(same(Kind::Lywsd02, {0x5B, 0x8D, 0x12, 0x6B, 1}), "ble: LYWSD02 bytes");
  CHECK(payload(Kind::None, m, b) == 0, "ble: no bytes for an unknown device");
  // A zone of -3 h 30 min: the hour count rounds down to -4.
  m.offsetS = -12600;
  payload(Kind::Lywsd02, m, b);
  CHECK((int8_t)b[4] == -4, "ble: LYWSD02 half-hour zone");
  uint8_t info[2];
  m.offsetS = 7200; m.dstS = 3600;
  localInfo(m, info);
  CHECK(info[0] == 4 && info[1] == 4, "ble: local time information");
  uint8_t dst[8];
  Moment ch = {0, 3600, 0, 2027, 3, 28, 2, 0, 0, 7, 0};
  timeWithDst(true, ch, 3600, dst);
  const uint8_t wantDst[8] = {0xEB, 0x07, 3, 28, 2, 0, 0, 4};
  CHECK(!memcmp(dst, wantDst, 8), "ble: time with DST");
  timeWithDst(false, ch, 0, dst);
  CHECK(dst[0] == 0 && dst[7] == 255, "ble: time with DST, not known");
  uint8_t st[2];
  updateState(false, st);
  CHECK(st[0] == 0 && st[1] == 2, "ble: update state");
}

// Check the astronomy of the home panels against published values.
static void testAstro() {
  // Warsaw (52.23 N, 21.01 E), 20 June 2026: sunrise 02:14 UTC, sunset 19:00 UTC (to 3 min).
  double day = 1781913600.0;
  astro::RiseSet w = astro::riseSet(false, day, day + 86400, 52.23, 21.01);
  CHECK(fabs(w.rise - (day + 2 * 3600 + 14 * 60)) < 180, "sunrise Warsaw: %.0f s off", w.rise - (day + 2 * 3600 + 14 * 60));
  CHECK(fabs(w.set - (day + 19 * 3600)) < 180, "sunset Warsaw: %.0f s off", w.set - (day + 19 * 3600));
  // Near the pole the sun does not rise in winter and does not set in summer.
  astro::RiseSet pn = astro::riseSet(false, 1797638400.0, 1797638400.0 + 86400, 80, 0); // 21 Dec 2026
  CHECK(pn.alwaysDown && !pn.rise, "polar night");
  astro::RiseSet pd = astro::riseSet(false, day, day + 86400, 80, 0);
  CHECK(pd.alwaysUp && !pd.set, "polar day");
  // GMST, Meeus example 12.a: 10 April 1987 0 h UT = 13 h 10 min 46.3668 s.
  double g = astro::gmst(545011200.0) / 15.0 * 3600.0;
  CHECK(fabs(g - (13 * 3600 + 10 * 60 + 46.3668)) < 0.1, "GMST: %.3f s off", g - (13 * 3600 + 10 * 60 + 46.3668));
  // Moon phases of December 2024: new moon 1 Dec 06:21 UTC, full moon 15 Dec 09:02 UTC (to 30 min).
  double from = 1733011200.0; // 1 Dec 2024 00:00 UTC
  double nm = astro::nextPhase(from, 0), fm = astro::nextPhase(from, 180);
  CHECK(fabs(nm - (from + 6 * 3600 + 21 * 60)) < 1800, "new moon: %.0f s off", nm - (from + 6 * 3600 + 21 * 60));
  CHECK(fabs(fm - (from + 14 * 86400 + 9 * 3600 + 2 * 60)) < 1800, "full moon: %.0f s off", fm - (from + 14 * 86400 + 9 * 3600 + 2 * 60));
  CHECK(astro::phaseIndex(0) == 0 && astro::phaseIndex(45) == 1 && astro::phaseIndex(92) == 2 && astro::phaseIndex(180) == 4 &&
        astro::phaseIndex(270) == 6 && astro::phaseIndex(350) == 7 && astro::phaseIndex(357) == 0, "moon phase names");
  CHECK(fabs(astro::illumination(180) - 1) < 1e-9 && fabs(astro::illumination(90) - 0.5) < 1e-9, "moon illumination");
  // ISO weeks: 1 Jan 2026 (Thursday) is week 1, 31 Dec 2026 (Thursday) is week 53,
  // 1 Jan 2027 (Friday) is still week 53, 30 Dec 2024 (Monday) is week 1 of 2025.
  CHECK(astro::isoWeek(2026, 0, 4) == 1, "ISO week 1 Jan 2026");
  CHECK(astro::isoWeek(2026, 364, 4) == 53, "ISO week 31 Dec 2026");
  CHECK(astro::isoWeek(2027, 0, 5) == 53, "ISO week 1 Jan 2027");
  CHECK(astro::isoWeek(2024, 364, 1) == 1, "ISO week 30 Dec 2024");
}

static void testIp6() {
  printf("== IPv6 address text\n");
  // Valid addresses and their short form (RFC 5952).
  struct { const char *in, *shortForm; } good[] = {
    {"2001:db8::1", "2001:db8::1"}, {"::", "::"}, {"::1", "::1"}, {"fe80::", "fe80::"},
    {"1:2:3:4:5:6:7:8", "1:2:3:4:5:6:7:8"}, {"2001:0db8:0000:0000:0000:0000:0000:0001", "2001:db8::1"},
    {"1:0:0:2:0:0:0:3", "1:0:0:2::3"}, {"FD00::1:0:0:1", "fd00::1:0:0:1"}, {"1:2:3:4:5:6:7::", "1:2:3:4:5:6:7:0"},
  };
  for (auto &g : good) {
    uint8_t a[16];
    char f[40] = "";
    bool ok = ip6::parse(g.in, a);
    if (ok) ip6::format(a, f);
    CHECK(ok && !strcmp(f, g.shortForm), "%s -> %s, want %s", g.in, ok ? f : "rejected", g.shortForm);
    CHECK(ip6::partial(g.in), "%s is not accepted while typing", g.in);
  }
  // Text that is not a complete, valid address.
  const char *bad[] = {"", "1", "1:2:3:4:5:6:7", "1:2:3:4:5:6:7:8:9", ":1", "1:", "1::2::3", "12345::", "g::", "::1:2:3:4:5:6:7:8", "1:::2"};
  for (const char *b : bad) {
    uint8_t a[16];
    CHECK(!ip6::parse(b, a), "\"%s\" accepted as an address", b);
  }
  // Text that the keypad accepts while the user types an address, and text that it stops.
  const char *typing[] = {"", ":", "2", "2a02:", "2a02:a31a:e13f:1c1d:", "1:2:3:4:5:6:7:", "1::", "1::2:"};
  for (const char *t : typing) CHECK(ip6::partial(t), "\"%s\" stopped while typing", t);
  const char *stopped[] = {"12345", "1:2:3:4:5:6:7:8:", "1::2::", ":::", "1:2:3:4:5:6:7:8::", "x"};
  for (const char *t : stopped) CHECK(!ip6::partial(t), "\"%s\" let through", t);
  // Narrow form: groups from the two ends with ".." between them, at most maxChars characters.
  uint8_t a[16];
  char sh[40];
  ip6::parse("2a02:a31a:e13f:1c1d:f612:faff:fe5b:9cd8", a);
  ip6::shortForm(a, sh, sizeof(sh), 22);
  CHECK(!strcmp(sh, "2a02:a31a..fe5b:9cd8"), "short form %s", sh);
  ip6::shortForm(a, sh, sizeof(sh), 16);
  CHECK(strlen(sh) <= 16, "short form %s longer than 16", sh);
  printf("  parse, format, typing checks done; short forms \"2a02:a31a..fe5b:9cd8\", \"%s\"\n", sh);
}

int main() {
  testVectors();
  testIp6();
  testBleProtos();
  testAstro();
  testDemod();
  testTracking();
  testWeak();
  testAlarm();
  if (failures) {
    printf("\n%d FAILURES\n", failures);
    return 1;
  }
  printf("\nALL TESTS PASSED\n");
  return 0;
}
