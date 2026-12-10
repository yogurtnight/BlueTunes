#include "resampler.h"

void Resampler_Init(Resampler_t *pR, uint32_t InRate, uint32_t OutRate)
{
    pR->InRate = InRate;
    pR->OutRate = OutRate;
    pR->Step = ((uint64_t)InRate << 32) / OutRate;
    pR->Phase = 0;
    pR->Prev[0] = pR->Prev[1] = 0;
    pR->HavePrev = false;
}

size_t Resampler_MaxOutput(const Resampler_t *pR, size_t InFrames)
{
    return (size_t)(((uint64_t)InFrames * pR->OutRate) / pR->InRate) + 2;
}

static inline int16_t Lerp(int32_t A, int32_t B, uint32_t Frac16)
{
    // 15-bit fraction: (B - A) can be up to +-65535, and times a 16-bit
    // fraction that overflows 32 bits (a click on loud, sharp sounds).
    return (int16_t)(A + (((B - A) * (int32_t)(Frac16 >> 1)) >> 15));
}

size_t Resampler_Process(Resampler_t *pR, const int16_t *pIn, size_t InFrames,
                         int16_t *pOut, size_t OutCapacity)
{
    if (InFrames == 0) return 0;
    if (!pR->HavePrev)
    {
        pR->Prev[0] = pIn[0];
        pR->Prev[1] = pIn[1];
        pR->HavePrev = true;
    }

    // Conceptually the input is s[-1] = Prev, s[0..InFrames-1] = pIn. An
    // output at Phase lies between s[i-1] and s[i], i = Phase >> 32.
    size_t Written = 0;
    const uint64_t End = (uint64_t)InFrames << 32;
    while (pR->Phase < End && Written < OutCapacity)
    {
        const size_t i = (size_t)(pR->Phase >> 32);
        const uint32_t Frac16 = (uint32_t)(pR->Phase >> 16) & 0xFFFFu;
        const int16_t *pA = i == 0 ? pR->Prev : &pIn[(i - 1) * 2];
        const int16_t *pB = &pIn[i * 2];
        pOut[Written * 2 + 0] = Lerp(pA[0], pB[0], Frac16);
        pOut[Written * 2 + 1] = Lerp(pA[1], pB[1], Frac16);
        ++Written;
        pR->Phase += pR->Step;
    }

    pR->Phase = pR->Phase >= End ? pR->Phase - End : 0;
    pR->Prev[0] = pIn[(InFrames - 1) * 2 + 0];
    pR->Prev[1] = pIn[(InFrames - 1) * 2 + 1];
    return Written;
}
