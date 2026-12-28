#include "id3.h"

#include "legacy_cjk_tables.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

enum {
    kMaxFrameText = 512,        // bytes of a text frame looked at (longer ones are cut)
};

// ---------------------------------------------------------------------------
// UTF-8 output
// ---------------------------------------------------------------------------
typedef struct {
    char *p;
    size_t Size;
    size_t n;
} Out_t;

static void Put(Out_t *o, uint32_t Cp)
{
    char b[4];
    size_t k;
    if (Cp == 0) return;
    if (Cp < 0x20 || Cp == 0x7F || (Cp >= 0xD800 && Cp < 0xE000) || Cp > 0x10FFFF) Cp = Cp < 0x20 ? ' ' : 0xFFFD;
    if (Cp < 0x80) { b[0] = (char)Cp; k = 1; }
    else if (Cp < 0x800) { b[0] = (char)(0xC0 | (Cp >> 6)); b[1] = (char)(0x80 | (Cp & 0x3F)); k = 2; }
    else if (Cp < 0x10000)
    {
        b[0] = (char)(0xE0 | (Cp >> 12)); b[1] = (char)(0x80 | ((Cp >> 6) & 0x3F));
        b[2] = (char)(0x80 | (Cp & 0x3F)); k = 3;
    }
    else
    {
        b[0] = (char)(0xF0 | (Cp >> 18)); b[1] = (char)(0x80 | ((Cp >> 12) & 0x3F));
        b[2] = (char)(0x80 | ((Cp >> 6) & 0x3F)); b[3] = (char)(0x80 | (Cp & 0x3F)); k = 4;
    }
    if (o->n + k + 1 > o->Size) { o->Size = o->n + 1; return; }    // full: stop on a boundary
    memcpy(o->p + o->n, b, k);
    o->n += k;
}

static void Finish(Out_t *o)
{
    // Trim spaces at both ends.
    size_t Start = 0;
    while (Start < o->n && o->p[Start] == ' ') ++Start;
    while (o->n > Start && o->p[o->n - 1] == ' ') --o->n;
    if (Start > 0) memmove(o->p, o->p + Start, o->n - Start);
    o->n -= Start;
    o->p[o->n] = '\0';
}

// Length of a valid UTF-8 sequence at p (n bytes left), 0 if invalid.
static size_t Utf8Length(const uint8_t *p, size_t n, uint32_t *pCp)
{
    const uint8_t c = p[0];
    size_t k;
    uint32_t Cp;
    if (c < 0x80) { *pCp = c; return 1; }
    if (c >= 0xC2 && c <= 0xDF) { k = 2; Cp = c & 0x1F; }
    else if (c >= 0xE0 && c <= 0xEF) { k = 3; Cp = c & 0x0F; }
    else if (c >= 0xF0 && c <= 0xF4) { k = 4; Cp = c & 0x07; }
    else return 0;
    if (n < k) return 0;
    for (size_t i = 1; i < k; ++i)
    {
        if ((p[i] & 0xC0) != 0x80) return 0;
        Cp = (Cp << 6) | (p[i] & 0x3F);
    }
    if ((k == 3 && Cp < 0x800) || (k == 4 && (Cp < 0x10000 || Cp > 0x10FFFF)) ||
        (Cp >= 0xD800 && Cp < 0xE000)) return 0;
    *pCp = Cp;
    return k;
}

void Id3_CopyUtf8(char *pOut, size_t OutSize, const char *pIn)
{
    if (pOut == NULL || OutSize == 0) return;
    Out_t o = {pOut, OutSize, 0};
    const uint8_t *p = (const uint8_t *)(pIn != NULL ? pIn : "");
    size_t n = strlen((const char *)p);
    while (n > 0 && o.n + 1 < o.Size)
    {
        uint32_t Cp;
        size_t k = Utf8Length(p, n, &Cp);
        if (k == 0) { Cp = 0xFFFD; k = 1; }
        Put(&o, Cp);
        p += k;
        n -= k;
    }
    o.p[o.n] = '\0';
}

// ---------------------------------------------------------------------------
// 8-bit encodings
// ---------------------------------------------------------------------------
static const uint16_t kCp1252High[32] = {
    0x20AC, 0xFFFD, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0xFFFD, 0x017D, 0xFFFD,
    0xFFFD, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0xFFFD, 0x017E, 0x0178,
};

