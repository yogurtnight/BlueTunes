#include "sound_fx.h"

#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

// ---------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------
static volatile SoundCheckMode_t SoundCheck = kSoundCheck_All;
static volatile SoundEq_t Eq = kEq_Off;
static volatile bool Mono;
static volatile uint16_t Speed = 1000;

SoundCheckMode_t SoundFx_GetSoundCheckMode(void) { return SoundCheck; }
void SoundFx_SetSoundCheckMode(SoundCheckMode_t Mode) { SoundCheck = (unsigned)Mode < kSoundCheck_Count ? Mode : kSoundCheck_All; }
bool SoundFx_GetSoundCheck(void) { return SoundCheck != kSoundCheck_Off; }
bool SoundFx_GetGameSoundCheck(void) { return SoundCheck == kSoundCheck_All; }

const char *SoundFx_SoundCheckName(SoundCheckMode_t Mode)
{
    static const char *const kNames[kSoundCheck_Count] = {"Off", "Music+Game", "Music only"};
    return (unsigned)Mode < kSoundCheck_Count ? kNames[Mode] : "?";
}
SoundEq_t SoundFx_GetEq(void) { return Eq; }
void SoundFx_SetEq(SoundEq_t NewEq) { Eq = (unsigned)NewEq < kEq_Count ? NewEq : kEq_Off; }
bool SoundFx_GetMono(void) { return Mono; }
void SoundFx_SetMono(bool On) { Mono = On; }
uint16_t SoundFx_GetSpeed(void) { return Speed; }

void SoundFx_SetSpeed(uint16_t PerMille)
{
    if (PerMille < kSoundFx_SpeedMin) PerMille = kSoundFx_SpeedMin;
    if (PerMille > kSoundFx_SpeedMax) PerMille = kSoundFx_SpeedMax;
    Speed = (uint16_t)((PerMille + kSoundFx_SpeedStep / 2) / kSoundFx_SpeedStep * kSoundFx_SpeedStep);
}

