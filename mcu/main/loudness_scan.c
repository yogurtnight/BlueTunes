#include "loudness_scan.h"

#include "sound_fx.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct LoudScan {
    FILE *pFile;
    Mp3Decoder_t *pDec;
    bool OwnsDec;
    int16_t *pPcm;
    uint8_t In[kLoudScan_InBytes];
    size_t Avail, Pos;
    long AudioStart, AudioEnd;
    unsigned Excerpts, Seconds, Excerpt;
    uint32_t Rate;
    uint32_t Wanted, Got;           // frames in this excerpt
    uint32_t SkipFrames;            // decoded frames dropped after a jump (decoder settling)
    uint32_t TotalFrames;           // measured, all excerpts
    uint32_t Key;
    bool Done;
    SoundLoudness_t Meter;
};

uint32_t LoudScan_Bytes(void) { return (uint32_t)sizeof(LoudScan_t); }

static uint32_t Syncsafe(const uint8_t *b)
{
    return ((uint32_t)(b[0] & 0x7F) << 21) | ((uint32_t)(b[1] & 0x7F) << 14) | ((uint32_t)(b[2] & 0x7F) << 7) |
           (b[3] & 0x7F);
}

// Jumps to the start of excerpt k.
static void Seek(LoudScan_t *s)
{
    const long Bytes = s->AudioEnd - s->AudioStart;
    // Centres of Excerpts equal parts, so the intro and outro count little.
    const long At = s->AudioStart + (long)((2 * (int64_t)s->Excerpt + 1) * Bytes / (2 * (int64_t)s->Excerpts));
    (void)fseek(s->pFile, At, SEEK_SET);
    s->Avail = s->Pos = 0;
    s->Got = 0;
    s->SkipFrames = 2;
    Mp3Decoder_Reset(s->pDec);
}

LoudScan_t *LoudScan_Open(const char *pPath, Mp3Decoder_t *pDecoder, bool Borrow, int16_t *pPcm,
                          unsigned Excerpts, unsigned Seconds)
{
    if (pPath == NULL || pPath[0] == '\0' || Excerpts == 0 || Seconds == 0) return NULL;
    LoudScan_t *s = calloc(1, sizeof(LoudScan_t));
    if (s == NULL) return NULL;
    s->OwnsDec = !Borrow;
    s->pDec = Borrow ? pDecoder : Mp3Decoder_CreateShared(pDecoder);
    s->pFile = s->pDec != NULL ? fopen(pPath, "rb") : NULL;
    if (s->pFile == NULL)
    {
        LoudScan_Close(s);
        return NULL;
    }
    s->pPcm = pPcm;
    s->Excerpts = Excerpts;
    s->Seconds = Seconds;
    // The audio: after an ID3v2 tag, before an ID3v1 tag.
    uint8_t h[10];
    if (fread(h, 1, 10, s->pFile) == 10 && memcmp(h, "ID3", 3) == 0)
        s->AudioStart = 10 + (long)Syncsafe(h + 6) + ((h[5] & 0x10) ? 10 : 0);
    (void)fseek(s->pFile, 0, SEEK_END);
    s->AudioEnd = ftell(s->pFile);
    const char *pBelow = strncmp(pPath, "/sdcard/", 8) == 0 ? pPath + 8 : pPath;
    s->Key = SoundFx_SongKey(pBelow, (uint32_t)s->AudioEnd);
    char Tag[3];
    if (s->AudioEnd - s->AudioStart > 128 && fseek(s->pFile, s->AudioEnd - 128, SEEK_SET) == 0 &&
        fread(Tag, 1, 3, s->pFile) == 3 && memcmp(Tag, "TAG", 3) == 0)
        s->AudioEnd -= 128;
    if (s->AudioEnd - s->AudioStart < 4096)
    {
        LoudScan_Close(s);
        return NULL;
    }
    Seek(s);
    return s;
}

uint32_t LoudScan_Key(const LoudScan_t *pScan) { return pScan->Key; }