static int SjisLead(uint8_t b)
{
    if (b >= 0x81 && b <= 0x9F) return b - 0x81;
    if (b >= 0xE0 && b <= 0xFC) return 31 + (b - 0xE0);
    return -1;
}

static int SjisTrail(uint8_t b)
{
    if (b >= 0x40 && b <= 0x7E) return b - 0x40;
    if (b >= 0x80 && b <= 0xFC) return 63 + (b - 0x80);
    return -1;
}

static uint32_t SjisPair(uint8_t l, uint8_t t)
{
    const int L = SjisLead(l), T = SjisTrail(t);
    return (L < 0 || T < 0) ? 0 : kSjisTable[L][T];
}

static int KrTrail(uint8_t b)
{
    if (b >= 0x41 && b <= 0x5A) return b - 0x41;
    if (b >= 0x61 && b <= 0x7A) return 26 + (b - 0x61);
    if (b >= 0x81 && b <= 0xFE) return 52 + (b - 0x81);
    return -1;
}

static uint32_t KrPair(uint8_t l, uint8_t t)
{
    if (l < 0x81 || l > 0xFE) return 0;
    const int T = KrTrail(t);
    return T < 0 ? 0 : kCp949Table[l - 0x81][T];
}

typedef enum { kEnc_Ascii, kEnc_Utf8, kEnc_Sjis, kEnc_Cp949, kEnc_Cp1252 } Enc_t;

static Enc_t Detect(const uint8_t *p, size_t n)
{
    bool High = false, Utf8 = true;
    for (size_t i = 0; i < n;)
    {
        uint32_t Cp;
        const size_t k = Utf8Length(p + i, n - i, &Cp);
        if (p[i] >= 0x80) High = true;
        if (k == 0) { Utf8 = false; break; }
        i += k;
    }
    if (!High) return kEnc_Ascii;
    if (Utf8) return kEnc_Utf8;

    // Shift-JIS: every high byte decodes, and it looks Japanese: some kana,
    // or kanji next to each other ("Don't" with a Windows-1252 apostrophe
    // also decodes as one lone kanji).
    {
        bool Valid = true;
        size_t Kana = 0, Kanji = 0, Adjacent = 0;
        bool PrevPair = false;
        for (size_t i = 0; i < n && Valid;)
        {
            const uint8_t b = p[i];
            if (b < 0x80) { ++i; PrevPair = false; continue; }
            if (b >= 0xA1 && b <= 0xDF) { ++i; PrevPair = false; continue; }   // half-width katakana
            if (i + 1 >= n) { Valid = false; break; }
            const uint32_t Cp = SjisPair(b, p[i + 1]);
            if (Cp == 0) { Valid = false; break; }
            if ((Cp >= 0x3040 && Cp <= 0x30FF)) ++Kana;
            else if (b >= 0x88 && b <= 0x9F) ++Kanji;
            if (PrevPair) ++Adjacent;
            PrevPair = true;
            i += 2;
        }
        if (Valid && (Kana > 0 || (Kanji >= 2 && Adjacent > 0))) return kEnc_Sjis;
    }

    // EUC-KR / CP949: every high byte pairs up, with at least one Hangul syllable.
    {
        bool Valid = true;
        size_t Hangul = 0;
        for (size_t i = 0; i < n && Valid;)
        {
            const uint8_t b = p[i];
            if (b < 0x80) { ++i; continue; }
            if (i + 1 >= n) { Valid = false; break; }
            const uint32_t Cp = KrPair(b, p[i + 1]);
            if (Cp == 0) { Valid = false; break; }
            // Only EUC-KR's own syllables count: UHC's extra ones take ASCII
            // letters as second bytes, like "'t" in Windows-1252.
            if (b >= 0xB0 && b <= 0xC8 && p[i + 1] >= 0xA1) ++Hangul;
            i += 2;
        }
        if (Valid && Hangul > 0) return kEnc_Cp949;
    }
    return kEnc_Cp1252;
}

