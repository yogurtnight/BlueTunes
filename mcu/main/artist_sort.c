#include "artist_sort.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "artist_table.inc"

enum { kRules = 1 };        // change it when the rules below change

static size_t WordLength(const char *p)
{
    size_t n = 0;
    while (p[n] != '\0' && p[n] != ' ') ++n;
    return n;
}

static bool IsWord(const char *p, size_t n, const char *pWord)
{
    return strlen(pWord) == n && strncasecmp(p, pWord, n) == 0;
}

static bool OneOf(const char *p, size_t n, const char *const *ppWords, size_t Count)
{
    for (size_t k = 0; k < Count; ++k) if (IsWord(p, n, ppWords[k])) return true;
    return false;
}
#define ONE_OF(p, n, Words) OneOf(p, n, Words, sizeof(Words) / sizeof((Words)[0]))

static const char *const kJoiners[] = {"&", "+", "and", "with", "x", "vs", "vs.", "feat", "feat.", "ft", "ft.", "featuring"};
static const char *const kGuests[] = {"feat", "feat.", "ft", "ft.", "featuring", "(feat.", "(ft."};
static const char *const kSuffixes[] = {"Jr", "Jr.", "Sr", "Sr.", "II", "III", "IV"};
// Before a last name and part of it, with a capital: "Del Rey", "De Niro".
static const char *const kParts[] = {"De", "Del", "Della", "Di", "Da", "Dos", "Du", "La", "Le", "Van", "Von", "St.", "Saint", "El", "Mc", "Mac", "O'"};
static const char *const kSmallParts[] = {"de", "del", "della", "di", "da", "dos", "du", "la", "le", "van", "von", "der", "den", "ten", "ter", "bin"};
// Words in the names of bands, not of people.
static const char *const kBandWords[] = {
    "the", "of", "in", "on", "at", "for", "to", "no", "my", "is", "or", "a", "an", "y", "et", "und", "your", "from",
    "band", "orchestra", "quartet", "quintet", "sextet", "trio", "duo", "ensemble", "choir", "chorus", "philharmonic",
    "symphony", "experience", "project", "group", "brothers", "bros", "bros.", "sisters", "boys", "girls", "kids", "crew",
    "singers", "family", "five", "machine", "revue", "show", "players", "gang", "club", "collective", "explosion",
    "express", "company", "all-stars", "allstars", "union", "system", "syndicate", "army", "tribe",
};

// Where the part that is one name ends: before "& ..." or "feat. ...".
static size_t NameEnd(const char *pName, bool GuestsOnly)
{
    for (const char *p = pName; *p != '\0';)
    {
        const size_t n = WordLength(p);
        if (p != pName && (ONE_OF(p, n, kGuests) || (!GuestsOnly && ONE_OF(p, n, kJoiners)))) return (size_t)(p - pName) - 1;
        p += n;
        while (*p == ' ') ++p;
    }
    return strlen(pName);
}

bool ArtistSort_LastFirst(const char *pName, char *pOut, size_t OutSize)
{
    while (*pName == ' ') ++pName;
    const size_t End = NameEnd(pName, false);
    // Where the last word starts, not counting "Jr.".
    size_t Words = 0, Start[8], Length[8];
    for (size_t k = 0; k < End;)
    {
        const size_t n = WordLength(pName + k);
        if (n > 0)
        {
            if (Words == 8) return false;
            Start[Words] = k;
            Length[Words++] = n;
        }
        k += n + 1;
    }
    size_t LastEnd = Words > 0 ? Start[Words - 1] + Length[Words - 1] : 0;
    if (Words > 2 && ONE_OF(pName + Start[Words - 1], Length[Words - 1], kSuffixes))
    {
        --Words;
        LastEnd = Start[Words - 1] + Length[Words - 1];
        if (LastEnd > 0 && pName[LastEnd - 1] == ',') --LastEnd;        // "Harry Connick, Jr."
    }
    if (Words < 2 || memchr(pName, ',', LastEnd) != NULL) return false;     // ("Swift, Taylor" is right already)
    size_t Last = Words - 1;
    while (Last > 1)
    {
        bool Part = false;
        for (size_t k = 0; k < sizeof(kParts) / sizeof(kParts[0]); ++k)
            Part = Part || (strlen(kParts[k]) == Length[Last - 1] && strncmp(pName + Start[Last - 1], kParts[k], Length[Last - 1]) == 0);
        if (!Part) break;
        --Last;
    }
    size_t FirstEnd = Start[Last];
    while (FirstEnd > 0 && pName[FirstEnd - 1] == ' ') --FirstEnd;
    snprintf(pOut, OutSize, "%.*s, %.*s%s", (int)(LastEnd - Start[Last]), pName + Start[Last], (int)FirstEnd, pName, pName + LastEnd);
    return true;
}

