// Builds the minimp3 decoder once for the whole firmware.
// MINIMP3_ONLY_MP3: skip MP1/MP2 support (smaller).
// MINIMP3_NO_SIMD: the ESP32 has no SSE/NEON.
#define MINIMP3_IMPLEMENTATION
#define MINIMP3_ONLY_MP3
#define MINIMP3_NO_SIMD
#include "minimp3.h"