static void Decode8(Out_t *o, const uint8_t *p, size_t n)
{
    const Enc_t Enc = Detect(p, n);
    for (size_t i = 0; i < n;)
    {
        const uint8_t b = p[i];
        uint32_t Cp = b;
        size_t k = 1;
        switch (Enc)
        {
            case kEnc_Ascii:
                break;
            case kEnc_Utf8:
                k = Utf8Length(p + i, n - i, &Cp);
                if (k == 0) { Cp = 0xFFFD; k = 1; }
                break;
            case kEnc_Sjis:
                if (b >= 0xA1 && b <= 0xDF) Cp = 0xFF61 + (b - 0xA1);
                else if (b >= 0x80 && i + 1 < n) { Cp = SjisPair(b, p[i + 1]); k = 2; }
                break;
            case kEnc_Cp949:
                if (b >= 0x80 && i + 1 < n) { Cp = KrPair(b, p[i + 1]); k = 2; }
                break;
            case kEnc_Cp1252:
                if (b >= 0x80 && b < 0xA0) Cp = kCp1252High[b - 0x80];
                break;
        }
        Put(o, Cp != 0 ? Cp : 0xFFFD);
        i += k;
    }
}

size_t Id3_LegacyToUtf8(const uint8_t *pIn, size_t Length, char *pOut, size_t OutSize)
{
    if (pOut == NULL || OutSize == 0) return 0;
    Out_t o = {pOut, OutSize, 0};
    Decode8(&o, pIn, Length);
    Finish(&o);
    return o.n;
}

// ---------------------------------------------------------------------------
// ID3v2 text frames
// ---------------------------------------------------------------------------
static void DecodeUtf16(Out_t *o, const uint8_t *p, size_t n, bool BigEndian)
{
    for (size_t i = 0; i + 1 < n; i += 2)
    {
        uint32_t u = BigEndian ? (uint32_t)(p[i] << 8 | p[i + 1]) : (uint32_t)(p[i + 1] << 8 | p[i]);
        if (u == 0) break;      // end of the first string
        if (u >= 0xD800 && u < 0xDC00 && i + 3 < n)
        {
            const uint32_t v = BigEndian ? (uint32_t)(p[i + 2] << 8 | p[i + 3]) : (uint32_t)(p[i + 3] << 8 | p[i + 2]);
            if (v >= 0xDC00 && v < 0xE000)
            {
                u = 0x10000 + ((u - 0xD800) << 10) + (v - 0xDC00);
                i += 2;
            }
        }
        Put(o, u);
    }
}

// A text frame's content (encoding byte first) to UTF-8: its first string.
static void DecodeText(const uint8_t *p, size_t n, char *pOut, size_t OutSize)
{
    Out_t o = {pOut, OutSize, 0};
    pOut[0] = '\0';
    if (n < 1) return;
    const uint8_t Enc = p[0];
    ++p;
    --n;
    if (Enc == 1 || Enc == 2)
    {
        bool Big = Enc == 2;
        if (n >= 2 && p[0] == 0xFF && p[1] == 0xFE) { Big = false; p += 2; n -= 2; }
        else if (n >= 2 && p[0] == 0xFE && p[1] == 0xFF) { Big = true; p += 2; n -= 2; }
        DecodeUtf16(&o, p, n, Big);
    }
    else
    {
        const uint8_t *pEnd = memchr(p, 0, n);
        if (pEnd != NULL) n = (size_t)(pEnd - p);
        // Encoding 3 is UTF-8; 0 is Latin-1 in theory and often something else.
        Decode8(&o, p, n);
    }
    Finish(&o);
}

