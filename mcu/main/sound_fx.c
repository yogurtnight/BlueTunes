#include "sound_fx.h"

#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

// ---------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------
static volatile bool SoundCheck = true;
static volatile SoundEq_t Eq = kEq_Off;
static volatile bool Mono;
static volatile uint16_t Speed = 100;

bool SoundFx_GetSoundCheck(void) { return SoundCheck; }
void SoundFx_SetSoundCheck(bool On) { SoundCheck = On; }
SoundEq_t SoundFx_GetEq(void) { return Eq; }
void SoundFx_SetEq(SoundEq_t NewEq) { Eq = (unsigned)NewEq < kEq_Count ? NewEq : kEq_Off; }
bool SoundFx_GetMono(void) { return Mono; }
void SoundFx_SetMono(bool On) { Mono = On; }
uint16_t SoundFx_GetSpeed(void) { return Speed; }

void SoundFx_SetSpeed(uint16_t Percent)
{
    if (Percent < kSoundFx_SpeedMin) Percent = kSoundFx_SpeedMin;
    if (Percent > kSoundFx_SpeedMax) Percent = kSoundFx_SpeedMax;
    Speed = (uint16_t)((Percent + kSoundFx_SpeedStep / 2) / kSoundFx_SpeedStep * kSoundFx_SpeedStep);
}

const char *SoundFx_EqName(SoundEq_t Which)
{
    static const char *const kNames[kEq_Count] = {"OFF", "BASS", "TREBLE", "VOCAL", "BASS+TREBLE"};
    return (unsigned)Which < kEq_Count ? kNames[Which] : "?";
}

// ---------------------------------------------------------------------------
// Biquads (RBJ cookbook), normalised: b0 b1 b2 a1 a2
// ---------------------------------------------------------------------------
static void Shelf(float *c, bool High, double Rate, double F0, double GainDb)
{
    const double A = pow(10.0, GainDb / 40.0), w = 2.0 * M_PI * F0 / Rate;
    const double cw = cos(w), sw = sin(w), alpha = sw / 2.0 * sqrt(2.0);     // S = 1
    const double sA = 2.0 * sqrt(A) * alpha;
    double b0, b1, b2, a0, a1, a2;
    if (!High)
    {
        b0 = A * ((A + 1) - (A - 1) * cw + sA);
        b1 = 2 * A * ((A - 1) - (A + 1) * cw);
        b2 = A * ((A + 1) - (A - 1) * cw - sA);
        a0 = (A + 1) + (A - 1) * cw + sA;
        a1 = -2 * ((A - 1) + (A + 1) * cw);
        a2 = (A + 1) + (A - 1) * cw - sA;
    }
    else
    {
        b0 = A * ((A + 1) + (A - 1) * cw + sA);
        b1 = -2 * A * ((A - 1) + (A + 1) * cw);
        b2 = A * ((A + 1) + (A - 1) * cw - sA);
        a0 = (A + 1) - (A - 1) * cw + sA;
        a1 = 2 * ((A - 1) - (A + 1) * cw);
        a2 = (A + 1) - (A - 1) * cw - sA;
    }
    c[0] = (float)(b0 / a0); c[1] = (float)(b1 / a0); c[2] = (float)(b2 / a0);
    c[3] = (float)(a1 / a0); c[4] = (float)(a2 / a0);
}

static void Peak(float *c, double Rate, double F0, double GainDb, double Q)
{
    const double A = pow(10.0, GainDb / 40.0), w = 2.0 * M_PI * F0 / Rate;
    const double alpha = sin(w) / (2.0 * Q), cw = cos(w);
    const double a0 = 1 + alpha / A;
    c[0] = (float)((1 + alpha * A) / a0); c[1] = (float)(-2 * cw / a0); c[2] = (float)((1 - alpha * A) / a0);
    c[3] = (float)(-2 * cw / a0); c[4] = (float)((1 - alpha / A) / a0);
}

