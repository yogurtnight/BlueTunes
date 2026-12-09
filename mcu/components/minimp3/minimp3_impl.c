// Builds the minimp3 decoder once for the whole firmware, from a copy of
// minimp3.h patched at build time (see CMakeLists.txt):
//  - the per-frame scratch struct is reached through g_minimp3_scratch
//    instead of living on the calling task's stack (~16 KB);
//  - its big float arrays (grbuf, syn) and the decoder state's float arrays
//    (mdct_overlap, qmf_state) become pointers, so they can be placed in IRAM.
// MINIMP3_ONLY_MP3: skip MP1/MP2 support (smaller).
// MINIMP3_NO_SIMD: the ESP32 has no SSE/NEON.
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"

void *g_minimp3_scratch;

// IRAM accepts only whole 32-bit reads and writes; a single byte access
// crashes (LoadStoreError). The library memcpy/memset may use byte accesses,
// so inside the decoder they are replaced by these, which move whole words
// whenever pointers and size allow (always the case for the float arrays)
// and bytes otherwise (only ever on byte data, which lives in normal RAM).
// This file is built with -fno-builtin -fno-tree-loop-distribute-patterns
// (see CMakeLists.txt) so the compiler doesn't turn loops back into calls.
static inline bool WordAligned(const void *a, const void *b, size_t n)
{
    return (((uintptr_t)a | (uintptr_t)b | n) & 3u) == 0;
}

static void *Mp3Memcpy(void *pDst, const void *pSrc, size_t n)
{
    if (WordAligned(pDst, pSrc, n))
    {
        volatile uint32_t *d = pDst;
        const volatile uint32_t *s = pSrc;
        for (size_t i = 0; i < n / 4; ++i) d[i] = s[i];
    }
    else
    {
        volatile uint8_t *d = pDst;
        const volatile uint8_t *s = pSrc;
        for (size_t i = 0; i < n; ++i) d[i] = s[i];
    }
    return pDst;
}

__attribute__((unused)) static void *Mp3Memmove(void *pDst, const void *pSrc, size_t n)
{
    if ((uintptr_t)pDst <= (uintptr_t)pSrc || (uintptr_t)pDst >= (uintptr_t)pSrc + n)
        return Mp3Memcpy(pDst, pSrc, n);    // forward copy is safe
    if (WordAligned(pDst, pSrc, n))
    {
        volatile uint32_t *d = pDst;
        const volatile uint32_t *s = pSrc;
        for (size_t i = n / 4; i-- > 0;) d[i] = s[i];
    }
    else
    {
        volatile uint8_t *d = pDst;
        const volatile uint8_t *s = pSrc;
        for (size_t i = n; i-- > 0;) d[i] = s[i];
    }
    return pDst;
}

static void *Mp3Memset(void *pDst, int Value, size_t n)
{
    const uint8_t Byte = (uint8_t)Value;
    if (WordAligned(pDst, pDst, n))
    {
        volatile uint32_t *d = pDst;
        const uint32_t Word = Byte * 0x01010101u;
        for (size_t i = 0; i < n / 4; ++i) d[i] = Word;
    }
    else
    {
        volatile uint8_t *d = pDst;
        for (size_t i = 0; i < n; ++i) d[i] = Byte;
    }
    return pDst;
}

#define memcpy Mp3Memcpy
#define memmove Mp3Memmove
#define memset Mp3Memset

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
    // Instruction RAM only allows 32-bit accesses, which is all float arrays get.
    float *p = heap_caps_malloc(Count * sizeof(float), MALLOC_CAP_EXEC | MALLOC_CAP_32BIT);
    *pInIram = p != NULL;
    if (p == NULL) p = heap_caps_malloc(Count * sizeof(float), MALLOC_CAP_8BIT);
    return p;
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
    for (int k = 0; k < kArrays; ++k) Mp3Memset(pDec->pArray[k], 0, kCounts[k] * sizeof(float));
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