bool LoudScan_Step(LoudScan_t *s)
{
    if (s->Done) return false;
    for (int Tries = 0; Tries < 4; ++Tries)
    {
        if (s->Avail - s->Pos < 1536)
        {
            memmove(s->In, s->In + s->Pos, s->Avail - s->Pos);
            s->Avail -= s->Pos;
            s->Pos = 0;
            s->Avail += fread(s->In + s->Avail, 1, sizeof(s->In) - s->Avail, s->pFile);
        }
        if (s->Pos >= s->Avail) { s->Done = true; return false; }     // end of file
        mp3dec_frame_info_t Info;
        const int n = Mp3Decoder_Decode(s->pDec, s->In + s->Pos, (int)(s->Avail - s->Pos), s->pPcm, &Info);
        if (Info.frame_bytes == 0)
        {
            if (s->Pos == 0 && s->Avail == sizeof(s->In)) s->Pos = s->Avail;   // junk: drop it
            else if (feof(s->pFile)) { s->Done = true; return false; }
            continue;
        }
        s->Pos += (size_t)Info.frame_bytes;
        if (n <= 0 || Info.hz <= 0) continue;
        if (s->SkipFrames > 0) { --s->SkipFrames; return true; }
        if ((uint32_t)Info.hz != s->Rate)
        {
            if (s->Rate != 0) { s->Done = true; return false; }     // rate changes mid-file: give up here
            s->Rate = (uint32_t)Info.hz;
            SoundLoudness_Reset(&s->Meter, s->Rate);
            s->Wanted = s->Rate * s->Seconds;
        }
        if (Info.channels == 1)
            for (int k = n - 1; k >= 0; --k) s->pPcm[2 * k + 1] = s->pPcm[2 * k] = s->pPcm[k];
        SoundLoudness_Add(&s->Meter, s->pPcm, (size_t)n);
        s->Got += (uint32_t)n;
        s->TotalFrames += (uint32_t)n;
        if (s->Got >= s->Wanted)
        {
            if (++s->Excerpt >= s->Excerpts) { s->Done = true; return false; }
            Seek(s);
        }
        return true;
    }
    return true;
}

int32_t LoudScan_Result(const LoudScan_t *s, uint32_t *pSeconds)
{
    if (pSeconds != NULL) *pSeconds = s->Rate != 0 ? s->TotalFrames / s->Rate : 0;
    return SoundLoudness_CentiDb(&s->Meter);
}

void LoudScan_Close(LoudScan_t *s)
{
    if (s == NULL) return;
    if (s->pFile != NULL) fclose(s->pFile);
    if (s->OwnsDec) Mp3Decoder_Destroy(s->pDec);
    free(s);
}

// --- Cache -------------------------------------------------------------------

void LoudCache_Lookup(const char *pCachePath, LoudCacheEntry_t *pEntries, unsigned Count)
{
    for (unsigned k = 0; k < Count; ++k) { pEntries[k].CentiDb = INT32_MIN; pEntries[k].Whole = false; }
    FILE *f = fopen(pCachePath, "r");
    if (f == NULL) return;
    char Line[48];
    while (fgets(Line, sizeof(Line), f) != NULL)
    {
        unsigned long Key;
        long Db;
        char Kind;
        if (sscanf(Line, "%lx %ld %c", &Key, &Db, &Kind) != 3) continue;
        for (unsigned k = 0; k < Count; ++k)
        {
            if (pEntries[k].Key != (uint32_t)Key) continue;
            const bool Whole = Kind == 'F';
            if (pEntries[k].Whole && !Whole) continue;
            pEntries[k].CentiDb = (int32_t)Db;
            pEntries[k].Whole = Whole;
        }
    }
    fclose(f);
}

bool LoudCache_Store(const char *pCachePath, uint32_t Key, int32_t CentiDb, bool Whole)
{
    if (CentiDb == INT32_MIN) return false;
    LoudCacheEntry_t Old = {.Key = Key};
    LoudCache_Lookup(pCachePath, &Old, 1);
    if (Old.CentiDb != INT32_MIN && (Old.Whole || !Whole))
    {
        if (Old.Whole && !Whole) return true;                         // keep the better one
        if (labs((long)(Old.CentiDb - CentiDb)) < 50) return true;     // same, within 0.5 dB
    }
    FILE *f = fopen(pCachePath, "a");
    if (f == NULL) return false;
    const bool Ok = fprintf(f, "%08lx %ld %c\n", (unsigned long)Key, (long)CentiDb, Whole ? 'F' : 'S') > 0;
    return fclose(f) == 0 && Ok;
}