static bool IsFirstName(const char *p, size_t n)
{
    char Word[24];
    if (n < 2 || n + 3 > sizeof(Word)) return false;
    Word[0] = ' ';
    for (size_t k = 0; k < n; ++k) Word[k + 1] = p[k] >= 'A' && p[k] <= 'Z' ? (char)(p[k] + 32) : p[k];
    Word[n + 1] = ' ';
    Word[n + 2] = '\0';
    return strstr(kFirstNames, Word) != NULL;
}

// "J." or "B.B."
static bool IsInitials(const char *p, size_t n)
{
    if (n < 2 || n % 2 != 0) return false;
    for (size_t k = 0; k < n; k += 2)
        if (!((p[k] >= 'A' && p[k] <= 'Z') || (p[k] >= 'a' && p[k] <= 'z')) || p[k + 1] != '.') return false;
    return true;
}

// Looks like a first and last name.
static bool LooksLikePerson(const char *pName)
{
    const size_t End = NameEnd(pName, true);
    size_t Words = 0;
    for (size_t k = 0; k < End;)
    {
        const char *p = pName + k;
        const size_t n = WordLength(p);
        k += n + 1;
        if (n == 0) continue;
        if (Words == 0)
        {
            if (!IsFirstName(p, n) && !IsInitials(p, n)) return false;
            ++Words;
            continue;
        }
        if (ONE_OF(p, n, kSuffixes) || ONE_OF(p, n, kSmallParts)) continue;     // ("Ludwig van Beethoven")
        if (ONE_OF(p, n, kJoiners) || ONE_OF(p, n, kBandWords)) return false;
        for (size_t c = 0; c < n; ++c)
            if ((p[c] >= '0' && p[c] <= '9') || (strchr("&+/!?;:@#$()[]", p[c]) != NULL) ||
                (p[c] == ',' && !(c + 1 == n && k < End && ONE_OF(p + n + 1, WordLength(p + n + 1), kSuffixes)))) return false;
        ++Words;
    }
    return Words == 2 || Words == 3;
}

void ArtistSort_Guess(const char *pName, char *pOut, size_t OutSize)
{
    for (size_t k = 0; k < sizeof(kKnownArtists) / sizeof(kKnownArtists[0]); ++k)
    {
        if (strcasecmp(kKnownArtists[k].pName, pName) != 0) continue;
        if (kKnownArtists[k].pOrder != NULL) snprintf(pOut, OutSize, "%s", kKnownArtists[k].pOrder);
        else if (!kKnownArtists[k].Person || !ArtistSort_LastFirst(pName, pOut, OutSize)) snprintf(pOut, OutSize, "%s", pName);
        return;
    }
    if (!LooksLikePerson(pName) || !ArtistSort_LastFirst(pName, pOut, OutSize)) snprintf(pOut, OutSize, "%s", pName);
}

bool ArtistSort_ParseLine(char *pLine, const char **ppName, bool *pPerson)
{
    if (strncmp(pLine, "\xEF\xBB\xBF", 3) == 0) pLine += 3;      // (Notepad's mark)
    while (*pLine == ' ' || *pLine == '\t') ++pLine;
    if (strncasecmp(pLine, "person:", 7) == 0) { *pPerson = true; pLine += 7; }
    else if (strncasecmp(pLine, "band:", 5) == 0) { *pPerson = false; pLine += 5; }
    else return false;
    while (*pLine == ' ' || *pLine == '\t') ++pLine;
    size_t n = strlen(pLine);
    while (n > 0 && strchr(" \t\r\n", pLine[n - 1]) != NULL) pLine[--n] = '\0';
    *ppName = pLine;
    return n > 0;
}

uint32_t ArtistSort_Version(void)
{
    uint32_t h = 2166136261u ^ kRules;
    for (const char *p = kFirstNames; *p != '\0'; ++p) h = (h ^ (uint8_t)*p) * 16777619u;
    for (size_t k = 0; k < sizeof(kKnownArtists) / sizeof(kKnownArtists[0]); ++k)
    {
        for (const char *p = kKnownArtists[k].pName; *p != '\0'; ++p) h = (h ^ (uint8_t)*p) * 16777619u;
        for (const char *p = kKnownArtists[k].pOrder; p != NULL && *p != '\0'; ++p) h = (h ^ (uint8_t)*p) * 16777619u;
        h = (h ^ kKnownArtists[k].Person) * 16777619u;
    }
    return h;
}