// TXXX / COMM: encoding, [COMM: 3-byte language,] description, 0, value.
// Both strings to UTF-8.
static void DecodeDescribed(const uint8_t *p, size_t n, bool Language, char *pDesc, size_t DescSize,
                            char *pValue, size_t ValueSize)
{
    pDesc[0] = pValue[0] = '\0';
    if (n < 1) return;
    const uint8_t Enc = p[0];
    size_t Start = 1 + (Language ? 3 : 0);
    if (n <= Start) return;
    const bool Wide = Enc == 1 || Enc == 2;
    size_t End = Start;                         // end of the description
    if (Wide) { while (End + 1 < n && (p[End] | p[End + 1]) != 0) End += 2; }
    else { while (End < n && p[End] != 0) ++End; }
    const size_t ValueAt = End + (Wide ? 2 : 1);
    uint8_t Tmp[100];                           // enough for the first numbers (small stack)
    size_t k = End - Start < sizeof(Tmp) - 1 ? End - Start : sizeof(Tmp) - 1;
    Tmp[0] = Enc; memcpy(Tmp + 1, p + Start, k);
    DecodeText(Tmp, k + 1, pDesc, DescSize);
    if (ValueAt < n)
    {
        k = n - ValueAt < sizeof(Tmp) - 1 ? n - ValueAt : sizeof(Tmp) - 1;
        Tmp[0] = Enc; memcpy(Tmp + 1, p + ValueAt, k);
        DecodeText(Tmp, k + 1, pValue, ValueSize);
    }
}

// iTunes Sound Check: ten hex numbers; the first two are each channel's
// level in 1/1000 W (more is louder). (strtoul, not sscanf: this also runs
// on the menu task, whose stack is small.)
static bool ParseItunNorm(const char *pValue, int16_t *pCentiDb)
{
    char *pEnd = NULL;
    const unsigned long Left = strtoul(pValue, &pEnd, 16);
    if (pEnd == pValue) return false;
    const char *pNext = pEnd;
    const unsigned long Right = strtoul(pNext, &pEnd, 16);
    if (pEnd == pNext) return false;
    const unsigned long Max = Left > Right ? Left : Right;
    if (Max == 0) return false;
    double Db = -10.0 * log10((double)Max / 1000.0);
    if (Db > 20.0) Db = 20.0;
    if (Db < -20.0) Db = -20.0;
    *pCentiDb = (int16_t)lrint(Db * 100.0);
    return true;
}

// "-7.25 dB" -> -725 (no strtod: small stack).
static bool ParseReplayGain(const char *p, int16_t *pCentiDb)
{
    while (*p == ' ') ++p;
    const bool Negative = *p == '-';
    if (*p == '-' || *p == '+') ++p;
    long Whole = 0, Frac = 0;
    int FracDigits = 0;
    bool Any = false;
    while (*p >= '0' && *p <= '9' && Whole < 100) { Whole = Whole * 10 + (*p++ - '0'); Any = true; }
    if (*p == '.' || *p == ',')
    {
        ++p;
        while (*p >= '0' && *p <= '9')
        {
            if (FracDigits < 3) { Frac = Frac * 10 + (*p - '0'); ++FracDigits; }
            ++p;
            Any = true;
        }
    }
    if (!Any || Whole > 30) return false;
    while (FracDigits < 3) { Frac *= 10; ++FracDigits; }       // thousandths
    long Centi = Whole * 100 + (Frac + 5) / 10;
    *pCentiDb = (int16_t)(Negative ? -Centi : Centi);
    return true;
}

static uint16_t LeadingNumber(const char *p)
{
    while (*p == ' ') ++p;
    unsigned v = 0;
    bool Any = false;
    while (*p >= '0' && *p <= '9' && v < 10000) { v = v * 10 + (unsigned)(*p++ - '0'); Any = true; }
    return Any ? (uint16_t)v : 0;
}

static uint32_t Syncsafe(const uint8_t *b)
{
    return ((uint32_t)(b[0] & 0x7F) << 21) | ((uint32_t)(b[1] & 0x7F) << 14) |
           ((uint32_t)(b[2] & 0x7F) << 7) | (b[3] & 0x7F);
}

static uint32_t Be32(const uint8_t *b)
{
    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
}

// Undoes "unsynchronisation": a 0x00 inserted after every 0xFF.
static size_t Resync(uint8_t *p, size_t n)
{
    size_t w = 0;
    for (size_t r = 0; r < n; ++r)
    {
        p[w++] = p[r];
        if (p[r] == 0xFF && r + 1 < n && p[r + 1] == 0x00) ++r;
    }
    return w;
}

