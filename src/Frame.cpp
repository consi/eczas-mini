#include "Frame.h"
#include <string.h>

namespace eczas {
namespace {

// ---- GF(16): the 16-value number field of the RS symbols (spec sec. 2.2) ----
// Polynomial x^4 + x + 1, alpha = 2. gfExp[i] = alpha^i. gfLog is the inverse table.
// gfExp has 30 entries, thus gmul needs no modulo.
uint8_t gfExp[30];
uint8_t gfLog[16];
bool gfReady = false;

// Fill the tables one time. decodeFrame and encodeFrame call this first.
void gfInit() {
  if (gfReady) return;
  uint8_t x = 1;
  for (int i = 0; i < 15; i++) {
    gfExp[i] = x;
    gfLog[x] = (uint8_t)i;
    x <<= 1;
    if (x & 0x10) x ^= 0x13; // reduce by x^4 + x + 1
  }
  for (int i = 15; i < 30; i++) gfExp[i] = gfExp[i - 15];
  gfReady = true;
}

// Multiply and divide in GF(16) with the tables. b must not be 0 in gdiv.
uint8_t gmul(uint8_t a, uint8_t b) { return (a && b) ? gfExp[gfLog[a] + gfLog[b]] : 0; }
uint8_t gdiv(uint8_t a, uint8_t b) { return a ? gfExp[(gfLog[a] + 15 - gfLog[b]) % 15] : 0; }

// Calculate c(x) = sum c_i x^i at x with the Horner method. n is the number of coefficients.
uint8_t polyEval(const uint8_t *c, int n, uint8_t x) {
  uint8_t r = 0;
  for (int i = n - 1; i >= 0; i--) r = gmul(r, x) ^ c[i];
  return r;
}

// ---- CRC-8: poly 0x07, init 0x00, MSB first, no final XOR (spec sec. 2.3) ----
// Return the CRC-8 of n bytes.
uint8_t crc8(const uint8_t *data, int n) {
  uint8_t crc = 0;
  for (int i = 0; i < n; i++) {
    crc ^= data[i];
    for (int b = 0; b < 8; b++) crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x07) : (uint8_t)(crc << 1);
  }
  return crc;
}

// Return bit i (0..36) of the scramble sequence for frame bits 27..63 (spec sec. 2.1).
// The sequence is the low 37 bits of 0x0A47554D2B. Its MSB goes with frame bit 27.
uint8_t scrambleBit(int i) { return (0x0A47554D2BULL >> (36 - i)) & 1; }

// ---- RS(15,9) decoder: syndromes, Berlekamp-Massey, Chien, Forney (spec sec. 3 step 4) ----
// Correct up to 3 wrong symbols in the codeword c, in place.
// c[0..14]: c_i is the coefficient of x^i (c0..c8 = D0..D8, c9..c14 = P0..P5).
// Return the number of corrected symbols, or -1 if the correction fails.
int rsCorrect(uint8_t c[15]) {
  uint8_t s[7]; // s[r] = syndrome S_r = c(alpha^r), r = 1..6. All zero: no error
  bool nonzero = false;
  for (int r = 1; r <= 6; r++) {
    s[r] = polyEval(c, 15, gfExp[r]);
    if (s[r]) nonzero = true;
  }
  if (!nonzero) return 0;

  // Berlekamp-Massey: find the error locator Lambda(x). Its degree L is the number of errors.
  uint8_t lambda[7] = {1}, B[7] = {1}, T[7];
  int L = 0, m = 1;
  uint8_t b = 1;
  for (int n = 0; n < 6; n++) {
    uint8_t d = s[n + 1];
    for (int i = 1; i <= L; i++) d ^= gmul(lambda[i], s[n + 1 - i]);
    if (d == 0) { m++; continue; }
    uint8_t coef = gdiv(d, b);
    if (2 * L <= n) {
      memcpy(T, lambda, sizeof(T));
      for (int i = 0; i + m <= 6; i++) lambda[i + m] ^= gmul(coef, B[i]);
      L = n + 1 - L;
      memcpy(B, T, sizeof(B));
      b = d;
      m = 1;
    } else {
      for (int i = 0; i + m <= 6; i++) lambda[i + m] ^= gmul(coef, B[i]);
      m++;
    }
  }
  if (L > 3) return -1;

  // Chien search: try each position i. Symbol i is wrong if Lambda(alpha^-i) = 0.
  int pos[3], roots = 0;
  for (int i = 0; i < 15; i++) {
    uint8_t xinv = gfExp[(15 - i) % 15]; // alpha^-i
    uint8_t v = 0, xp = 1;
    for (int j = 0; j <= L; j++) { v ^= gmul(lambda[j], xp); xp = gmul(xp, xinv); }
    if (v == 0) {
      if (roots < 3) pos[roots] = i;
      roots++;
    }
  }
  if (roots != L) return -1;

  // Forney: Omega(x) = S(x)*Lambda(x) mod x^6 with S(x) = S1 + S2 x + ... + S6 x^5
  uint8_t omega[6] = {0};
  for (int i = 0; i < 6; i++)
    for (int j = 0; j + i < 6; j++) omega[i + j] ^= gmul(s[i + 1], lambda[j]);

  // The error value at position p is Omega(alpha^-p) / Lambda'(alpha^-p). XOR it into c[p].
  for (int k = 0; k < L; k++) {
    int p = pos[k];
    uint8_t xinv = gfExp[(15 - p) % 15];
    uint8_t om = 0, xp = 1;
    for (int j = 0; j < 6; j++) { om ^= gmul(omega[j], xp); xp = gmul(xp, xinv); }
    uint8_t lp = 0; // Lambda'(x), the derivative: only the odd powers of Lambda stay
    for (int j = 1; j <= L; j += 2) {
      uint8_t xj = 1;
      for (int e = 0; e < j - 1; e++) xj = gmul(xj, xinv);
      lp ^= gmul(lambda[j], xj);
    }
    if (lp == 0) return -1;
    c[p] ^= gdiv(om, lp);
  }

  // Check the result: all syndromes must be zero now.
  for (int r = 1; r <= 6; r++)
    if (polyEval(c, 15, gfExp[r]) != 0) return -1;
  return L;
}

} // namespace