const char *SoundFx_EqName(SoundEq_t Which)
{
    static const char *const kNames[kEq_Count] = {"Off", "Bass", "Treble", "Vocal", "Bass+Treble"};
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

void SoundFx_SmoothJoin(int16_t *pSamples, size_t Frames, int16_t FromL, int16_t FromR)
{
    if (Frames == 0) return;
    const int32_t dL = (int32_t)FromL - pSamples[0], dR = (int32_t)FromR - pSamples[1];
    const size_t n = Frames < kSoundFx_SmoothFrames ? Frames : kSoundFx_SmoothFrames;
    for (size_t f = 0; f < n; ++f)
    {
        const int32_t Left = (int32_t)(kSoundFx_SmoothFrames - f);     // of kSoundFx_SmoothFrames
        for (int ch = 0; ch < 2; ++ch)
        {
            int32_t v = pSamples[2 * f + ch] + (ch == 0 ? dL : dR) * Left / kSoundFx_SmoothFrames;
            if (v > 32767) v = 32767;
            if (v < -32768) v = -32768;
            pSamples[2 * f + ch] = (int16_t)v;
        }
    }
}

uint16_t SoundFx_SpeakerGainQ15(uint8_t HeadroomDb, uint8_t WheelRaw, uint16_t GamePeak)
{
    const float Base = powf(10.0f, -(float)HeadroomDb / 20.0f);
    const float Safe = powf(10.0f, -(float)kSoundFx_SafeHeadroomDb / 20.0f);
    if (Base <= Safe) return (uint16_t)lrintf(32767.0f * Base);
    // (The wheel's reading flickers by a step: take the louder one.)
    const float Wheel = powf(10.0f, (18.0f - 0.5f * (float)(WheelRaw & 0x7E)) / 20.0f);
    // What the game leaves for the music after the wheel. Where that gets
    // tight it is the same for the whole wheel up to its real top (+9 dB), so
    // turning the wheel up never makes the music quieter.
    const float Top = 2.818f;
    float Room = 32767.0f - (float)GamePeak * (Wheel > Top ? Wheel : Top);
    if (Wheel <= Top && Room < 32768.0f * Safe * Top) Room = 32768.0f * Safe * Top;
    float Gain = Room / Wheel / 32768.0f;
    if (Gain > Base) Gain = Base;
    if (Gain < Safe) Gain = Safe;
    return (uint16_t)lrintf(32767.0f * Gain);
}

uint16_t SoundFx_AlarmPeak(uint8_t WheelRaw, uint16_t GamePeak)
{
    const float Wheel = powf(10.0f, (18.0f - 0.5f * (float)(WheelRaw & 0x7E)) / 20.0f);
    // The FPGA adds the game without a limit: the sum has to stay in 16 bits
    // (with the lowered music, below 900).
    const float Room = 32767.0f - 900.0f - (float)GamePeak;
    const float Peak = (float)kSoundFx_AlarmTop / Wheel;
    return (uint16_t)lrintf(Peak < Room ? Peak : Room);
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

void SoundLoudness_AddMono(SoundLoudness_t *pL, const int16_t *pSamples, size_t Count)
{
    if (pL->Rate == 0) return;
    const uint32_t Block = pL->Rate / 20;
    for (size_t k = 0; k < Count; ++k)
    {
        float x = (float)pSamples[k] / 32768.0f;
        x = RunBiquad(pL->Hp, x, &pL->x1[0], &pL->x2[0], &pL->y1[0], &pL->y2[0]);
        x = RunBiquad(pL->Hs, x, &pL->s1[0], &pL->s2[0], &pL->t1[0], &pL->t2[0]);
        pL->BlockSum += 2.0f * x * x;
        if (++pL->BlockSamples >= Block)
        {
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

int32_t SoundLoudness_Take(SoundLoudness_t *pL)
{
    const int32_t Db = SoundLoudness_CentiDb(pL);
    pL->Sum = 0;
    pL->Samples = 0;
    return Db;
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

// ---------------------------------------------------------------------------
// Game sound (Bluetooth task)
// ---------------------------------------------------------------------------
enum {
    kGameMaxBoostCentiDb = 1000,
    kGameMaxCutCentiDb = 1200,
    kGameUpPerSecond = 50,              // 0.5 dB a second: no pumping
    kGameDownPerSecond = 200,           // turns down faster (the limiter catches peaks meanwhile)
};

static struct {
    SoundLoudness_t Meter;              // fed every other frame, mono
    uint32_t Rate;
    uint32_t Frames;                    // since the last step
    float Power;                        // recent loudness (mean square), 0: none yet
    int32_t GainCentiDb;
    int32_t GainQ12;                    // 4096 = 0 dB
    float Limit;                        // limiter gain, 1: none
    bool Odd;
} Game = {.GainQ12 = 4096, .Limit = 1.0f};

void SoundFx_ResetGame(void)
{
    Game.Rate = 0;          // re-made on the next call
}

int32_t SoundFx_GameGainCentiDb(void) { return Game.GainCentiDb; }

// Once a second: where the level should be, and a step towards it.
static void GameStep(void)
{
    const int32_t Db = SoundLoudness_Take(&Game.Meter);
    if (Db != INT32_MIN)
    {
        const float P = powf(10.0f, (float)Db / 1000.0f);
        // About the last 10 seconds of sound (silence doesn't count).
        Game.Power = Game.Power == 0.0f ? P : 0.9f * Game.Power + 0.1f * P;
    }
    if (Game.Power == 0.0f) return;
    int32_t Want = kSoundFx_TargetCentiDb + kSoundFx_GameOffsetCentiDb + kSoundFx_BluetoothTrimCentiDb - (int32_t)lrintf(1000.0f * log10f(Game.Power));
    if (Want > kGameMaxBoostCentiDb) Want = kGameMaxBoostCentiDb;
    if (Want < -kGameMaxCutCentiDb) Want = -kGameMaxCutCentiDb;
    int32_t Step = Want - Game.GainCentiDb;
    if (Step > kGameUpPerSecond) Step = kGameUpPerSecond;
    if (Step < -kGameDownPerSecond) Step = -kGameDownPerSecond;
    if (Step == 0) return;
    Game.GainCentiDb += Step;
    Game.GainQ12 = (int32_t)lrintf(4096.0f * powf(10.0f, (float)Game.GainCentiDb / 2000.0f));
}

void SoundFx_ProcessGame(int16_t *pSamples, size_t Frames, uint32_t Rate)
{
    if (Rate != Game.Rate)
    {
        // New game or rate: measure afresh, start at 0 dB.
        SoundLoudness_Reset(&Game.Meter, Rate / 2);
        Game.Rate = Rate;
        Game.Frames = 0;
        Game.Power = 0.0f;
        Game.GainCentiDb = 0;
        Game.GainQ12 = 4096;
        Game.Limit = 1.0f;
    }
    // Measure (before the gain): every other frame, both ears together.
    // Static: this runs on a Bluetooth task, whose stack is small.
    static int16_t Mono[64];
    size_t n = 0;
    for (size_t f = 0; f < Frames; ++f)
    {
        Game.Odd = !Game.Odd;
        if (Game.Odd) continue;
        Mono[n++] = (int16_t)(((int32_t)pSamples[2 * f] + pSamples[2 * f + 1]) / 2);
        if (n == 64) { SoundLoudness_AddMono(&Game.Meter, Mono, n); n = 0; }
    }
    if (n > 0) SoundLoudness_AddMono(&Game.Meter, Mono, n);
    Game.Frames += (uint32_t)Frames;
    if (Game.Frames >= Rate)
    {
        Game.Frames -= Rate;
        GameStep();
    }
    if (Game.GainQ12 == 4096 && Game.Limit >= 1.0f) return;

    // Gain, then a limiter by the chunk (instant down, ~50 ms back up).
    int32_t Peak = 0;
    for (size_t k = 0; k < 2 * Frames; ++k)
    {
        const int32_t v = pSamples[k] < 0 ? -pSamples[k] : pSamples[k];
        if (v > Peak) Peak = v;
    }
    const float Loud = (float)Peak * (float)Game.GainQ12 / 4096.0f;
    if (Loud * Game.Limit > 30000.0f) Game.Limit = 30000.0f / Loud;
    else if (Game.Limit < 1.0f)
    {
        Game.Limit += (float)Frames / (0.05f * (float)Rate);
        if (Game.Limit > 1.0f) Game.Limit = 1.0f;
    }
    const int32_t G = (int32_t)((float)Game.GainQ12 * Game.Limit);
    for (size_t k = 0; k < 2 * Frames; ++k)
    {
        int32_t v = ((int32_t)pSamples[k] * G) >> 12;
        if (v > 32767) v = 32767;
        if (v < -32768) v = -32768;
        pSamples[k] = (int16_t)v;
    }
}
