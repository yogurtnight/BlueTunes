// SOUND CHECK measurements: excerpts measure about what the whole song
// does, a quiet and a loud song come out levelled, and the cache keeps the
// right result.
#include "loudness_scan.h"
#include "sound_fx.h"

#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int32_t Measure(Mp3Decoder_t *pMain, int16_t *pPcm, const char *pPath, unsigned Excerpts, unsigned Seconds,
                       uint32_t *pSeconds, unsigned *pSteps)
{
    // Alternate: a decoder of its own (sharing pMain's memory), or pMain itself.
    static int Turn;
    LoudScan_t *s = LoudScan_Open(pPath, pMain, (++Turn & 1) == 0, pPcm, Excerpts, Seconds);
    assert(s != NULL);
    unsigned Steps = 0;
    while (LoudScan_Step(s)) ++Steps;
    const int32_t Db = LoudScan_Result(s, pSeconds);
    LoudScan_Close(s);
    if (pSteps) *pSteps = Steps;
    return Db;
}

int main(int argc, char **argv)
{
    assert(argc == 4);      // quiet song, loud song, cache file
    Mp3Decoder_t *pMain = Mp3Decoder_Create();
    int16_t *pPcm = malloc(MINIMP3_MAX_SAMPLES_PER_FRAME * sizeof(int16_t));
    uint32_t Sec;
    unsigned Steps;

    const int32_t QuietWhole = Measure(pMain, pPcm, argv[1], 1, 1000, &Sec, NULL);
    const int32_t QuietPart = Measure(pMain, pPcm, argv[1], 6, 4, &Sec, &Steps);
    printf("quiet song: whole %.1f dB, 6 x 4 s %.1f dB (%u s, %u frames of work)\n", QuietWhole / 100.0,
           QuietPart / 100.0, (unsigned)Sec, Steps);
    assert(Sec >= 23 && abs(QuietWhole - QuietPart) < 100);
    const int32_t LoudWhole = Measure(pMain, pPcm, argv[2], 1, 1000, &Sec, NULL);
    const int32_t LoudPart = Measure(pMain, pPcm, argv[2], 4, 1, &Sec, NULL);
    printf("loud song: whole %.1f dB, 4 x 1 s %.1f dB\n", LoudWhole / 100.0, LoudPart / 100.0);
    assert(abs(LoudWhole - LoudPart) < 200);       // short excerpts: rougher
    assert(LoudWhole - QuietWhole > 1000);
    // Levelled: after their gains, within 1 dB of each other.
    const int32_t QuietAfter = QuietWhole + SoundFx_GainFor(QuietWhole);
    const int32_t LoudAfter = LoudWhole + SoundFx_GainFor(LoudWhole);
    printf("after sound check: quiet %.1f dB, loud %.1f dB (gains %+.1f / %+.1f dB)\n", QuietAfter / 100.0,
           LoudAfter / 100.0, SoundFx_GainFor(QuietWhole) / 100.0, SoundFx_GainFor(LoudWhole) / 100.0);
    assert(abs(QuietAfter - LoudAfter) < 100);

    // Missing file / too short.
    assert(LoudScan_Open("/nonexistent.mp3", pMain, false, pPcm, 2, 2) == NULL);
    assert(LoudScan_Open("/nonexistent.mp3", pMain, true, pPcm, 2, 2) == NULL);

    // Cache.
    const char *pCache = argv[3];
    remove(pCache);
    LoudCacheEntry_t E[3] = {{.Key = 0x1234}, {.Key = 0xABCDEF01}, {.Key = 7}};
    LoudCache_Lookup(pCache, E, 3);
    assert(E[0].CentiDb == INT32_MIN && E[1].CentiDb == INT32_MIN);
    assert(LoudCache_Store(pCache, 0x1234, -2000, false));
    assert(LoudCache_Store(pCache, 0xABCDEF01, -900, true));
    assert(LoudCache_Store(pCache, 0xABCDEF01, -1500, false));     // excerpts don't replace a whole song
    assert(LoudCache_Store(pCache, 0x1234, -2020, false));         // about the same: no new line
    assert(LoudCache_Store(pCache, 0x1234, -1800, true));          // whole song replaces excerpts
    LoudCache_Lookup(pCache, E, 3);
    assert(E[0].CentiDb == -1800 && E[0].Whole);
    assert(E[1].CentiDb == -900 && E[1].Whole);
    assert(E[2].CentiDb == INT32_MIN);
    FILE *f = fopen(pCache, "r");
    int Lines = 0;
    char Buf[64];
    while (fgets(Buf, sizeof(Buf), f)) ++Lines;
    fclose(f);
    assert(Lines == 3);

    // Same song by its library path or a playlist's (other case): same key.
    assert(SoundFx_SongKey("MUSIC/Rock/Song.mp3", 5) == SoundFx_SongKey("music/rock/song.MP3", 5));
    printf("scan memory: %u bytes + shared decoder\n", LoudScan_Bytes());
    Mp3Decoder_Destroy(pMain);
    free(pPcm);
    puts("PASS: sound check measurements (excerpts vs whole song, levelling, cache)");
    return 0;
}
