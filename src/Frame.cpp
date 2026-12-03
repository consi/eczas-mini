#include "Frame.h"
#include <string.h>

namespace eczas {
namespace {

// ---- GF(16) with polynomial x^4 + x + 1, alpha = 2 (spec sec. 2.2) ----
uint8_t gfExp[30];
uint8_t gfLog[16];
bool gfReady = false;

void gfInit() {
  if (gfReady) return;
  uint8_t x = 1;
  for (int i = 0; i < 15; i++) {
    gfExp[i] = x;
    gfLog[x] = (uint8_t)i;
    x <<= 1;
    if (x & 0x10) x ^= 0x13; // x^4 + x + 1
  }
  for (int i = 15; i < 30; i++) gfExp[i] = gfExp[i - 15];
  gfReady = true;
}

uint8_t gmul(uint8_t a, uint8_t b) { return (a && b) ? gfExp[gfLog[a] + gfLog[b]] : 0; }
uint8_t gdiv(uint8_t a, uint8_t b) { return a ? gfExp[(gfLog[a] + 15 - gfLog[b]) % 15] : 0; }

// Horner evaluation of c(x) = sum c_i x^i at x
uint8_t polyEval(const uint8_t *c, int n, uint8_t x) {
  uint8_t r = 0;
  for (int i = n - 1; i >= 0; i--) r = gmul(r, x) ^ c[i];
  return r;
}

// ---- CRC-8: poly 0x07, init 0x00, MSB first, no final XOR (spec sec. 2.3) ----
uint8_t crc8(const uint8_t *data, int n) {
  uint8_t crc = 0;
  for (int i = 0; i < n; i++) {
    crc ^= data[i];
    for (int b = 0; b < 8; b++) crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x07) : (uint8_t)(crc << 1);
  }
  return crc;
}

// Scramble sequence for bits 27..63 (spec sec. 2.1): 0x0A47554D2B truncated to 37 bits,
// first (MSB) bit of the 37-bit word XORs bit 27.
uint8_t scrambleBit(int i) { return (0x0A47554D2BULL >> (36 - i)) & 1; }

// ---- RS(15,9) decode: syndromes, Berlekamp-Massey, Chien, Forney (spec sec. 3 step 4) ----
// c[0..14]: c_i is the coefficient of x^i (c0..c8 = D0..D8, c9..c14 = P0..P5).
// Returns number of corrected symbols, or -1 on failure.
int rsCorrect(uint8_t c[15]) {
  uint8_t s[7]; // s[r] = syndrome S_r = c(alpha^r), r = 1..6
  bool nonzero = false;
  for (int r = 1; r <= 6; r++) {
    s[r] = polyEval(c, 15, gfExp[r]);
    if (s[r]) nonzero = true;
  }
  if (!nonzero) return 0;

  // Berlekamp-Massey: error locator Lambda(x), degree L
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

  // Chien search: position i is in error when Lambda(alpha^-i) = 0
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

  for (int k = 0; k < L; k++) {
    int p = pos[k];
    uint8_t xinv = gfExp[(15 - p) % 15];
    uint8_t om = 0, xp = 1;
    for (int j = 0; j < 6; j++) { om ^= gmul(omega[j], xp); xp = gmul(xp, xinv); }
    uint8_t lp = 0; // Lambda'(x): only odd powers survive in GF(2)
    for (int j = 1; j <= L; j += 2) {
      uint8_t xj = 1;
      for (int e = 0; e < j - 1; e++) xj = gmul(xj, xinv);
      lp ^= gmul(lambda[j], xj);
    }
    if (lp == 0) return -1;
    c[p] ^= gdiv(om, lp);
  }

  // Verify: all syndromes must now be zero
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

  // 1. sync word: bits 8..23 vs 0x5560, at most 1 bit different
  uint16_t sw = 0;
  for (int i = 8; i < 24; i++) sw = (uint16_t)((sw << 1) | bits[i]);
  if (__builtin_popcount(sw ^ 0x5560) > 1) return FrameError::BadSync;

  // 2. marker bits 24..26 = 101 exactly
  if (bits[24] != 1 || bits[25] != 0 || bits[26] != 1) return FrameError::BadMarker;

  // 3. codeword symbols: D0..D8 = bits 27..62, P0..P5 = bits 64..87 (as transmitted)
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

  // 4. RS decode (hard decisions, t = 3)
  int corr = rsCorrect(c);
  if (corr < 0) return FrameError::RsUncorrectable;

  // 5. CRC-8 over bits 24..63 as transmitted (corrected D nibbles, bit 63 as received)
  uint8_t bytes[5] = {0, 0, 0, 0, 0};
  uint8_t nbits[40];
  nbits[0] = 1; nbits[1] = 0; nbits[2] = 1;
  for (int i = 0; i < 36; i++) nbits[3 + i] = (c[i / 4] >> (3 - (i % 4))) & 1;
  nbits[39] = bits[63];
  for (int i = 0; i < 40; i++) bytes[i / 8] = (uint8_t)((bytes[i / 8] << 1) | nbits[i]);
  uint8_t crcRx = 0;
  for (int i = 88; i < 96; i++) crcRx = (uint8_t)((crcRx << 1) | bits[i]);
  if (crc8(bytes, 5) != crcRx) return FrameError::BadCrc;

  // 6. descramble bits 27..63
  uint8_t d[37];
  for (int i = 0; i < 36; i++) d[i] = ((c[i / 4] >> (3 - (i % 4))) & 1) ^ scrambleBit(i);
  d[36] = bits[63] ^ scrambleBit(36);

  // 7. fields
  uint32_t S = 0;
  for (int i = 0; i < 30; i++) S = (S << 1) | d[i];
  out.tz0 = d[30]; out.tz1 = d[31];
  out.ls = d[32]; out.lss = d[33];
  out.tzc = d[34];
  out.sk0 = d[35]; out.sk1 = d[36];
  out.rsCorr = (uint8_t)corr;

  uint64_t epoch = 946684800ULL + 3ULL * S;
  if (epoch < minEpoch) return FrameError::TimeTooOld;
  out.epoch = (uint32_t)epoch;
  return FrameError::Ok;
}

FrameError decodeFrameSoft(const uint8_t bits[96], const float rel[96], int flips, uint32_t minEpoch, Frame &out) {
  FrameError first = decodeFrame(bits, minEpoch, out);
  if (first == FrameError::Ok || first == FrameError::BadSync || first == FrameError::BadMarker) return first;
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

  // descrambled bits 27..63
  uint8_t d[37];
  for (int i = 0; i < 30; i++) d[i] = (S >> (29 - i)) & 1;
  d[30] = tz0; d[31] = tz1; d[32] = ls; d[33] = lss; d[34] = tzc; d[35] = sk0; d[36] = sk1;

  // scrambled bits -> data symbols D0..D8 (bits 27..62) and bit 63
  uint8_t c[15] = {0};
  uint8_t scr[36];
  for (int i = 0; i < 36; i++) scr[i] = d[i] ^ scrambleBit(i);
  for (int i = 0; i < 9; i++)
    for (int b = 0; b < 4; b++) c[i] = (uint8_t)((c[i] << 1) | scr[4 * i + b]);
  uint8_t bit63 = d[36] ^ scrambleBit(36);

  // RS parity: solve sum_i c_i alpha^(i*r) + sum_j P_j alpha^((9+j)*r) = 0, r = 1..6
  uint8_t A[6][7]; // augmented matrix [A | rhs]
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
  // Gaussian elimination over GF(16)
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

  // assemble bits 24..95
  uint8_t bits[72];
  bits[0] = 1; bits[1] = 0; bits[2] = 1;
  for (int i = 0; i < 36; i++) bits[3 + i] = scr[i];
  bits[39] = bit63;
  for (int i = 0; i < 24; i++) bits[40 + i] = (c[9 + i / 4] >> (3 - (i % 4))) & 1;
  uint8_t bytes[5] = {0};
  for (int i = 0; i < 40; i++) bytes[i / 8] = (uint8_t)((bytes[i / 8] << 1) | bits[i]);
  uint8_t crc = crc8(bytes, 5);
  for (int i = 0; i < 8; i++) bits[64 + i] = (crc >> (7 - i)) & 1;

  memset(out9, 0, 9);
  for (int i = 0; i < 72; i++) out9[i / 8] |= (uint8_t)(bits[i] << (7 - (i % 8)));
}

} // namespace eczas
