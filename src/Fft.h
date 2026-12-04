// Small FFT (fast Fourier transform): it changes samples into a frequency spectrum.
// In-place radix-2 DIT (decimation in time) on float data. Portable, no dependencies.
// The tone search of Demod calls it one time for each search, thus speed is not important.
#pragma once

namespace eczas {

// n must be a power of two. re and im hold the complex input. The transform replaces them.
void fft(float *re, float *im, int n);

} // namespace eczas