// The 80 genres of ID3v1, which newer tags may name by number too.
static const char kGenres[] =
    "Blues\0Classic Rock\0Country\0Dance\0Disco\0Funk\0Grunge\0Hip-Hop\0"
    "Jazz\0Metal\0New Age\0Oldies\0Other\0Pop\0R&B\0Rap\0"
    "Reggae\0Rock\0Techno\0Industrial\0Alternative\0Ska\0Death Metal\0Pranks\0"
    "Soundtrack\0Euro-Techno\0Ambient\0Trip-Hop\0Vocal\0Jazz+Funk\0Fusion\0Trance\0"
    "Classical\0Instrumental\0Acid\0House\0Game\0Sound Clip\0Gospel\0Noise\0"
    "Alternative Rock\0Bass\0Soul\0Punk\0Space\0Meditative\0Instrumental Pop\0Instrumental Rock\0"
    "Ethnic\0Gothic\0Darkwave\0Techno-Industrial\0Electronic\0Pop-Folk\0Eurodance\0Dream\0"
    "Southern Rock\0Comedy\0Cult\0Gangsta\0Top 40\0Christian Rap\0Pop/Funk\0Jungle\0"
    "Native American\0Cabaret\0New Wave\0Psychedelic\0Rave\0Showtunes\0Trailer\0Lo-Fi\0"
    "Tribal\0Acid Punk\0Acid Jazz\0Polka\0Retro\0Musical\0Rock & Roll\0Hard Rock\0";

static bool GenreName(unsigned Number, char *pOut, size_t OutSize)
{
    const char *p = kGenres;
    for (; *p != '\0'; p += strlen(p) + 1)
    {
        if (Number-- != 0) continue;
        Id3_CopyUtf8(pOut, OutSize, p);
        return true;
    }
    return false;
}

// "Rock", "17", "(17)" and "(17)Hard Rock" (the text after a number is the
// more exact one; "((" is a real bracket).
static void ParseGenre(const char *p, char *pOut, size_t OutSize)
{
    unsigned Number = 0;
    bool HaveNumber = false;
    pOut[0] = '\0';
    while (p[0] == '(' && p[1] >= '0' && p[1] <= '9')
    {
        char *pEnd;
        const unsigned long v = strtoul(p + 1, &pEnd, 10);
        if (*pEnd != ')') break;
        if (!HaveNumber) Number = v < 1000 ? (unsigned)v : 999;
        HaveNumber = true;
        p = pEnd + 1;
    }
    while (*p == ' ') ++p;
    if (p[0] == '(' && p[1] == '(') ++p;
    if (*p == '\0')
    {
        if (HaveNumber) (void)GenreName(Number, pOut, OutSize);
        return;
    }
    char *pEnd;
    const unsigned long v = strtoul(p, &pEnd, 10);
    if (*p >= '0' && *p <= '9' && *pEnd == '\0' && v < 1000 && GenreName((unsigned)v, pOut, OutSize)) return;
    Id3_CopyUtf8(pOut, OutSize, p);
}

// The year in a date: the first four digits in a row (2014, 2014-09-09,
// 2014-09-09T07:00:00Z, 09/09/2014).
static uint16_t FindYear(const char *p)
{
    unsigned Value = 0, Digits = 0;
    for (;; ++p)
    {
        if (*p >= '0' && *p <= '9')
        {
            Value = Value * 10 + (unsigned)(*p - '0');
            if (++Digits == 4) return Value >= 1000 ? (uint16_t)Value : 0;
            continue;
        }
        if (*p == '\0') return 0;
        Value = Digits = 0;
    }
}

typedef enum { kField_None, kField_Title, kField_Artist, kField_AlbumArtist, kField_Album, kField_Track, kField_Disc,
               kField_Year, kField_ReleaseDate, kField_Genre, kField_ArtistSort, kField_AlbumArtistSort,
               kField_UserText, kField_Comment } Field_t;

