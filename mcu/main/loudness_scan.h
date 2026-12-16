#pragma once

// SOUND CHECK's measurements: how loud a song is, from short excerpts
// spread across it, measured a frame at a time so it can run between the
// playing song's frames, and a small cache of results on the SD card so each
// song is measured once. Plain C (stdio + the MP3 decoder), tested on a PC.

#include <stdbool.h>
#include <stdint.h>

#include "minimp3_scratch.h"

typedef struct LoudScan LoudScan_t;

enum {
    kLoudScan_InBytes = 2048,
};

// Opens pPath and prepares to measure Excerpts excerpts of Seconds each.
// Borrow: use pDecoder itself (it must be idle until LoudScan_Close, and is
// left in no particular state: reset it after); else a second decoder that
// shares pDecoder's per-frame memory (~7 KB more; same task only). Decoded
// audio goes through pPcm (MINIMP3_MAX_SAMPLES_PER_FRAME samples, free
// between calls). NULL: no memory, or the file can't be opened.
LoudScan_t *LoudScan_Open(const char *pPath, Mp3Decoder_t *pDecoder, bool Borrow, int16_t *pPcm,
                          unsigned Excerpts, unsigned Seconds);
// One MP3 frame of work. False when finished (or the file ended / failed).
bool LoudScan_Step(LoudScan_t *pScan);
// Loudness so far (centi-dB, INT32_MIN: nothing measured); *pSeconds:
// how much audio it is based on.
int32_t LoudScan_Result(const LoudScan_t *pScan, uint32_t *pSeconds);
void LoudScan_Close(LoudScan_t *pScan);
// The song's cache key (path and size, see SoundFx_SongKey).
uint32_t LoudScan_Key(const LoudScan_t *pScan);
// Bytes of RAM one scan holds besides the decoder (for the log).
uint32_t LoudScan_Bytes(void);

// The cache: one line per measurement, "<key> <centi-dB> <F|S>", F for a
// whole song played through, S for excerpts. The last line for a key wins,
// except that excerpts never replace a whole-song measurement.
typedef struct {
    uint32_t Key;
    int32_t CentiDb;        // INT32_MIN: not in the cache
    bool Whole;
} LoudCacheEntry_t;

// Looks up Count keys in one pass over the file.
void LoudCache_Lookup(const char *pCachePath, LoudCacheEntry_t *pEntries, unsigned Count);
// Adds a line (unless the cache already says about the same).
bool LoudCache_Store(const char *pCachePath, uint32_t Key, int32_t CentiDb, bool Whole);
