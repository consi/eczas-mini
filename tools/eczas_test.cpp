// Host test for the e-Czas frame decoder and demodulator.
// Vectors from the e-CzasPL receiver spec, sec. 7; synthetic demod
// test per sec. 6 (20 frames, phase 0/-35.2 deg, 19 ms linear ramps, white noise,
// SNR given as tone power vs noise power in 50 Hz).
//
// Build & run: make test
#include "../src/Frame.h"
#include "../src/Demod.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <vector>

static int failures = 0;
#define CHECK(cond, ...) do { \
  if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } \
} while (0)

// ---------------- helpers ----------------

static void bytesToBits(const uint8_t *bytes, int nBytes, uint8_t *bits) {
  for (int i = 0; i < nBytes * 8; i++) bits[i] = (bytes[i / 8] >> (7 - (i % 8))) & 1;
}

static uint32_t utc(const char *iso) { // "2026-11-12 19:48:57"
  struct tm tm = {};
  sscanf(iso, "%d-%d-%d %d:%d:%d", &tm.tm_year, &tm.tm_mon, &tm.tm_mday, &tm.tm_hour, &tm.tm_min, &tm.tm_sec);
  tm.tm_year -= 1900;
  tm.tm_mon -= 1;
  return (uint32_t)timegm(&tm);
}

static void fmtUtc(uint32_t epoch, char *buf) {
  time_t t = epoch;
  struct tm tm;
  gmtime_r(&t, &tm);
  strftime(buf, 32, "%Y-%m-%d %H:%M:%S", &tm);
}

// Decode a frame given as the 9 bytes after "55 55 60"
static eczas::FrameError decode9(const uint8_t b9[9], eczas::Frame &out, uint32_t minEpoch = 1700000000) {
  uint8_t full[12] = {0x55, 0x55, 0x60};
  memcpy(full + 3, b9, 9);
  uint8_t bits[96];
  bytesToBits(full, 12, bits);
  return eczas::decodeFrame(bits, minEpoch, out);
}

// ---------------- frame decoder tests (spec sec. 7) ----------------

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
    // RSM frame 55 55 1F 35 60 42 6F 00 D7 93 1C 07 (antenna): bits 8..23 = 0x551F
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

// Deterministic gaussian noise
static uint64_t rngState = 0x243F6A8885A308D3ULL;
static double gauss() {
  rngState = rngState * 6364136223846793005ULL + 1442695040888963407ULL;
  double u1 = ((rngState >> 11) & 0x1FFFFFFFFFFFFFULL) / double(1ULL << 53);
  rngState = rngState * 6364136223846793005ULL + 1442695040888963407ULL;
  double u2 = ((rngState >> 11) & 0x1FFFFFFFFFFFFFULL) / double(1ULL << 53);
  return sqrt(-2.0 * log(u1 + 1e-300)) * cos(2.0 * M_PI * u2);
}

struct DemodRun {
  int frames = 0;
  int wrongTime = 0;
  int specFrames = 0;   // decoded from the spec's threshold decisions alone
  float snrDb = 0;      // the demodulator's own reading near the end of the transmission
  int aided = 0;        // slots where the known-frame search found its frame
  int aidedFalse = 0;   // ... found one in the RSM slot (must stay 0)
  std::vector<double> aidedErr; // its timing error, in 6 kHz samples
  std::vector<int64_t> peakDelay; // nPeak - (bit0 boundary + 26*120), in samples; expect ~228
};