const char *frameErrorName(FrameError e) {
  switch (e) {
    case FrameError::Ok: return "ok";
    case FrameError::BadSync: return "sync";
    case FrameError::BadMarker: return "101";
    case FrameError::RsUncorrectable: return "rs";
    case FrameError::BadCrc: return "crc";
    case FrameError::TimeTooOld: return "old";
  }
  return "?";
}

FrameError decodeFrame(const uint8_t bits[96], uint32_t minEpoch, Frame &out) {
  gfInit();

  // 1. Sync word: compare bits 8..23 with 0x5560. Accept at most 1 different bit.
  uint16_t sw = 0;
  for (int i = 8; i < 24; i++) sw = (uint16_t)((sw << 1) | bits[i]);
  if (__builtin_popcount(sw ^ 0x5560) > 1) return FrameError::BadSync;

  // 2. Bits 24..26 must be 1 0 1 with no error.
  if (bits[24] != 1 || bits[25] != 0 || bits[26] != 1) return FrameError::BadMarker;

  // 3. Build the RS symbols: D0..D8 = bits 27..62, P0..P5 = bits 64..87 (as transmitted).
  uint8_t c[15];
  for (int i = 0; i < 9; i++) {
    uint8_t v = 0;
    for (int b = 0; b < 4; b++) v = (uint8_t)((v << 1) | bits[27 + 4 * i + b]);
    c[i] = v;
  }
  for (int i = 0; i < 6; i++) {
    uint8_t v = 0;
    for (int b = 0; b < 4; b++) v = (uint8_t)((v << 1) | bits[64 + 4 * i + b]);
    c[9 + i] = v;
  }

  // 4. RS correction of up to 3 symbols. The input is the 0/1 bits only.
  int corr = rsCorrect(c);
  if (corr < 0) return FrameError::RsUncorrectable;

  // 5. CRC-8 over bits 24..63 as transmitted: 1 0 1, the corrected D symbols, bit 63 as received.
  uint8_t bytes[5] = {0, 0, 0, 0, 0};
  uint8_t nbits[40];
  nbits[0] = 1; nbits[1] = 0; nbits[2] = 1;
  for (int i = 0; i < 36; i++) nbits[3 + i] = (c[i / 4] >> (3 - (i % 4))) & 1;
  nbits[39] = bits[63];
  for (int i = 0; i < 40; i++) bytes[i / 8] = (uint8_t)((bytes[i / 8] << 1) | nbits[i]);
  uint8_t crcRx = 0;
  for (int i = 88; i < 96; i++) crcRx = (uint8_t)((crcRx << 1) | bits[i]);
  if (crc8(bytes, 5) != crcRx) return FrameError::BadCrc;

  // 6. Remove the scramble sequence from bits 27..63.
  uint8_t d[37];
  for (int i = 0; i < 36; i++) d[i] = ((c[i / 4] >> (3 - (i % 4))) & 1) ^ scrambleBit(i);
  d[36] = bits[63] ^ scrambleBit(36);

  // 7. Read the fields: S (30 bits), then the 7 status bits.
  uint32_t S = 0;
  for (int i = 0; i < 30; i++) S = (S << 1) | d[i];
  out.tz0 = d[30]; out.tz1 = d[31];
  out.ls = d[32]; out.lss = d[33];
  out.tzc = d[34];
  out.sk0 = d[35]; out.sk1 = d[36];
  out.rsCorr = (uint8_t)corr;

  // 946684800 is 2000-01-01 00:00:00 UTC as Unix time. S counts periods of 3 seconds.
  uint64_t epoch = 946684800ULL + 3ULL * S;
  if (epoch < minEpoch) return FrameError::TimeTooOld;
  out.epoch = (uint32_t)epoch;
  return FrameError::Ok;
}