static Field_t FieldOf(const char *pId, int Version)
{
    if (Version == 2)
    {
        if (!memcmp(pId, "TT2", 3)) return kField_Title;
        if (!memcmp(pId, "TP1", 3)) return kField_Artist;
        if (!memcmp(pId, "TP2", 3)) return kField_AlbumArtist;
        if (!memcmp(pId, "TAL", 3)) return kField_Album;
        if (!memcmp(pId, "TRK", 3)) return kField_Track;
        if (!memcmp(pId, "TPA", 3)) return kField_Disc;
        if (!memcmp(pId, "TYE", 3)) return kField_Year;
        if (!memcmp(pId, "TCO", 3)) return kField_Genre;
        if (!memcmp(pId, "TSP", 3)) return kField_ArtistSort;
        if (!memcmp(pId, "TS2", 3)) return kField_AlbumArtistSort;
        if (!memcmp(pId, "TXX", 3)) return kField_UserText;
        if (!memcmp(pId, "COM", 3)) return kField_Comment;
        return kField_None;
    }
    if (!memcmp(pId, "TIT2", 4)) return kField_Title;
    if (!memcmp(pId, "TPE1", 4)) return kField_Artist;
    if (!memcmp(pId, "TPE2", 4)) return kField_AlbumArtist;
    if (!memcmp(pId, "TALB", 4)) return kField_Album;
    if (!memcmp(pId, "TRCK", 4)) return kField_Track;
    if (!memcmp(pId, "TPOS", 4)) return kField_Disc;
    if (!memcmp(pId, "TYER", 4) || !memcmp(pId, "TDRC", 4)) return kField_Year;
    if (!memcmp(pId, "TDRL", 4)) return kField_ReleaseDate;
    if (!memcmp(pId, "TCON", 4)) return kField_Genre;
    if (!memcmp(pId, "TSOP", 4)) return kField_ArtistSort;
    if (!memcmp(pId, "TSO2", 4)) return kField_AlbumArtistSort;
    if (!memcmp(pId, "TXXX", 4)) return kField_UserText;
    if (!memcmp(pId, "COMM", 4)) return kField_Comment;
    return kField_None;
}

static bool ValidId(const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; ++i)
        if (!((p[i] >= 'A' && p[i] <= 'Z') || (p[i] >= '0' && p[i] <= '9'))) return false;
    return true;
}

// The tag's bytes. ID3v2.3 (and 2.2) can "unsynchronise" the whole tag
// (frame sizes count the bytes before that), so then every read undoes it.
typedef struct {
    FILE *pFile;
    bool Unsync;
    bool LastFF;
    uint32_t Raw;           // bytes of the file consumed after the header
} Reader_t;

static bool ReadBytes(Reader_t *r, uint8_t *p, size_t n)
{
    if (!r->Unsync)
    {
        if (fread(p, 1, n, r->pFile) != n) return false;
        r->Raw += (uint32_t)n;
        return true;
    }
    for (size_t k = 0; k < n;)
    {
        const int c = fgetc(r->pFile);
        if (c == EOF) return false;
        ++r->Raw;
        if (r->LastFF && c == 0x00) { r->LastFF = false; continue; }
        r->LastFF = c == 0xFF;
        p[k++] = (uint8_t)c;
    }
    return true;
}

static bool SkipBytes(Reader_t *r, uint32_t n)
{
    if (!r->Unsync)
    {
        if (fseek(r->pFile, (long)n, SEEK_CUR) != 0) return false;
        r->Raw += n;
        return true;
    }
    uint8_t b[64];
    while (n > 0)
    {
        const size_t k = n < sizeof(b) ? n : sizeof(b);
        if (!ReadBytes(r, b, k)) return false;
        n -= (uint32_t)k;
    }
    return true;
}