// One synthetic transmission: `nFrames` e-Czas frames at 3 s slots starting at
// sample `guard`, one RSM frame inserted in the middle, then silence.
// SNR = tone power vs noise power in 50 Hz.
static DemodRun runSynth(double snrDb, double toneHz, int nFrames, uint32_t epoch0,
                         double driftHzPerS = 0.0, double jamHz = 0.0, double jamAmp = 0.0) {
  const int fs = 6000;
  const int guard = 24000;              // 4 s: tone acquisition needs 1.37 s
  const int slot = 18000;               // 3 s
  const int slots = nFrames + 1;        // +1 RSM frame
  const int total = guard + slots * slot + 6000;
  std::vector<float> sig(total);

  // Phase target per sample: idle state 1 (0 deg), state 0 = -35.2 deg.
  // Transition: linear 19 ms = 114-sample ramp STARTING at the bit boundary
  // (this reproduces the spec's 558 ms bit0->peak constant with these filters).
  auto phaseAt = [&](int n) -> double {
    if (n < guard || n >= guard + slots * slot) return 0.0;
    int rel = n - guard;
    int frame = rel / slot;
    int fr = rel % slot;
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
    if (fr >= 96 * 120) { // tail of the slot: ramp back to idle, then state 1
      int r = fr - 96 * 120;
      if (r < 114) return ph(95) + (0.0 - ph(95)) * r / 114.0;
      return 0.0;
    }
    int k = fr / 120;
    int r = fr % 120;
    if (r < 114) { // ramp from previous state (idle before bit 0)
      double prev = ph(k - 1), cur = ph(k);
      return prev + (cur - prev) * r / 114.0;
    }
    return ph(k);
  };

  double sigma = sqrt(0.5 * 3000.0 / 50.0 / pow(10.0, snrDb / 10.0)); // amplitude 1 tone
  double carrier = 0.0; // carrier phase, integrated so the tone can drift
  for (int n = 0; n < total; n++) {
    carrier += 2.0 * M_PI * (toneHz + driftHzPerS * n / fs) / fs;
    double ph = carrier + phaseAt(n) * M_PI / 180.0;
    sig[n] = (float)(cos(ph) + jamAmp * cos(2.0 * M_PI * jamHz * n / fs) + sigma * gauss());
  }

  DemodRun res;
  eczas::Demod demod;
  if (jamAmp > 0) demod.setNoSignalTimeoutS(8.0f);
  struct Ctx { DemodRun *res; uint32_t epoch0; int guard, slot, rsmSlot; eczas::Demod *d; } ctx{&res, epoch0, guard, slot, nFrames / 2, &demod};
  demod.setFrameCallback([](const eczas::Demod::FrameEvent &ev, void *vctx) {
    Ctx *c = (Ctx *)vctx;
    uint16_t pre = 0;
    for (int i = 0; i < 16; i++) pre = (uint16_t)((pre << 1) | ev.bits[i]);
    if (__builtin_popcount(pre ^ 0x5555) <= 1) c->d->noteSignal();
    // as the firmware: coherent decisions first, threshold decisions as the fallback
    eczas::Frame f, fs;
    bool specOk = eczas::decodeFrame(ev.bitsAlt, 1700000000, fs) == eczas::FrameError::Ok;
    if (specOk) c->res->specFrames++;
    eczas::FrameError e = eczas::decodeFrameSoft(ev.bits, ev.soft, 4, 1700000000, f);
    if (e != eczas::FrameError::Ok) {
      if (!specOk) return; // RSM / noise candidates rejected here
      f = fs;
    }
    c->res->frames++;
    // which slot should this be? (e-Czas index skips the inserted RSM slot)
    int64_t bit0 = (int64_t)llround((double)ev.nPeak - 26.0 * 120.0 - eczas::Demod::kPeakDelayMs * 6.0);
    int frame = (int)((bit0 - c->guard + c->slot / 2) / c->slot);
    int eczasIdx = frame - (frame > c->rsmSlot ? 1 : 0);
    uint32_t wantEpoch = c->epoch0 + 3u * eczasIdx;
    if (f.epoch != wantEpoch) { c->res->wrongTime++; return; }
    c->res->peakDelay.push_back((int64_t)ev.nPeak - (c->guard + (int64_t)frame * c->slot) - 26 * 120);
  }, &ctx);
  // known-frame search, as the firmware runs it once the clock is set
  demod.setAidedCallback([](const eczas::Demod::AidedEvent &ev, void *vctx) {
    Ctx *c = (Ctx *)vctx;
    if (!ev.good()) return;
    int frame = (int)ev.tag;
    if (frame == c->rsmSlot) { c->res->aidedFalse++; return; }
    c->res->aided++;
    c->res->aidedErr.push_back(ev.nPeak - (c->guard + (double)frame * c->slot + 26 * 120 + eczas::Demod::kPeakDelayMs * 6.0));
  }, &ctx);
  int nextSlot = 0;

  // feed in irregular chunks, like the firmware does
  size_t pos = 0;
  while (pos < sig.size()) {
    size_t chunk = 137 + (pos % 71);
    if (chunk > sig.size() - pos) chunk = sig.size() - pos;
    if (nextSlot < slots && pos + 1800 >= (size_t)(guard + nextSlot * slot) && demod.tuned() && !demod.expecting()) {
      // predict the slot's e-Czas frame, with the clock 3 ms off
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
  CHECK(demod.tuned(), "demod did not tune");
  double endHz = toneHz + driftHzPerS * total / fs;
  CHECK(fabs(demod.toneHz() - endHz) < 2.0 + 4.5 * fabs(driftHzPerS) /* loop lag = rate / 0.25 */, "tone %.2f Hz, want %.1f", demod.toneHz(), endHz);
  return res;
}

static void testDemod() {
  const uint32_t epoch0 = utc("2026-11-12 19:48:57");
  struct { double snr; int want; int slack; } cases[] = {
    {30, 20, 0}, {25, 20, 1}, {22, 14, 1}, {20, 10, 2}, {18, 1, 1},
  };
  // `want` is the spec's reference yield (threshold decisions); the coherent
  // decisions must not do worse anywhere and clearly better at low SNR.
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
      // spec: 558 ms from bit-0 boundary to the bit-26 sample = 3348 samples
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

static void testTracking() {
  const uint32_t epoch0 = utc("2026-11-12 19:48:57");
  printf("== demodulator: tone tracking\n");
  { // 0.8 Hz/s: 54 Hz over the run, beyond the +/-25 Hz a fixed mixer survives
    DemodRun r = runSynth(25, 1300.0, 20, epoch0, 0.8);
    CHECK(r.frames >= 19, "drifting tone: %d/20 frames", r.frames);
    CHECK(r.wrongTime == 0, "drifting tone: %d wrong times", r.wrongTime);
    printf("  drift 0.8 Hz/s from 1300 Hz: %2d/20 frames, wrong %d\n", r.frames, r.wrongTime);
  }
  { // interference line 6 dB above the carrier: found on the second search
    DemodRun r = runSynth(25, 1000.0, 20, epoch0, 0.0, 1320.0, 2.0);
    CHECK(r.frames >= 14, "jammed: %d/20 frames", r.frames);
    CHECK(r.wrongTime == 0, "jammed: %d wrong times", r.wrongTime);
    printf("  carrier 1000 Hz + line at 1320 Hz (+6 dB): %2d/20 frames, wrong %d\n", r.frames, r.wrongTime);
  }
}

// Weak signal: what the coherent decisions add before the clock is set, and
// what the known-frame search adds after.
static void testWeak() {
  const uint32_t epoch0 = utc("2026-11-12 19:48:57");
  printf("== demodulator: weak signal, 60 frames\n");
  struct { double snr; int minFrames, minAided; double maxJitterMs; } cases[] = {
    {18, 36, 60, 1.0}, {16, 20, 60, 1.2}, {12, 0, 58, 2.0}, {8, 0, 40, 3.5},
  };
  for (auto &c : cases) {
    DemodRun r = runSynth(c.snr, 1000.0, 60, epoch0);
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

int main() {
  testVectors();
  testDemod();
  testTracking();
  testWeak();
  if (failures) {
    printf("\n%d FAILURES\n", failures);
    return 1;
  }
  printf("\nALL TESTS PASSED\n");
  return 0;
}