static void HighPass(float *c, double Rate, double F0)
{
    const double w = 2.0 * M_PI * F0 / Rate, alpha = sin(w) / (2.0 * 0.7071), cw = cos(w);
    const double a0 = 1 + alpha;
    c[0] = (float)((1 + cw) / 2 / a0); c[1] = (float)(-(1 + cw) / a0); c[2] = (float)((1 + cw) / 2 / a0);
    c[3] = (float)(-2 * cw / a0); c[4] = (float)((1 - alpha) / a0);
}

static inline float RunBiquad(const float *c, float x, float *x1, float *x2, float *y1, float *y2)
{
    const float y = c[0] * x + c[1] * *x1 + c[2] * *x2 - c[3] * *y1 - c[4] * *y2;
    *x2 = *x1; *x1 = x; *y2 = *y1; *y1 = y;
    return y;
}

// ---------------------------------------------------------------------------
// Music processing (player task only)
// ---------------------------------------------------------------------------
enum { kMaxStages = 2 };
static struct {
    SoundEq_t Eq;
    uint32_t Rate;
    int Stages;
    float c[kMaxStages][5];
    float x1[kMaxStages][2], x2[kMaxStages][2], y1[kMaxStages][2], y2[kMaxStages][2];
    float Limit;            // limiter gain, 1: none
    float HeadroomDb;       // presets that boost turn everything down a little first,
                            // so loud songs don't lean on the limiter all the time
} Fx = {.Eq = kEq_Count, .Limit = 1.0f};

static void SetupEq(SoundEq_t Which, uint32_t Rate)
{
    Fx.Eq = Which;
    Fx.Rate = Rate;
    Fx.Stages = 0;
    Fx.HeadroomDb = 0.0f;
    memset(Fx.x1, 0, sizeof(Fx.x1)); memset(Fx.x2, 0, sizeof(Fx.x2));
    memset(Fx.y1, 0, sizeof(Fx.y1)); memset(Fx.y2, 0, sizeof(Fx.y2));
    switch (Which)
    {
        case kEq_Bass:
            Shelf(Fx.c[Fx.Stages++], false, Rate, 110.0, 6.0);
            Fx.HeadroomDb = -3.0f;
            break;
        case kEq_Treble:
            Shelf(Fx.c[Fx.Stages++], true, Rate, 5500.0, 5.0);
            Fx.HeadroomDb = -2.0f;
            break;
        case kEq_Vocal:
            Shelf(Fx.c[Fx.Stages++], false, Rate, 140.0, -3.0);
            Peak(Fx.c[Fx.Stages++], Rate, 2500.0, 4.0, 0.9);
            Fx.HeadroomDb = -2.0f;
            break;
        case kEq_BassTreble:
            Shelf(Fx.c[Fx.Stages++], false, Rate, 110.0, 5.0);
            Shelf(Fx.c[Fx.Stages++], true, Rate, 7000.0, 4.0);
            Fx.HeadroomDb = -3.0f;
            break;
        default:
            break;
    }
}

void SoundFx_ProcessMusic(int16_t *pSamples, size_t Frames, uint32_t Rate, int32_t GainCentiDb)
{
    const SoundEq_t WantEq = Eq;
    if (WantEq != Fx.Eq || Rate != Fx.Rate) SetupEq(WantEq, Rate);
    const bool MonoOn = Mono;
    if (Fx.Stages == 0 && GainCentiDb == 0 && !MonoOn && Fx.Limit >= 1.0f) return;    // nothing to do

    const float GainDb = (float)GainCentiDb / 100.0f + Fx.HeadroomDb;
    const float Gain = GainDb == 0.0f ? 1.0f : powf(10.0f, GainDb / 20.0f);
    const float Release = 1.0f / (0.05f * (float)Rate);        // limiter recovers in ~50 ms
    for (size_t f = 0; f < Frames; ++f)
    {
        float v[2] = {(float)pSamples[2 * f] * Gain, (float)pSamples[2 * f + 1] * Gain};
        for (int s = 0; s < Fx.Stages; ++s)
            for (int ch = 0; ch < 2; ++ch)
                v[ch] = RunBiquad(Fx.c[s], v[ch], &Fx.x1[s][ch], &Fx.x2[s][ch], &Fx.y1[s][ch], &Fx.y2[s][ch]);
        if (MonoOn) v[0] = v[1] = 0.5f * (v[0] + v[1]);
        // Limiter: instant attack, smooth release.
        const float Peak = fmaxf(fabsf(v[0]), fabsf(v[1])) * Fx.Limit;
        if (Peak > 32000.0f) Fx.Limit *= 32000.0f / Peak;
        else if (Fx.Limit < 1.0f) { Fx.Limit += Release; if (Fx.Limit > 1.0f) Fx.Limit = 1.0f; }
        for (int ch = 0; ch < 2; ++ch)
        {
            float o = v[ch] * Fx.Limit;
            if (o > 32767.0f) o = 32767.0f;
            if (o < -32768.0f) o = -32768.0f;
            pSamples[2 * f + ch] = (int16_t)lrintf(o);
        }
    }
}