// Reads an ID3v2 tag at the file's start. *pAudio: where the audio starts.
static bool ReadV2(FILE *pFile, Id3Tags_t *pTags, long *pAudio)
{
    uint8_t h[10];
    *pAudio = 0;
    if (fseek(pFile, 0, SEEK_SET) != 0 || fread(h, 1, 10, pFile) != 10) return false;
    if (memcmp(h, "ID3", 3) != 0 || h[3] < 2 || h[3] > 4 || ((h[6] | h[7] | h[8] | h[9]) & 0x80)) return false;
    const int Version = h[3];
    const uint8_t Flags = h[5];
    const uint32_t TagSize = Syncsafe(&h[6]);
    *pAudio = 10 + (long)TagSize + ((Version == 4 && (Flags & 0x10)) ? 10 : 0);
    Reader_t r = {pFile, (Flags & 0x80) != 0 && Version < 4, false, 0};

    if ((Flags & 0x40) && Version >= 3)
    {
        uint8_t e[4];
        if (!ReadBytes(&r, e, 4)) return false;
        const uint32_t Rest = Version == 3 ? Be32(e) : (Syncsafe(e) >= 4 ? Syncsafe(e) - 4 : 0);
        if (Rest > TagSize || !SkipBytes(&r, Rest)) return false;
    }

    uint8_t *pBuf = malloc(kMaxFrameText);
    if (pBuf == NULL) return false;
    bool Any = false;
    bool HaveReplayGain = false;
    const size_t HeaderSize = Version == 2 ? 6 : 10;
    while (r.Raw + HeaderSize <= TagSize)
    {
        uint8_t f[10];
        if (!ReadBytes(&r, f, HeaderSize)) break;
        if (f[0] == 0) break;                                   // padding
        if (!ValidId(f, Version == 2 ? 3 : 4)) break;
        uint32_t Size;
        uint16_t FFlags = 0;
        if (Version == 2) Size = ((uint32_t)f[3] << 16) | ((uint32_t)f[4] << 8) | f[5];
        else
        {
            // 2.4 sizes are syncsafe, but some writers (old iTunes) use plain ones.
            Size = (Version == 4 && !((f[4] | f[5] | f[6] | f[7]) & 0x80)) ? Syncsafe(&f[4]) : Be32(&f[4]);
            FFlags = (uint16_t)(f[8] << 8 | f[9]);
        }
        if (Size > TagSize) break;
        const Field_t Field = FieldOf((const char *)f, Version);
        bool Skip = Field == kField_None;
        size_t Prefix = 0;
        bool Unsync = false;                                    // per frame (2.4)
        if (Version == 3)
        {
            if (FFlags & 0x00C0) Skip = true;                   // compressed / encrypted
            if (FFlags & 0x0020) Prefix = 1;                    // group id
        }
        else if (Version == 4)
        {
            if (FFlags & 0x000C) Skip = true;
            if (FFlags & 0x0040) Prefix += 1;
            if (FFlags & 0x0001) Prefix += 4;                   // data length
            if ((FFlags & 0x0002) || (Flags & 0x80)) Unsync = true;
        }
        if (!Skip && Size > Prefix)
        {
            size_t n = Size < kMaxFrameText ? Size : kMaxFrameText;
            if (!ReadBytes(&r, pBuf, n)) break;
            if (n < Size && !SkipBytes(&r, (uint32_t)(Size - n))) break;
            if (Unsync) n = Resync(pBuf, n);
            const uint8_t *pText = pBuf + Prefix;
            n = n > Prefix ? n - Prefix : 0;
            char Text[96];
            switch (Field)
            {
                case kField_Title: DecodeText(pText, n, pTags->Title, sizeof(pTags->Title)); break;
                case kField_Artist: DecodeText(pText, n, pTags->Artist, sizeof(pTags->Artist)); break;
                case kField_AlbumArtist: DecodeText(pText, n, pTags->AlbumArtist, sizeof(pTags->AlbumArtist)); break;
                case kField_Album: DecodeText(pText, n, pTags->Album, sizeof(pTags->Album)); break;
                case kField_ArtistSort: DecodeText(pText, n, pTags->ArtistSort, sizeof(pTags->ArtistSort)); break;
                case kField_AlbumArtistSort: DecodeText(pText, n, pTags->AlbumArtistSort, sizeof(pTags->AlbumArtistSort)); break;
                case kField_Track: DecodeText(pText, n, Text, sizeof(Text)); pTags->Track = LeadingNumber(Text); break;
                case kField_Disc: DecodeText(pText, n, Text, sizeof(Text)); pTags->Disc = LeadingNumber(Text); break;
                case kField_Year:
                case kField_ReleaseDate:
                {
                    DecodeText(pText, n, Text, sizeof(Text));
                    const uint16_t Year = FindYear(Text);
                    if (Year != 0 && (Field == kField_Year || pTags->Year == 0)) pTags->Year = Year;
                    break;
                }
                case kField_Genre: DecodeText(pText, n, Text, sizeof(Text)); ParseGenre(Text, pTags->Genre, sizeof(pTags->Genre)); break;
                case kField_UserText:
                case kField_Comment:
                {
                    char Desc[32], Value[96];
                    DecodeDescribed(pText, n, Field == kField_Comment, Desc, sizeof(Desc), Value, sizeof(Value));
                    int16_t Gain;
                    if (Field == kField_UserText && strcasecmp(Desc, "REPLAYGAIN_TRACK_GAIN") == 0 &&
                        ParseReplayGain(Value, &Gain))
                    {
                        pTags->GainCentiDb = Gain;
                        pTags->HasGain = true;
                        pTags->GainIsReplayGain = true;
                        HaveReplayGain = true;
                    }
                    else if (Field == kField_Comment && strcmp(Desc, "iTunNORM") == 0 && !HaveReplayGain &&
                             ParseItunNorm(Value, &Gain))
                    {
                        pTags->GainCentiDb = Gain;
                        pTags->HasGain = true;
                    }
                    break;
                }
                default: break;
            }
            Any = true;
        }
        else if (!SkipBytes(&r, Size)) break;
    }
    free(pBuf);
    return Any;
}

