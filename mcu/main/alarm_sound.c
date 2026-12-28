#include "alarm_sound.h"

enum {
    kRound_ms = 1000,
    kFade_ms = 4,                       // no clicks
    kFull = 1024, kDucked = 400, kSpeakerDucked = 100,     // the music's level, of kFull
};

typedef struct { uint16_t Beeps, Beep_ms, Every_ms, Tone_Hz[2]; } Style_t;
static const Style_t kHeadphones = { 3, 90, 160, { 1760, 1760 } };
static const Style_t kSpeaker = { 4, 130, 200, { 1976, 2637 } };

static int32_t Level = kFull;

bool AlarmSound_IsBusy(void)
{
    return Level < kFull;
}

// One wave is 2^32; -32767..32767. (Close enough to a sine for a beep.)
static int32_t Wave(uint32_t At)
{
    const int32_t x = (int32_t)(At >> 16) - 32768;          // -1..1
    const int32_t Size = x < 0 ? -x : x;
    return (x * (32768 - Size)) >> 13;                      // 4x(1 - |x|)
}

static int16_t Clip(int32_t x)
{
    return (int16_t)(x > 32767 ? 32767 : x < -32768 ? -32768 : x);
}

void AlarmSound_Add(AlarmTone_t *pTone, int16_t *pSamples, size_t Frames, uint32_t Rate, uint16_t Peak, bool Speaker)
{
    if (Rate == 0) return;
    const Style_t *const pStyle = Speaker ? &kSpeaker : &kHeadphones;
    const uint32_t Every = Rate * pStyle->Every_ms / 1000, Beep = Rate * pStyle->Beep_ms / 1000;
    const uint32_t Fade = Rate * kFade_ms / 1000 + 1;
    const uint32_t Step[2] = { (uint32_t)(((uint64_t)pStyle->Tone_Hz[0] << 32) / Rate), (uint32_t)(((uint64_t)pStyle->Tone_Hz[1] << 32) / Rate) };
    for (size_t k = 0; k < Frames; ++k)
    {
        const uint32_t Number = pTone->Frame / Every, At = pTone->Frame % Every;
        if (Number < pStyle->Beeps && At < Beep)
        {
            const uint32_t Edge = At < Beep - At ? At : Beep - At;
            int32_t Value = Wave(pTone->Phase);
            if (Speaker)                // flat tops: louder at the same peak
            {
                Value *= 2;
                if (Value > 32767) Value = 32767;
                if (Value < -32767) Value = -32767;
            }
            Value = Value * (int32_t)(Peak / 2) / 16384;
            if (Edge < Fade) Value = Value * (int32_t)Edge / (int32_t)Fade;
            pSamples[2 * k] = Clip(pSamples[2 * k] + Value);
            pSamples[2 * k + 1] = Clip(pSamples[2 * k + 1] + Value);
        }
        pTone->Phase += Step[Number & 1];
        if (++pTone->Frame >= Rate * kRound_ms / 1000) pTone->Frame = 0;
    }
}

void AlarmSound_Duck(int16_t *pSamples, size_t Frames, bool On, bool Speaker)
{
    const int32_t Want = !On ? kFull : Speaker ? kSpeakerDucked : kDucked;
    for (size_t k = 0; k < Frames; ++k)
    {
        if (Level > Want) --Level;
        else if (Level < Want) ++Level;
        pSamples[2 * k] = (int16_t)(pSamples[2 * k] * Level / kFull);
        pSamples[2 * k + 1] = (int16_t)(pSamples[2 * k + 1] * Level / kFull);
    }
}
