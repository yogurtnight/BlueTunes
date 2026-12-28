#pragma once

// MP3 tags: ID3v2.2 / 2.3 / 2.4 at the start of the file, ID3v1 at the end.
// Text comes out as UTF-8. Tags written in old 8-bit encodings (Shift-JIS,
// EUC-KR / CP949, Windows-1252) but labelled Latin-1, as many older
// Japanese and Korean files are, are recognised and converted.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef struct {
    char Title[96];
    char Artist[64];
    char Album[64];
    uint16_t Track;     // 0: not tagged
    uint16_t Disc;      // 0: not tagged
    uint16_t Year;      // 0: not tagged (from a full date too: iTunes writes 2014-09-09T07:00:00Z)
    char Genre[48];     // by name, also when the tag has a number
    char AlbumArtist[64];
    char ArtistSort[64], AlbumArtistSort[64];   // as they are sorted ("Swift, Taylor")
    // Loudness adjustment written by music software (ReplayGain track gain,
    // else iTunes Sound Check's iTunNORM), in centi-dB.
    int16_t GainCentiDb;
    bool HasGain;
    bool GainIsReplayGain;  // ReplayGain's reference is quieter than iTunes'

} Id3Tags_t;

// Reads the tags of an open MP3 (from its start). With ReadV1, an ID3v1 tag
// at the end fills what ID3v2 left empty. Leaves the file at its first audio
// byte. Returns true if any field was found.
bool Id3_Read(FILE *pFile, Id3Tags_t *pTags, bool ReadV1);

// Same, by path (opens and closes the file).
bool Id3_ReadPath(const char *pPath, Id3Tags_t *pTags, bool ReadV1);

// 8-bit text of unknown encoding (Latin-1 / Windows-1252, Shift-JIS, EUC-KR
// or UTF-8) to UTF-8. Always terminates pOut. Returns the length written.
size_t Id3_LegacyToUtf8(const uint8_t *pIn, size_t Length, char *pOut, size_t OutSize);

// Copies UTF-8 text, cutting it on a character boundary to fit OutSize.
void Id3_CopyUtf8(char *pOut, size_t OutSize, const char *pIn);