// ID3v1 (128 bytes at the end): fills fields still empty.
static bool ReadV1(FILE *pFile, Id3Tags_t *pTags)
{
    uint8_t t[128];
    if (fseek(pFile, -128, SEEK_END) != 0 || fread(t, 1, 128, pFile) != 128 || memcmp(t, "TAG", 3) != 0) return false;
    struct { const uint8_t *p; char *pOut; size_t Size; } Fields[] = {
        {t + 3, pTags->Title, sizeof(pTags->Title)},
        {t + 33, pTags->Artist, sizeof(pTags->Artist)},
        {t + 63, pTags->Album, sizeof(pTags->Album)},
    };
    bool Any = false;
    for (size_t k = 0; k < sizeof(Fields) / sizeof(Fields[0]); ++k)
    {
        if (Fields[k].pOut[0] != '\0') continue;
        size_t n = 30;
        while (n > 0 && (Fields[k].p[n - 1] == 0 || Fields[k].p[n - 1] == ' ')) --n;
        const uint8_t *pEnd = memchr(Fields[k].p, 0, n);
        if (pEnd != NULL) n = (size_t)(pEnd - Fields[k].p);
        if (n == 0) continue;
        Id3_LegacyToUtf8(Fields[k].p, n, Fields[k].pOut, Fields[k].Size);
        Any = Any || Fields[k].pOut[0] != '\0';
    }
    if (pTags->Track == 0 && t[125] == 0 && t[126] != 0)        // ID3v1.1
    {
        pTags->Track = t[126];
        Any = true;
    }
    if (pTags->Year == 0)
    {
        char Text[5] = {0};
        memcpy(Text, t + 93, 4);
        pTags->Year = FindYear(Text);
    }
    if (pTags->Genre[0] == '\0') (void)GenreName(t[127], pTags->Genre, sizeof(pTags->Genre));
    return Any;
}

bool Id3_Read(FILE *pFile, Id3Tags_t *pTags, bool ReadV1Tag)
{
    memset(pTags, 0, sizeof(*pTags));
    if (pFile == NULL) return false;
    long Audio = 0;
    bool Any = ReadV2(pFile, pTags, &Audio);
    if (pTags->Artist[0] == '\0' && pTags->AlbumArtist[0] != '\0')
        Id3_CopyUtf8(pTags->Artist, sizeof(pTags->Artist), pTags->AlbumArtist);
    if (ReadV1Tag && (pTags->Title[0] == '\0' || pTags->Artist[0] == '\0' || pTags->Album[0] == '\0'))
    {
        Any = ReadV1(pFile, pTags) || Any;
    }
    if (fseek(pFile, Audio, SEEK_SET) != 0) (void)fseek(pFile, 0, SEEK_SET);
    return Any;
}

bool Id3_ReadPath(const char *pPath, Id3Tags_t *pTags, bool ReadV1Tag)
{
    memset(pTags, 0, sizeof(*pTags));
    FILE *pFile = fopen(pPath, "rb");
    if (pFile == NULL) return false;
    const bool Any = Id3_Read(pFile, pTags, ReadV1Tag);
    fclose(pFile);
    return Any;
}
