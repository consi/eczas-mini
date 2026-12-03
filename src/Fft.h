// Minimal in-place radix-2 DIT FFT (float). Portable, no dependencies.
// Used once per tuning for the tone search; speed is not critical.
#pragma once

namespace eczas {

// n must be a power of two. re/im hold the input, replaced by the transform.
void fft(float *re, float *im, int n);

} // namespace eczas
