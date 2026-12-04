// FFT for the tone search of the demodulator (see Fft.h).
#include "Fft.h"
#include <math.h>

namespace eczas {

void fft(float *re, float *im, int n) {
  // Put the samples in bit-reversed order: index i changes places with its mirrored bit pattern j.
  for (int i = 1, j = 0; i < n; i++) {
    int bit = n >> 1;
    for (; j & bit; bit >>= 1) j ^= bit;
    j |= bit;
    if (i < j) {
      float t;
      t = re[i]; re[i] = re[j]; re[j] = t;
      t = im[i]; im[i] = im[j]; im[j] = t;
    }
  }
  // Combine blocks of len samples from two halves. Double len in each pass until len = n.
  for (int len = 2; len <= n; len <<= 1) {
    // (wr, wi) is the rotation factor e^(-j 2 pi j / len). It turns by one step for each j.
    const float ang = -2.0f * (float)M_PI / (float)len;
    const float wrStep = cosf(ang), wiStep = sinf(ang);
    for (int i = 0; i < n; i += len) {
      float wr = 1.0f, wi = 0.0f;
      for (int j = 0; j < len / 2; j++) {
        // Butterfly: u becomes u + w*v, v becomes u - w*v.
        int u = i + j, v = i + j + len / 2;
        float vr = re[v] * wr - im[v] * wi;
        float vi = re[v] * wi + im[v] * wr;
        re[v] = re[u] - vr;
        im[v] = im[u] - vi;
        re[u] += vr;
        im[u] += vi;
        float nwr = wr * wrStep - wi * wiStep;
        wi = wr * wiStep + wi * wrStep;
        wr = nwr;
      }
    }
  }
}

} // namespace eczas
