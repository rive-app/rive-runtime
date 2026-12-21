// libopus stores its FFT and MDCT tables, 13 KB of them. Its header leaves out
// what is already defined, so ours stand in and are filled on first use.
#include <math.h>
#include "kiss_fft.h"
#include "mathops.h"

// This guard also covers the bit reversal tables and the FFT states.
#define FFT_TWIDDLES48000_960
#define MDCT_TWIDDLES960
static kiss_twiddle_cpx fft_twiddles48000_960[480];
static opus_int16 fft_bitrev[480 + 240 + 120 + 60];
static kiss_twiddle_scalar mdct_twiddles960[1800];

// The header's sizes, scales, shifts and factors.
static kiss_fft_state fft_states[4] = {
    {480, 0.002083333f, -1, {5, 96, 3, 32, 4, 8, 2, 4, 4, 1}},
    {240, 0.004166667f, 1, {5, 48, 3, 16, 4, 4, 4, 1}},
    {120, 0.008333333f, 2, {5, 24, 3, 8, 2, 4, 4, 1}},
    {60, 0.016666667f, 3, {5, 12, 3, 4, 4, 1}},
};
#define fft_state48000_960_0 fft_states[0]
#define fft_state48000_960_1 fft_states[1]
#define fft_state48000_960_2 fft_states[2]
#define fft_state48000_960_3 fft_states[3]

#include "modes.c"

static void fillBitrev(
    int out,
    opus_int16* to,
    int stride,
    const opus_int16* factors)
{
  int radix = factors[0];
  int length = factors[1];
  for (int j = 0; j < radix; j++, to += stride, out += length)
  {
    if (length == 1)
    {
      *to = (opus_int16)out;
    }
    else
    {
      fillBitrev(out, to, stride * radix, factors + 2);
    }
  }
}

// The same arithmetic as libopus's own custom mode setup. Not thread safe.
void opus_compute_tables(void)
{
  opus_int16* bitrev = fft_bitrev;
  for (int i = 0; i < 4; i++)
  {
    kiss_fft_state* fft = &fft_states[i];
    fft->twiddles = fft_twiddles48000_960;
    fft->bitrev = bitrev;
    fillBitrev(0, bitrev, 1, fft->factors);
    bitrev += fft->nfft;
  }

  for (int i = 0; i < 480; i++)
  {
    const double pi = 3.14159265358979323846264338327;
    double phase = (-2 * pi / 480) * i;
    fft_twiddles48000_960[i].r = (kiss_twiddle_scalar)cos(phase);
    fft_twiddles48000_960[i].i = (kiss_twiddle_scalar)sin(phase);
  }

  kiss_twiddle_scalar* trig = mdct_twiddles960;
  for (int n = 1920; n >= 240; n >>= 1)
  {
    for (int i = 0; i < n / 2; i++)
    {
      *trig++ = (kiss_twiddle_scalar)cos(2 * PI * (i + .125) / n);
    }
  }
}
