#include "game_table.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

typedef struct { uint32_t Crc; GameInfo_t Info; } KnownGame_t;
typedef struct { const char *pLanguage, *pRegion, *pVersion; bool Several; } Release_t;      // (Several: came out in several versions)
typedef struct { uint32_t Crc; const char *pKey; GameInfo_t Info; } OwnGame_t;

#include "game_table.inc"

enum { kNumKnown = sizeof(kKnownGames) / sizeof(kKnownGames[0]), kNumOwn = sizeof(kOwnGames) / sizeof(kOwnGames[0]),
       kNumNames = sizeof(kNameHashes) / sizeof(kNameHashes[0]) };

// Does the text start with the key? Only letters and digits count.
static bool StartsWith(const char *pText, size_t Size, const char *pKey)
{
    for (size_t k = 0; k < Size && pText[k] != '\0' && *pKey != '\0'; ++k)
    {
        char c = pText[k];
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) continue;
        if (c != *pKey++) return false;
    }
    return *pKey == '\0';
}

// UTF-8: the letter without its accent (Latin-1 only), 0: another character.
// *ppText goes on to the next one.
static char PlainLetter(const char **ppText)
{
    static const char kLatin[] = "aaaaaaaceeeeiiiidnooooo ouuuuy  aaaaaaaceeeeiiiidnooooo ouuuuy y";
    const uint8_t c = (uint8_t)*(*ppText)++;
    if (c < 0x80) return (char)(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    if (c == 0xC3 && ((uint8_t)**ppText & 0xC0) == 0x80) return kLatin[(uint8_t)*(*ppText)++ & 0x3F];
    while (((uint8_t)**ppText & 0xC0) == 0x80) ++*ppText;
    return 0;
}

static size_t StemLength(const char *pName)
{
    const size_t n = strlen(pName);
    if (n > 3 && strcasecmp(pName + n - 3, ".gb") == 0) return n - 3;
    if (n > 4 && strcasecmp(pName + n - 4, ".gbc") == 0) return n - 4;
    return n;
}
// Where "(USA)" or "[!]" starts, or Length.
static size_t BracketAt(const char *pName, size_t Length)
{
    for (size_t k = 1; k < Length; ++k) if (pName[k] == '(' || pName[k] == '[') return k;
    return Length;
}

static uint32_t HashByte(uint32_t h, char c)
{
    h ^= (uint8_t)c;
    for (int k = 0; k < 8; ++k) h = (h >> 1) ^ (0xEDB88320u & (0u - (h & 1)));
    return h;
}

// Only the words of a file name count (name_hash in make_game_table.py).
static uint32_t HashName(const char *pName)
{
    const char *const pEnd = pName + BracketAt(pName, StemLength(pName));
    char Word[10];
    size_t n = 0, Total = 0;
    uint32_t h = 0xFFFFFFFFu;
    for (;;)
    {
        const bool End = pName >= pEnd;
        char c = End ? ' ' : PlainLetter(&pName);
        if (c == '\'' || c == 0) continue;
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
        {
            // Long ones are none of the words below: they can go right away.
            if (n == sizeof(Word) - 1)
            {
                for (size_t k = 0; k < n; ++k) h = HashByte(h, Word[k]);
                Total += n;
                n = sizeof(Word);
            }
            if (n >= sizeof(Word)) { h = HashByte(h, c); ++Total; }
            else Word[n++] = c;
            continue;
        }
        if (n > 0 && n < sizeof(Word))
        {
            static const char *const kSkip[] = {"the", "a", "an", "and", "version"};
            static const char *const kNumber[] = {"ii", "iii", "iv"};
            Word[n] = '\0';
            for (size_t k = 0; k < 5; ++k) if (strcmp(Word, kSkip[k]) == 0) n = 0;
            for (size_t k = 0; k < 3; ++k) if (n > 0 && strcmp(Word, kNumber[k]) == 0) { Word[0] = (char)('2' + k); n = 1; }
            for (size_t k = 0; k < n; ++k) h = HashByte(h, Word[k]);
            Total += n;
        }
        n = 0;
        if (End) return Total >= 3 ? ~h : 0;
    }
}

static const GameInfo_t *FindByName(const char *pFileName)
{
    const uint32_t Hash = HashName(pFileName);
    size_t Low = 0, High = Hash != 0 ? kNumNames : 0;
    while (Low < High)
    {
        const size_t Middle = (Low + High) / 2;
        if (kNameHashes[Middle] < Hash) Low = Middle + 1;
        else High = Middle;
    }
    return Hash != 0 && Low < kNumNames && kNameHashes[Low] == Hash ? &kKnownGames[kNameGames[Low]].Info : NULL;
}

enum { kNote_File = 16 };      // only the file's name counts: ROM hacks have the same name inside

static const OwnGame_t *FindOwn(const char *pTitle16, const char *pFileName, const uint32_t *pCrc)
{
    // A ROM hack first: it has the name of the game it was made from.
    for (size_t k = 0; pCrc != NULL && k < kNumOwn; ++k)
        if (kOwnGames[k].pKey[0] == '\0' && kOwnGames[k].Crc == *pCrc) return &kOwnGames[k];
    for (size_t k = 0; k < kNumOwn; ++k)
        if (kOwnGames[k].pKey[0] != '\0' && (kOwnGames[k].Info.Notes & kNote_File) == 0 && StartsWith(pTitle16, 16, kOwnGames[k].pKey)) return &kOwnGames[k];
    for (size_t k = 0; k < kNumOwn; ++k)
        if (kOwnGames[k].pKey[0] != '\0' && StartsWith(pFileName, SIZE_MAX, kOwnGames[k].pKey)) return &kOwnGames[k];
    return NULL;
}

void GameTable_Find(const char *pTitle16, const char *pFileName, const uint32_t *pCrc, GameInfo_t *pInfo)
{
    memset(pInfo, 0, sizeof(*pInfo));
    size_t Low = 0, High = pCrc != NULL ? kNumKnown : 0;
    while (Low < High)
    {
        const size_t Middle = (Low + High) / 2;
        if (kKnownGames[Middle].Crc < *pCrc) Low = Middle + 1;
        else High = Middle;
    }
    if (pCrc != NULL && Low < kNumKnown && kKnownGames[Low].Crc == *pCrc)
    {
        *pInfo = kKnownGames[Low].Info;
        pInfo->Notes |= kGameNote_Exact;
    }
    else
    {
        const GameInfo_t *const pNamed = FindByName(pFileName);
        if (pNamed != NULL) *pInfo = *pNamed;
        pInfo->Release = 0;             // which one it was made from isn't known
    }

    const OwnGame_t *const pOwn = FindOwn(pTitle16, pFileName, pCrc);
    if (pOwn == NULL) return;
    const GameInfo_t *const o = &pOwn->Info;
    if ((o->Notes & kNote_File) != 0)
    {
        // A backup of a cartridge that isn't an exact copy: the game it says it is.
        const GameInfo_t *const pNamed = pInfo->Title == 0 ? FindByName(GameTable_Title(o->Title)) : NULL;
        if (pNamed != NULL) *pInfo = *pNamed;
        if (pNamed != NULL) pInfo->Release = 0;
        return;
    }
    if (pOwn->pKey[0] == '\0') pInfo->Notes |= kGameNote_Exact;
    if (o->Title != 0) pInfo->Title = o->Title;
    if (o->Release != 0) pInfo->Release = o->Release;
    if (o->Developer != 0 || o->Publisher != 0) { pInfo->Developer = o->Developer; pInfo->Publisher = o->Publisher; }
    if (o->Year != 0) { pInfo->Year = o->Year; pInfo->Month = o->Month; pInfo->Day = o->Day; }
    if (o->Genre != 0) pInfo->Genre = o->Genre;
    if (o->Players != 0) pInfo->Players = o->Players;
    pInfo->Notes |= o->Notes;
}

GbModeKind_t GameTable_Kind(const uint8_t *pHeader, size_t Size, const char *pFileName)
{
    const GbModeKind_t Kind = GbMode_Kind(pHeader, Size);
    if (Kind != kGbMode_ColorOnly) return Kind;
    const OwnGame_t *const pOwn = FindOwn((const char *)pHeader + 0x134, pFileName, NULL);
    return pOwn != NULL && (pOwn->Info.Notes & kGameNote_Dual) != 0 ? kGbMode_Dual : Kind;
}

void GameTable_Release(uint16_t Release, char *pOut, size_t Size)
{
    pOut[0] = '\0';
    if (Release == 0 || Release >= sizeof(kReleases) / sizeof(kReleases[0])) return;
    const Release_t *const r = &kReleases[Release];
    if (r->pLanguage[0] == '\0') snprintf(pOut, Size, "%s", r->pVersion);     // (our own list)
    else snprintf(pOut, Size, "%s (%s)%s%s", r->pLanguage, r->pRegion, r->pVersion[0] != '\0' ? "  " : "", r->pVersion);
}

// " (1.1)" for a game with several versions; for a Twin " (1.1, USA)": what
// tells copies of a game apart.
static void ShortRelease(uint16_t Release, bool Twin, char *pOut, size_t Size)
{
    pOut[0] = '\0';
    if (Release == 0 || Release >= sizeof(kReleases) / sizeof(kReleases[0])) return;
    const Release_t *const r = &kReleases[Release];
    if (Twin) snprintf(pOut, Size, " (%s%s%s)", r->pVersion, r->pVersion[0] != '\0' && r->pRegion[0] != '\0' ? ", " : "", r->pRegion);
    else if (r->Several) snprintf(pOut, Size, " (%s)", r->pVersion);
}

void GameTable_ShownName(uint16_t Title, uint16_t Release, bool Brackets, bool Twin, const char *pFileName, char *pOut, size_t Size)
{
    const int Stem = (int)StemLength(pFileName), At = (int)BracketAt(pFileName, (size_t)Stem);
    const char *const pTitle = GameTable_Title(Title);
    char Short[64];
    ShortRelease(Release, Twin, Short, sizeof(Short));
    if (pTitle[0] == '\0') snprintf(pOut, Size, "%.*s", Stem, pFileName);
    else if (Short[0] != '\0') snprintf(pOut, Size, "%s%s", pTitle, Short);
    else if ((Brackets || Twin) && At < Stem) snprintf(pOut, Size, "%s %.*s", pTitle, Stem - At, pFileName + At);
    else if (Twin) snprintf(pOut, Size, "%.*s", Stem, pFileName);
    else snprintf(pOut, Size, "%s", pTitle);
}

bool GameTable_FileName(uint16_t Title, uint16_t Release, bool Twin, const char *pFileName, char *pOut, size_t Size)
{
    const char *p = GameTable_Title(Title);
    char Short[64] = "";
    ShortRelease(Release, Twin, Short, sizeof(Short));
    if (p[0] == '\0') return false;
    size_t n = 0;
    while (*p != '\0' && n + 4 < Size)
    {
        const char *const pFrom = p;
        const char c = PlainLetter(&p);
        if (c == 0) continue;
        if (c == ':') { if (*p == ' ') pOut[n++] = ' '; pOut[n++] = '-'; }
        else if (c == '/' || c == '\\' || c == '|') pOut[n++] = '-';
        else if (c == '"') pOut[n++] = '\'';
        else if (strchr("*?<>", c) != NULL || (uint8_t)c < 0x20) continue;
        else pOut[n++] = (uint8_t)*pFrom < 0x80 ? *pFrom        // (PlainLetter makes it small)
                       : (uint8_t)pFrom[1] < 0xA0 && c >= 'a' ? (char)(c - 'a' + 'A') : c;
    }
    while (n > 0 && (pOut[n - 1] == '.' || pOut[n - 1] == ' ')) --n;
    if (n == 0 || *p != '\0') return false;
    const int k = snprintf(pOut + n, Size - n, "%s%s", Short, pFileName + StemLength(pFileName));
    return k > 0 && (size_t)k < Size - n;
}

void GameTable_SortKey(uint16_t Title, const char *pFileName, char *pKey, size_t Size)
{
    const char *p = GameTable_Title(Title);
    if (p[0] == '\0') p = pFileName;
    if (strncasecmp(p, "The ", 4) == 0) p += 4;
    else if (strncasecmp(p, "An ", 3) == 0) p += 3;
    else if (strncasecmp(p, "A ", 2) == 0) p += 2;
    size_t n = 0;
    while (*p != '\0' && n < Size)
    {
        const char *const pFrom = p;
        const char c = PlainLetter(&p);
        if (c != 0 && c != ' ') pKey[n++] = c;
        else if (c == ' ') { if (pFrom[0] == ' ') pKey[n++] = ' '; }
        else for (const char *q = pFrom; q < p && n < Size; ++q) pKey[n++] = *q;      // kana and so on as they are
    }
    memset(pKey + n, 0, Size - n);
}

const char *GameTable_Title(uint16_t Title) { return Title * 2u < sizeof(kTitles) ? kTitles + Title * 2u : ""; }
uint16_t GameTable_NumMakers(void) { return sizeof(kMakerAt) / sizeof(kMakerAt[0]) - 1; }
const char *GameTable_Maker(uint16_t Maker)
{
    return Maker != 0 && Maker <= GameTable_NumMakers() ? kMakers + kMakerAt[Maker] * 2u : "";
}
uint8_t GameTable_NumGenres(void) { return sizeof(kGenres) / sizeof(kGenres[0]) - 1; }
const char *GameTable_Genre(uint8_t Genre) { return Genre <= GameTable_NumGenres() ? kGenres[Genre] : ""; }
uint32_t GameTable_Id(void) { return GAME_TABLE_ID; }
