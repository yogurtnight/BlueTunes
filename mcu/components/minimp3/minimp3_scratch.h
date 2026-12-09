#pragma once

// The decoder's per-frame scratch buffer is allocated by the caller (one
// decoder at a time). Set it before calling mp3dec_decode_frame().
#include <stddef.h>

size_t minimp3_scratch_size(void);
void minimp3_set_scratch(void *pScratch);