void SoundFx_Mono(int16_t *pSamples, size_t Frames)
{
    for (size_t f = 0; f < Frames; ++f)
    {
        const int16_t m = (int16_t)(((int32_t)pSamples[2 * f] + pSamples[2 * f + 1]) / 2);
        pSamples[2 * f] = pSamples[2 * f + 1] = m;
    }
}

// ---------------------------------------------------------------------------
// Loudness
// ---------------------------------------------------------------------------
void SoundLoudness_Reset(SoundLoudness_t *pL, uint32_t Rate)
{
    memset(pL, 0, sizeof(*pL));
    pL->Rate = Rate;
    HighPass(pL->Hp, Rate, 60.0);
    Shelf(pL->Hs, true, Rate, 1500.0, 4.0);
}

void SoundLoudness_Add(SoundLoudness_t *pL, const int16_t *pSamples, size_t Frames)
{
    if (pL->Rate == 0) return;
    const uint32_t Block = pL->Rate / 20;          // 50 ms
    for (size_t f = 0; f < Frames; ++f)
    {
        for (int ch = 0; ch < 2; ++ch)
        {
            float x = (float)pSamples[2 * f + ch] / 32768.0f;
            x = RunBiquad(pL->Hp, x, &pL->x1[ch], &pL->x2[ch], &pL->y1[ch], &pL->y2[ch]);
            x = RunBiquad(pL->Hs, x, &pL->s1[ch], &pL->s2[ch], &pL->t1[ch], &pL->t2[ch]);
            pL->BlockSum += x * x;
        }
        if (++pL->BlockSamples >= Block)
        {
            // Silence gate: quiet intros, gaps and fades don't count (-60 dBFS).
            if (pL->BlockSum / (2.0f * (float)pL->BlockSamples) > 1e-6f)
            {
                pL->Sum += pL->BlockSum;
                pL->Samples += 2u * pL->BlockSamples;
            }
            pL->BlockSum = 0;
            pL->BlockSamples = 0;
        }
    }
}

int32_t SoundLoudness_CentiDb(const SoundLoudness_t *pL)
{
    if (pL->Samples == 0 || pL->Sum <= 0) return INT32_MIN;
    return (int32_t)lrint(1000.0 * log10(pL->Sum / (double)pL->Samples));
}

int32_t SoundFx_GainFor(int32_t LoudnessCentiDb)
{
    if (LoudnessCentiDb == INT32_MIN) return 0;
    int32_t Gain = kSoundFx_TargetCentiDb - LoudnessCentiDb;
    if (Gain > kSoundFx_MaxGainCentiDb) Gain = kSoundFx_MaxGainCentiDb;
    if (Gain < -kSoundFx_MaxGainCentiDb) Gain = -kSoundFx_MaxGainCentiDb;
    return Gain;
}

uint32_t SoundFx_SongKey(const char *pPath, uint32_t Size)
{
    uint32_t h = 2166136261u;
    for (const unsigned char *p = (const unsigned char *)pPath; *p; ++p)
    {
        h ^= (*p >= 'A' && *p <= 'Z') ? (unsigned char)(*p + 32) : *p;
        h *= 16777619u;
    }
    for (int k = 0; k < 4; ++k) { h ^= (Size >> (8 * k)) & 0xFF; h *= 16777619u; }
    return h;
}
