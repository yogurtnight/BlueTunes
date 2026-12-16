// Two decoders sharing per-frame memory, used in turns (the next-song
// loudness scan between the playing song's frames), decode exactly what
// two independent decoders do.
#include "minimp3_scratch.h"

#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint8_t *pData;
    int Size, Pos;
    int16_t *pPcm;
    size_t Samples, Cap;
} Song_t;

static void Load(Song_t *s, const char *pPath)
{
    FILE *f = fopen(pPath, "rb");
    assert(f);
    fseek(f, 0, SEEK_END);
    s->Size = (int)ftell(f);
    rewind(f);
    s->pData = malloc((size_t)s->Size);
    assert(fread(s->pData, 1, (size_t)s->Size, f) == (size_t)s->Size);
    fclose(f);
    s->Pos = 0;
    s->Cap = 1u << 22;
    s->pPcm = malloc(s->Cap * sizeof(int16_t));
    s->Samples = 0;
}

// One frame; false at the end.
static bool Step(Mp3Decoder_t *d, Song_t *s)
{
    int16_t Pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
    while (s->Pos < s->Size)
    {
        mp3dec_frame_info_t Info;
        const int n = Mp3Decoder_Decode(d, s->pData + s->Pos, s->Size - s->Pos, Pcm, &Info);
        if (Info.frame_bytes == 0) return false;
        s->Pos += Info.frame_bytes;
        if (n > 0)
        {
            memcpy(s->pPcm + s->Samples, Pcm, (size_t)n * Info.channels * sizeof(int16_t));
            s->Samples += (size_t)n * Info.channels;
            return true;
        }
    }
    return false;
}

int main(int argc, char **argv)
{
    assert(argc == 3);
    Song_t RefA, RefB, A, B;
    Load(&RefA, argv[1]); Load(&RefB, argv[2]); Load(&A, argv[1]); Load(&B, argv[2]);

    Mp3Decoder_t *p1 = Mp3Decoder_Create();
    while (Step(p1, &RefA)) {}
    Mp3Decoder_Reset(p1);
    while (Step(p1, &RefB)) {}
    Mp3Decoder_Destroy(p1);

    Mp3Decoder_t *pMain = Mp3Decoder_Create();
    Mp3Decoder_t *pScan = Mp3Decoder_CreateShared(pMain);
    assert(pMain && pScan);
    uint32_t MainBytes, ScanBytes, Iram;
    Mp3Decoder_Usage(pMain, &MainBytes, &Iram);
    Mp3Decoder_Usage(pScan, &ScanBytes, &Iram);
    printf("decoder %u bytes, shared second decoder %u bytes\n", MainBytes, ScanBytes);
    assert(ScanBytes < 8000);
    bool MoreA = true, MoreB = true;
    while (MoreA || MoreB)
    {
        if (MoreA) MoreA = Step(pMain, &A);
        if (MoreB) MoreB = Step(pScan, &B);
    }
    Mp3Decoder_Destroy(pScan);
    Mp3Decoder_Destroy(pMain);

    printf("song A %zu samples, song B %zu samples\n", A.Samples, B.Samples);
    assert(A.Samples > 44100 * 2 * 5 && B.Samples > 44100 * 2 * 5);
    assert(A.Samples == RefA.Samples && !memcmp(A.pPcm, RefA.pPcm, A.Samples * 2));
    assert(B.Samples == RefB.Samples && !memcmp(B.pPcm, RefB.pPcm, B.Samples * 2));
    puts("PASS: shared MP3 decoders in turns match separate decoders");
    return 0;
}
