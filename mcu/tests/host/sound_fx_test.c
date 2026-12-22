// SOUND settings processing: equalizer, sound check gain + limiter, mono, loudness.
#include "sound_fx.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { kRate = 44100, kFrames = kRate };    // one second

static int16_t Buf[kFrames * 2];

static void Sine(double Hz, double Amp, double AmpRight)
{
    for (int f = 0; f < kFrames; ++f)
    {
        const double s = sin(2.0 * M_PI * Hz * f / kRate);
        Buf[2 * f] = (int16_t)lrint(32767.0 * Amp * s);
        Buf[2 * f + 1] = (int16_t)lrint(32767.0 * AmpRight * s);
    }
}

static double RmsDb(int Channel)
{
    double Sum = 0;
    for (int f = kFrames / 2; f < kFrames; ++f) Sum += (double)Buf[2 * f + Channel] * Buf[2 * f + Channel];
    return 10.0 * log10(Sum / (kFrames / 2) / (32768.0 * 32768.0));
}

static int Peak(void)
{
    int p = 0;
    for (int k = 0; k < kFrames * 2; ++k) if (abs(Buf[k]) > p) p = abs(Buf[k]);
    return p;
}

int main(void)
{
    // Off: untouched.
    SoundFx_SetEq(kEq_Off); SoundFx_SetMono(false);
    Sine(1000, 0.25, 0.25);
    const double Flat = RmsDb(0);
    SoundFx_ProcessMusic(Buf, kFrames, kRate, 0);
    assert(fabs(RmsDb(0) - Flat) < 0.01);

    // Bass boost: +6 dB shelf at 110 Hz lifts 50 Hz by ~5-6 dB over 3 kHz
    // (everything is turned down 3 dB first, for headroom).
    SoundFx_SetEq(kEq_Bass);
    Sine(50, 0.1, 0.1); double Before = RmsDb(0);
    SoundFx_ProcessMusic(Buf, kFrames, kRate, 0);
    const double Low = RmsDb(0) - Before;
    Sine(3000, 0.1, 0.1); Before = RmsDb(0);
    SoundFx_ProcessMusic(Buf, kFrames, kRate, 0);
    const double High = RmsDb(0) - Before;
    printf("bass boost: 50 Hz %+.1f dB, 3 kHz %+.1f dB\n", Low, High);
    assert(Low - High > 4.5 && Low - High < 6.5 && fabs(High + 3.0) < 0.5);

    // Treble boost lifts 10 kHz.
    SoundFx_SetEq(kEq_Treble);
    Sine(10000, 0.1, 0.1); Before = RmsDb(0);
    SoundFx_ProcessMusic(Buf, kFrames, kRate, 0);
    printf("treble boost at 10 kHz: %+.1f dB\n", RmsDb(0) - Before);
    assert(RmsDb(0) - Before > 2.0);

    // Sound check gain: +6 dB on a quiet tone is +6 dB; on a loud one the
    // limiter keeps it from clipping.
    SoundFx_SetEq(kEq_Off);
    Sine(440, 0.1, 0.1); Before = RmsDb(0);
    SoundFx_ProcessMusic(Buf, kFrames, kRate, 600);
    assert(fabs(RmsDb(0) - Before - 6.0) < 0.1);
    Sine(440, 0.9, 0.9);
    SoundFx_ProcessMusic(Buf, kFrames, kRate, 1200);
    printf("limited peak: %d\n", Peak());
    assert(Peak() <= 32767 && Peak() > 30000);
    SoundFx_ProcessMusic(Buf, 0, kRate, 0);

    // Mono: both sides get the average.
    SoundFx_SetMono(true);
    Sine(440, 0.4, 0.0);
    SoundFx_ProcessMusic(Buf, kFrames, kRate, 0);
    for (int f = 0; f < kFrames; ++f) assert(Buf[2 * f] == Buf[2 * f + 1]);
    SoundFx_SetMono(false);

    // Loudness: louder songs measure louder; silence is ignored; the gain
    // brings them to the target.
    SoundLoudness_t L;
    SoundLoudness_Reset(&L, kRate);
    Sine(1000, 0.5, 0.5);
    SoundLoudness_Add(&L, Buf, kFrames);
    for (int k = 0; k < kFrames * 2; ++k) Buf[k] = 0;
    SoundLoudness_Add(&L, Buf, kFrames);             // a second of silence: gated out
    const int32_t Loud = SoundLoudness_CentiDb(&L);
    SoundLoudness_Reset(&L, kRate);
    Sine(1000, 0.05, 0.05);
    SoundLoudness_Add(&L, Buf, kFrames);
    const int32_t Quiet = SoundLoudness_CentiDb(&L);
    printf("loudness: loud %.1f dB, quiet %.1f dB, gains %+.1f / %+.1f dB\n", Loud / 100.0, Quiet / 100.0,
           SoundFx_GainFor(Loud) / 100.0, SoundFx_GainFor(Quiet) / 100.0);
    assert(abs((Loud - Quiet) - 2000) < 50);        // 20 dB apart (the fade after the loud one counts a little)
    assert(Loud > -900 && Loud < -400);             // sine at -6 dBFS peak, presence shelf
    assert(SoundFx_GainFor(Loud) < 0 && SoundFx_GainFor(Quiet) > 0);
    SoundLoudness_Reset(&L, kRate);
    assert(SoundLoudness_CentiDb(&L) == INT32_MIN && SoundFx_GainFor(INT32_MIN) == 0);

    // Game sound (Bluetooth): a quiet square wave is turned up slowly, a
    // loud one down, never clipping; a new game starts again from 0 dB.
    {
        static int16_t Chunk[64 * 2];
        int Phase = 0;
        int32_t PeakOut = 0;
        for (int Pass = 0; Pass < 2; ++Pass)
        {
            const int Amp = Pass == 0 ? 500 : 30000;
            SoundFx_ResetGame();
            int32_t AfterTwo = 0;
            for (int Second = 0; Second < 40; ++Second)
            {
                for (int c = 0; c < kRate / 64; ++c)
                {
                    for (int f = 0; f < 64; ++f, ++Phase)
                        Chunk[2 * f] = Chunk[2 * f + 1] = (int16_t)(((Phase / 50) & 1) ? Amp : -Amp);
                    SoundFx_ProcessGame(Chunk, 64, kRate);
                    for (int k = 0; k < 128; ++k) if (abs(Chunk[k]) > PeakOut) PeakOut = abs(Chunk[k]);
                }
                if (Second == 1) AfterTwo = SoundFx_GameGainCentiDb();
            }
            printf("game sound, square wave at %d: after 2 s %+.1f dB, after 40 s %+.1f dB\n", Amp,
                   AfterTwo / 100.0, SoundFx_GameGainCentiDb() / 100.0);
            if (Pass == 0) assert(AfterTwo <= 100 && SoundFx_GameGainCentiDb() >= 900);       // slowly, up to +10 dB
            else assert(SoundFx_GameGainCentiDb() < -400);
            assert(PeakOut <= 32767);
        }
        SoundFx_ResetGame();
        for (int f = 0; f < 64; ++f) Chunk[2 * f] = Chunk[2 * f + 1] = 1000;
        SoundFx_ProcessGame(Chunk, 64, kRate);
        assert(SoundFx_GameGainCentiDb() == 0 && Chunk[0] == 1000);
    }
    // A sound cut off (or starting) joins the previous output smoothly.
    {
        static int16_t Block[2 * 512];
        memset(Block, 0, sizeof(Block));                    // the game stopped: silence
        SoundFx_SmoothJoin(Block, 512, 20000, -20000);      // after a loud sample
        assert(Block[0] == 20000 && Block[1] == -20000);
        int MaxStep = 0;
        for (int f = 1; f < 512; ++f)
        {
            const int d = abs(Block[2 * f] - Block[2 * (f - 1)]);
            if (d > MaxStep) MaxStep = d;
        }
        assert(MaxStep <= 20000 / kSoundFx_SmoothFrames + 1);
        assert(Block[2 * kSoundFx_SmoothFrames] == 0 && Block[2 * 511 + 1] == 0);
    }
    SoundFx_SetSoundCheckMode(kSoundCheck_MusicOnly);
    assert(SoundFx_GetSoundCheck() && !SoundFx_GetGameSoundCheck());
    SoundFx_SetSoundCheckMode(kSoundCheck_All);
    assert(SoundFx_GetSoundCheck() && SoundFx_GetGameSoundCheck());

    // Speed: clamped and rounded to 5 %.
    SoundFx_SetSpeed(103); assert(SoundFx_GetSpeed() == 105);
    SoundFx_SetSpeed(10); assert(SoundFx_GetSpeed() == 75);
    SoundFx_SetSpeed(999); assert(SoundFx_GetSpeed() == 150);

    assert(SoundFx_SongKey("MUSIC/a.mp3", 1) != SoundFx_SongKey("MUSIC/a.mp3", 2));
    assert(SoundFx_SongKey("MUSIC/A.mp3", 1) == SoundFx_SongKey("music/a.MP3", 1));
    puts("PASS: sound fx (equalizer, gain + limiter, mono, loudness, speed)");
    return 0;
}
