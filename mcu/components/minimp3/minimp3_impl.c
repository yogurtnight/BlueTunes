// Builds the minimp3 decoder once for the whole firmware, from a copy of
// minimp3.h patched at build time (see CMakeLists.txt):
//  - the per-frame scratch struct is reached through g_minimp3_scratch
//    instead of living on the calling task's stack (~16 KB);
//  - its big float arrays (grbuf, syn) and the decoder state's float arrays
//    (mdct_overlap, qmf_state) become pointers to separately allocated
//    blocks, which fit into fragmented RAM more easily than one 23 KB lump.
// MINIMP3_ONLY_MP3: skip MP1/MP2 support (smaller).
// MINIMP3_NO_SIMD: the ESP32 has no SSE/NEON.
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"

void *g_minimp3_scratch;

// Whole-word clear for the float arrays.
static void ClearWords(void *pDst, size_t Bytes)
{
    volatile uint32_t *d = pDst;
    for (size_t i = 0; i < Bytes / 4; ++i) d[i] = 0;
}

#define MINIMP3_IMPLEMENTATION
#define MINIMP3_ONLY_MP3
#define MINIMP3_NO_SIMD
#include "minimp3_patched.h"
#include "minimp3_scratch.h"    // its #include "minimp3.h" is skipped: same include guard

enum {
    kOverlapFloats = 2 * 9 * 32,
    kQmfFloats = 15 * 2 * 32,
    kGrbufFloats = 2 * 576,
    kSynFloats = (18 + 15) * 2 * 32,
    kArrays = 4,
};

struct Mp3Decoder {
    mp3dec_t State;
    mp3dec_scratch_t Scratch;
    float *pArray[kArrays];
    bool InIram[kArrays];
};

static float *AllocFloats(size_t Count, bool *pInIram)
{
    // Normal RAM: the ESP32's floating-point unit can't load from or store
    // to IRAM at all (LoadStoreError), so these arrays can't go there.
    // Separate blocks are still easier to fit than one big one.
    *pInIram = false;
    return heap_caps_malloc(Count * sizeof(float), MALLOC_CAP_8BIT);
}

static const size_t kCounts[kArrays] = { kSynFloats, kGrbufFloats, kQmfFloats, kOverlapFloats };

Mp3Decoder_t *Mp3Decoder_Create(void)
{
    Mp3Decoder_t *pDec = heap_caps_calloc(1, sizeof(Mp3Decoder_t), MALLOC_CAP_8BIT);
    if (pDec == NULL) return NULL;
    // Biggest first, so they get the IRAM if it can't hold them all.
    for (int k = 0; k < kArrays; ++k)
    {
        pDec->pArray[k] = AllocFloats(kCounts[k], &pDec->InIram[k]);
        if (pDec->pArray[k] == NULL)
        {
            Mp3Decoder_Destroy(pDec);
            return NULL;
        }
    }
    pDec->Scratch.syn = (float (*)[2 * 32])pDec->pArray[0];
    pDec->Scratch.grbuf = (float (*)[576])pDec->pArray[1];
    pDec->State.qmf_state = pDec->pArray[2];
    pDec->State.mdct_overlap = (float (*)[9 * 32])pDec->pArray[3];
    Mp3Decoder_Reset(pDec);
    return pDec;
}

void Mp3Decoder_Destroy(Mp3Decoder_t *pDec)
{
    if (pDec == NULL) return;
    if (g_minimp3_scratch == &pDec->Scratch) g_minimp3_scratch = NULL;
    for (int k = 0; k < kArrays; ++k) free(pDec->pArray[k]);
    free(pDec);
}

void Mp3Decoder_Reset(Mp3Decoder_t *pDec)
{
    mp3dec_init(&pDec->State);
    // No history from the previous file. Whole-word stores only (IRAM).
    for (int k = 0; k < kArrays; ++k) ClearWords(pDec->pArray[k], kCounts[k] * sizeof(float));
}

int Mp3Decoder_Decode(Mp3Decoder_t *pDec, const uint8_t *pMp3, int Bytes, int16_t *pPcm,
                      mp3dec_frame_info_t *pInfo)
{
    g_minimp3_scratch = &pDec->Scratch;
    return mp3dec_decode_frame(&pDec->State, pMp3, Bytes, pPcm, pInfo);
}

void Mp3Decoder_Usage(const Mp3Decoder_t *pDec, uint32_t *pDram, uint32_t *pIram)
{
    uint32_t Dram = sizeof(Mp3Decoder_t), Iram = 0;
    for (int k = 0; k < kArrays; ++k)
    {
        if (pDec->InIram[k]) Iram += kCounts[k] * sizeof(float);
        else Dram += kCounts[k] * sizeof(float);
    }
    *pDram = Dram;
    *pIram = Iram;
}
