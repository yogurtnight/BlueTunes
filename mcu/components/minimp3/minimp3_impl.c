// Builds the minimp3 decoder once for the whole firmware, from a copy of
// minimp3.h patched at build time (see CMakeLists.txt) so that its ~16 KB
// per-frame scratch space lives in a separately allocated buffer instead of
// on the calling task's stack.
// MINIMP3_ONLY_MP3: skip MP1/MP2 support (smaller).
// MINIMP3_NO_SIMD: the ESP32 has no SSE/NEON.
#include "minimp3_scratch.h"

void *g_minimp3_scratch;

#define MINIMP3_IMPLEMENTATION
#define MINIMP3_ONLY_MP3
#define MINIMP3_NO_SIMD
#include "minimp3_patched.h"

size_t minimp3_scratch_size(void)
{
    return sizeof(mp3dec_scratch_t);
}

void minimp3_set_scratch(void *pScratch)
{
    g_minimp3_scratch = pScratch;
}
