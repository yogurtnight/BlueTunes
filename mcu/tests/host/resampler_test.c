// Host test for main/resampler.c
//   gcc -O2 -I../../main resampler_test.c ../../main/resampler.c -lm -o resampler_test && ./resampler_test
#include "resampler.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static double Sine(double Hz, double Rate, size_t n, double Amp)
{
    return Amp * sin(2.0 * M_PI * Hz * (double)n / Rate);
}

// Feed a 1 kHz sine at InRate in random-sized chunks, check the output count
// and that the output tracks the ideal sine at OutRate.
static void Check(uint32_t InRate, uint32_t OutRate)
{
    const double Seconds = 2.0;
    const size_t InTotal = (size_t)(InRate * Seconds);
    int16_t *pIn = malloc(InTotal * 4);
    for (size_t n = 0; n < InTotal; ++n)
    {
        pIn[n * 2] = (int16_t)lrint(Sine(1000, InRate, n, 12000));
        pIn[n * 2 + 1] = (int16_t)lrint(Sine(1000, InRate, n, -6000));
    }

    Resampler_t R;
    Resampler_Init(&R, InRate, OutRate);
    const size_t OutCap = (size_t)(OutRate * Seconds) + 4096;
    int16_t *pOut = malloc(OutCap * 4);
    size_t OutTotal = 0, Pos = 0;
    srand(1234);
    while (Pos < InTotal)
    {
        size_t Chunk = 1 + (size_t)(rand() % 300);
        if (Chunk > InTotal - Pos) Chunk = InTotal - Pos;
        const size_t Max = Resampler_MaxOutput(&R, Chunk);
        const size_t Got = Resampler_Process(&R, pIn + Pos * 2, Chunk, pOut + OutTotal * 2, Max);
        assert(Got <= Max);
        OutTotal += Got;
        Pos += Chunk;
    }

    const double Expected = (double)InTotal * OutRate / InRate;
    assert(fabs((double)OutTotal - Expected) <= 2.0);

    // Output frame m sits at input position m*In/Out - 1 (one frame of delay
    // from the Prev frame). Skip the first input frame's worth of output: it
    // interpolates against a duplicated first frame by design.
    double MaxErr = 0;
    const size_t First = (size_t)(2.0 * OutRate / InRate) + 2;
    for (size_t m = First; m + 2 < OutTotal; ++m)
    {
        const double InPos = (double)m * InRate / OutRate - 1.0;
        const double IdealL = 12000 * sin(2.0 * M_PI * 1000 * InPos / InRate);
        const double IdealR = -6000 * sin(2.0 * M_PI * 1000 * InPos / InRate);
        const double Err = fmax(fabs(pOut[m * 2] - IdealL), fabs(pOut[m * 2 + 1] - IdealR));
        if (Err > MaxErr) MaxErr = Err;
    }
    // Linear interpolation of a 1 kHz tone at >= 32 kHz is within ~1% of
    // full scale; anything like a chunk-boundary glitch would be far larger.
    printf("%6u -> %6u Hz: %zu frames (expected %.1f), max error %.1f\n",
           InRate, OutRate, OutTotal, Expected, MaxErr);
    assert(MaxErr < 0.03 * 12000);

    free(pIn);
    free(pOut);
}

int main(void)
{
    Check(44100, 44100);
    Check(48000, 44100);
    Check(32000, 44100);
    Check(22050, 44100);
    Check(16000, 44100);
    Check(43690, 44100);   // the FPGA game-audio rate planned for part 2
    printf("resampler_test: all passed\n");
    return 0;
}