FrameError decodeFrameSoft(const uint8_t bits[96], const float rel[96], int flips, uint32_t minEpoch, Frame &out) {
  // Try the normal decode first. Flipped bits cannot repair a bad sync word or marker.
  FrameError first = decodeFrame(bits, minEpoch, out);
  if (first == FrameError::Ok || first == FrameError::BadSync || first == FrameError::BadMarker) return first;
  // Find the `flips` least reliable bits in the range 27..95.
  if (flips > 6) flips = 6;
  int idx[6];
  bool used[96] = {false};
  for (int j = 0; j < flips; j++) {
    int best = -1;
    for (int k = 27; k < 96; k++)
      if (!used[k] && (best < 0 || rel[k] < rel[best])) best = k;
    idx[j] = best;
    used[best] = true;
  }
  // Try each combination of flipped bits. Stop at the first frame that decodes.
  uint8_t b[96];
  for (int mask = 1; mask < (1 << flips); mask++) {
    memcpy(b, bits, 96);
    for (int j = 0; j < flips; j++) if (mask & (1 << j)) b[idx[j]] ^= 1;
    Frame f;
    if (decodeFrame(b, minEpoch, f) == FrameError::Ok) { out = f; return FrameError::Ok; }
  }
  return first;
}

void encodeFrame(uint32_t epoch, uint8_t tz0, uint8_t tz1, uint8_t ls, uint8_t lss,
                 uint8_t tzc, uint8_t sk0, uint8_t sk1, uint8_t out9[9]) {
  gfInit();
  uint32_t S = (uint32_t)(((uint64_t)epoch - 946684800ULL) / 3ULL);

  // Field bits 27..63 before the scramble: S (30 bits), then the 7 status bits.
  uint8_t d[37];
  for (int i = 0; i < 30; i++) d[i] = (S >> (29 - i)) & 1;
  d[30] = tz0; d[31] = tz1; d[32] = ls; d[33] = lss; d[34] = tzc; d[35] = sk0; d[36] = sk1;

  // Scramble the bits. Pack bits 27..62 into the data symbols D0..D8. Keep bit 63 apart.
  uint8_t c[15] = {0};
  uint8_t scr[36];
  for (int i = 0; i < 36; i++) scr[i] = d[i] ^ scrambleBit(i);
  for (int i = 0; i < 9; i++)
    for (int b = 0; b < 4; b++) c[i] = (uint8_t)((c[i] << 1) | scr[4 * i + b]);
  uint8_t bit63 = d[36] ^ scrambleBit(36);

  // RS parity: the 6 syndromes must be zero. Thus solve 6 equations for P0..P5:
  // sum_i c_i alpha^(i*r) + sum_j P_j alpha^((9+j)*r) = 0, r = 1..6
  uint8_t A[6][7]; // matrix of the equations, with the right side in column 6
  for (int r = 1; r <= 6; r++) {
    uint8_t rhs = 0;
    for (int i = 0; i < 9; i++) {
      uint8_t x = 1;
      for (int e = 0; e < i * r; e++) x = gmul(x, 2);
      rhs ^= gmul(c[i], x);
    }
    for (int j = 0; j < 6; j++) {
      uint8_t x = 1;
      for (int e = 0; e < (9 + j) * r; e++) x = gmul(x, 2);
      A[r - 1][j] = x;
    }
    A[r - 1][6] = rhs;
  }
  // Solve with Gaussian elimination in GF(16). Column 6 then holds P0..P5.
  for (int col = 0; col < 6; col++) {
    int piv = col;
    while (piv < 6 && A[piv][col] == 0) piv++;
    for (int j = 0; j < 7; j++) { uint8_t t = A[col][j]; A[col][j] = A[piv][j]; A[piv][j] = t; }
    uint8_t inv = gdiv(1, A[col][col]);
    for (int j = col; j < 7; j++) A[col][j] = gmul(A[col][j], inv);
    for (int r = 0; r < 6; r++) {
      if (r == col || A[r][col] == 0) continue;
      uint8_t f = A[r][col];
      for (int j = col; j < 7; j++) A[r][j] ^= gmul(f, A[col][j]);
    }
  }
  for (int j = 0; j < 6; j++) c[9 + j] = A[j][6];

  // Put bits 24..95 together: 1 0 1, bits 27..63, the parity, then the CRC-8 of bits 24..63.
  uint8_t bits[72];
  bits[0] = 1; bits[1] = 0; bits[2] = 1;
  for (int i = 0; i < 36; i++) bits[3 + i] = scr[i];
  bits[39] = bit63;
  for (int i = 0; i < 24; i++) bits[40 + i] = (c[9 + i / 4] >> (3 - (i % 4))) & 1;
  uint8_t bytes[5] = {0};
  for (int i = 0; i < 40; i++) bytes[i / 8] = (uint8_t)((bytes[i / 8] << 1) | bits[i]);
  uint8_t crc = crc8(bytes, 5);
  for (int i = 0; i < 8; i++) bits[64 + i] = (crc >> (7 - i)) & 1;

  // Pack the 72 bits into 9 bytes, MSB first.
  memset(out9, 0, 9);
  for (int i = 0; i < 72; i++) out9[i / 8] |= (uint8_t)(bits[i] << (7 - (i % 8)));
}

} // namespace eczas
