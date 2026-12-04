// IPv6 addresses as text. This file reads the text from the on-screen keypad and writes addresses
// in the short form (RFC 5952). The UI uses it. The code is portable C++ and uses only the C library.
// An address has 16 bytes: 8 groups of 16 bits. The text shows each group as hex digits.
#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>

namespace ip6 {

// Changes text such as "2001:db8::1" into 16 bytes. Each group has 1 to 4 hex digits. "::" can occur
// one time and replaces one or more zero groups. Returns false for all other text, also incomplete text.
inline bool parse(const char *s, uint8_t out[16]) {
  uint16_t head[8], tail[8];
  int nHead = 0, nTail = 0;
  bool gap = false;
  const char *p = s;
  // A colon at the start is correct only as "::".
  if (p[0] == ':') {
    if (p[1] != ':') return false;
    gap = true;
    p += 2;
  }
  // Read the groups. Groups before "::" go to `head`, groups after it go to `tail`.
  while (*p) {
    uint32_t v = 0;
    int digits = 0;
    for (; digits < 4; digits++, p++) {
      char c = *p;
      int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
      if (d < 0) break;
      v = v * 16 + (uint32_t)d;
    }
    if (!digits) return false;
    if (nHead + nTail >= 8) return false;
    if (gap) tail[nTail++] = (uint16_t)v; else head[nHead++] = (uint16_t)v;
    if (!*p) break;
    if (*p != ':') return false;
    p++;
    if (*p == ':') {
      if (gap) return false;
      gap = true;
      p++;
    } else if (!*p) return false; // the text ends with one colon
  }
  // Put `head` at the start and `tail` at the end. The groups between them stay zero.
  if (gap ? nHead + nTail > 7 : nHead != 8) return false;
  uint16_t g[8] = {0};
  for (int i = 0; i < nHead; i++) g[i] = head[i];
  for (int i = 0; i < nTail; i++) g[8 - nTail + i] = tail[i];
  for (int i = 0; i < 8; i++) { out[2 * i] = (uint8_t)(g[i] >> 8); out[2 * i + 1] = (uint8_t)g[i]; }
  return true;
}

// Returns true if more typed characters can make the text a valid address. The keypad accepts
// only such text.
inline bool partial(const char *s) {
  const char *p = s;
  bool gap = false;
  int groups = 0;
  if (*p == ':') {
    if (!p[1]) return true;
    if (p[1] != ':') return false;
    gap = true;
    p += 2;
  }
  for (;;) {
    if (!*p) return true;
    int digits = 0;
    while (digits < 4 && ((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f') || (*p >= 'A' && *p <= 'F'))) { digits++; p++; }
    if (!digits) return false;
    if (++groups > (gap ? 7 : 8)) return false;
    if (!*p) return true;
    if (*p != ':') return false;
    p++;
    if (!*p) return groups < (gap ? 7 : 8); // after a colon there must be room for one more group
    if (*p == ':') {
      if (gap || groups > 7) return false;
      gap = true;
      p++;
    }
  }
}

// Returns group `i` (0 to 7) of the address.
inline uint16_t group(const uint8_t a[16], int i) { return (uint16_t)((a[2 * i] << 8) | a[2 * i + 1]); }

// Writes all 8 groups with their leading zeros: 39 characters.
inline void expand(const uint8_t a[16], char buf[40]) {
  for (int i = 0; i < 8; i++) snprintf(buf + 5 * i, 6, i < 7 ? "%04x:" : "%04x", group(a, i));
}

// Writes the short form: no leading zeros, lower case, 39 characters maximum. "::" replaces the
// longest sequence of two or more zero groups. The first such sequence is used if two are equal.
inline void format(const uint8_t a[16], char buf[40]) {
  // Find the longest sequence of zero groups.
  int best = -1, bestLen = 1;
  for (int i = 0; i < 8;) {
    int j = i;
    while (j < 8 && group(a, j) == 0) j++;
    if (j - i > bestLen) { best = i; bestLen = j - i; }
    i = j > i ? j : i + 1;
  }
  int o = 0;
  for (int i = 0; i < 8; i++) {
    if (i == best) {
      o += snprintf(buf + o, 3, "::");
      i += bestLen - 1;
      continue;
    }
    if (i > 0 && !(best >= 0 && i == best + bestLen)) buf[o++] = ':';
    o += snprintf(buf + o, 5, "%x", group(a, i));
  }
  buf[o] = 0;
}

// Writes the address for a narrow place on the screen. If the short form is longer than maxChars,
// the text has groups from the two ends and ".." between them ("2a02:a31a..fe5b:9cd8").
inline void shortForm(const uint8_t a[16], char *buf, size_t n, int maxChars) {
  char full[40];
  format(a, full);
  if ((int)strlen(full) <= maxChars) { snprintf(buf, n, "%s", full); return; }
  char g[8][5];
  for (int i = 0; i < 8; i++) snprintf(g[i], sizeof(g[i]), "%x", group(a, i));
  int head = 1, tail = 1; // number of groups to keep at each end
  // Add one group at a time, first at the start and then at the end, while the text fits.
  for (;;) {
    int len = 2;
    for (int i = 0; i < head + 1; i++) len += (int)strlen(g[i]) + (i ? 1 : 0);
    for (int i = 0; i < tail; i++) len += (int)strlen(g[7 - i]) + (i ? 1 : 0);
    bool moreHead = head <= tail && head + tail < 7 && len <= maxChars;
    if (moreHead) { head++; continue; }
    len = 2;
    for (int i = 0; i < head; i++) len += (int)strlen(g[i]) + (i ? 1 : 0);
    for (int i = 0; i < tail + 1; i++) len += (int)strlen(g[7 - i]) + (i ? 1 : 0);
    if (head + tail < 7 && len <= maxChars) { tail++; continue; }
    break;
  }
  size_t o = 0;
  for (int i = 0; i < head && o < n; i++) o += (size_t)snprintf(buf + o, n - o, i ? ":%s" : "%s", g[i]);
  if (o < n) o += (size_t)snprintf(buf + o, n - o, "..");
  for (int i = 8 - tail; i < 8 && o < n; i++) o += (size_t)snprintf(buf + o, n - o, i > 8 - tail ? ":%s" : "%s", g[i]);
}

// True if the address is all zeros (no address).
inline bool isZero(const uint8_t a[16]) {
  for (int i = 0; i < 16; i++) if (a[i]) return false;
  return true;
}
// True for a link-local address (fe80::/10). Such an address works only on the local network.
inline bool isLinkLocal(const uint8_t a[16]) { return a[0] == 0xFE && (a[1] & 0xC0) == 0x80; }

} // namespace ip6
