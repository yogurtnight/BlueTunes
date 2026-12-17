#include "gb_mode.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

enum {
    kEntry = 0x100,
    kHeaderEnd = 0x150,
    kCgbFlag = 0x143,
    kHeaderChecksum = 0x14D,
};

GbModeKind_t GbMode_Kind(const uint8_t *h, size_t Size)
{
    if (h == NULL || Size < kHeaderEnd) return kGbMode_Unknown;
    const uint8_t Flag = h[kCgbFlag];
    if ((Flag & 0x80) == 0) return kGbMode_GameBoy;
    // 0xC0: Color only. Bits 2-3 set ("PGB" values) are left alone too.
    if ((Flag & 0x40) != 0 || (Flag & 0x0C) != 0) return kGbMode_ColorOnly;
    return kGbMode_Dual;
}

// Where the game's first instructions go. Usually "nop / jp $0150".
static bool EntryTarget(const uint8_t *b, uint16_t *pTarget)
{
    if (b[kEntry] == 0x00 && b[kEntry + 1] == 0xC3)
    {
        *pTarget = (uint16_t)(b[kEntry + 2] | (b[kEntry + 3] << 8));
        return true;
    }
    if (b[kEntry] == 0xC3)
    {
        *pTarget = (uint16_t)(b[kEntry + 1] | (b[kEntry + 2] << 8));
        return true;
    }
    if (b[kEntry] == 0x00 && b[kEntry + 1] == 0x18)     // nop / jr
    {
        *pTarget = (uint16_t)(kEntry + 3 + (int8_t)b[kEntry + 2]);
        return true;
    }
    if (b[kEntry] == 0x18)                              // jr
    {
        *pTarget = (uint16_t)(kEntry + 2 + (int8_t)b[kEntry + 1]);
        return true;
    }
    return false;
}

// "jr" from 0x102 lands at 0x104 + d.
static bool InJrRange(uint16_t Target) { return Target >= 0x104 - 128 && Target <= 0x104 + 127; }

// A spot for "jp Target" within reach of 0x102 when the game's own target
// isn't: unused filler (8+ bytes of 0x00 or 0xFF) between the interrupt
// vectors and the header, 0x68-0xFF.
static int FindTrampoline(const uint8_t *b)
{
    for (int Start = 0x68; Start + 8 <= kEntry; ++Start)
    {
        const uint8_t Fill = b[Start];
        if (Fill != 0x00 && Fill != 0xFF) continue;
        int n = 0;
        while (Start + n < kEntry && b[Start + n] == Fill) ++n;
        if (n >= 8)
        {
            int At = Start + 2;                         // keep a little filler before it
            if (At < 0x104 - 128) At = 0x104 - 128;     // within jr's reach
            if (At + 3 <= Start + n && InJrRange((uint16_t)At)) return At;
        }
        Start += n;
    }
    return -1;
}

GbPatch_t GbMode_Patch(uint8_t *b, size_t Size)
{
    const GbModeKind_t Kind = GbMode_Kind(b, Size);
    if (Kind != kGbMode_Dual && Kind != kGbMode_ColorOnly) return kGbPatch_NotColor;
    uint16_t Target;
    if (!EntryTarget(b, &Target)) return kGbPatch_Entry;
    uint16_t JrTo = Target;
    if (!InJrRange(Target))
    {
        const int At = FindTrampoline(b);
        if (At < 0) return kGbPatch_Entry;
        b[At] = 0xC3;                                   // jp Target
        b[At + 1] = (uint8_t)(Target & 0xFF);
        b[At + 2] = (uint8_t)(Target >> 8);
        JrTo = (uint16_t)At;
    }
    b[kEntry] = 0x3E;                                   // ld a, $01 (an original Game Boy)
    b[kEntry + 1] = 0x01;
    b[kEntry + 2] = 0x18;                               // jr Target
    b[kEntry + 3] = (uint8_t)(int8_t)(JrTo - 0x104);

    b[kCgbFlag] = 0x00;                                 // not a Color game: Game Boy mode
    uint8_t x = 0;
    for (int i = 0x134; i <= 0x14C; ++i) x = (uint8_t)(x - b[i] - 1);
    b[kHeaderChecksum] = x;
    // The global checksum (0x14E) isn't checked by the boot ROM.
    return kGbPatch_Ok;
}

// --- The list ---------------------------------------------------------------

static void Trim(char *s)
{
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ')) s[--n] = '\0';
}

bool GbMode_IsOn(const char *pListPath, const char *pRomBelow)
{
    FILE *f = fopen(pListPath, "r");
    if (f == NULL) return false;
    char Line[300];
    bool On = false;
    while (!On && fgets(Line, sizeof(Line), f) != NULL)
    {
        Trim(Line);
        On = Line[0] != '\0' && strcasecmp(Line, pRomBelow) == 0;
    }
    fclose(f);
    return On;
}

bool GbMode_Set(const char *pListPath, const char *pRomBelow, bool On)
{
    if (pRomBelow == NULL || pRomBelow[0] == '\0' || strchr(pRomBelow, '\n') != NULL) return false;
    if (GbMode_IsOn(pListPath, pRomBelow) == On) return true;
    if (On)
    {
        FILE *f = fopen(pListPath, "a");
        if (f == NULL) return false;
        const bool Ok = fprintf(f, "%s\n", pRomBelow) > 0;
        return fclose(f) == 0 && Ok;
    }
    // Off: rewrite the list without it (small file).
    FILE *f = fopen(pListPath, "r");
    if (f == NULL) return true;
    fseek(f, 0, SEEK_END);
    const long Size = ftell(f);
    rewind(f);
    char *pAll = Size > 0 && Size < 64 * 1024 ? malloc((size_t)Size + 1) : NULL;
    if (pAll == NULL) { fclose(f); return false; }
    const size_t Got = fread(pAll, 1, (size_t)Size, f);
    fclose(f);
    pAll[Got] = '\0';
    f = fopen(pListPath, "w");
    if (f == NULL) { free(pAll); return false; }
    bool Ok = true;
    for (char *pLine = strtok(pAll, "\n"); pLine != NULL; pLine = strtok(NULL, "\n"))
    {
        Trim(pLine);
        if (pLine[0] != '\0' && strcasecmp(pLine, pRomBelow) != 0) Ok = fprintf(f, "%s\n", pLine) > 0 && Ok;
    }
    free(pAll);
    return fclose(f) == 0 && Ok;
}
