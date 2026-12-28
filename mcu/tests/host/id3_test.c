// MP3 tags: ID3v2 versions and text encodings, ID3v1, and old Shift-JIS /
// EUC-KR / Windows-1252 tags labelled Latin-1.
#include "id3.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned char Buf[16384];
static size_t Len;

static void Add(const void *p, size_t n) { memcpy(Buf + Len, p, n); Len += n; }
static void AddByte(unsigned b) { Buf[Len++] = (unsigned char)b; }
static void Be32(size_t at, unsigned v) { Buf[at] = v >> 24; Buf[at + 1] = v >> 16; Buf[at + 2] = v >> 8; Buf[at + 3] = v; }
static void Sync(size_t at, unsigned v) { Buf[at] = (v >> 21) & 127; Buf[at + 1] = (v >> 14) & 127; Buf[at + 2] = (v >> 7) & 127; Buf[at + 3] = v & 127; }

static size_t TagStart(int Version)
{
    Len = 0;
    Add("ID3", 3); AddByte(Version); AddByte(0); AddByte(0);
    Add("\0\0\0\0", 4);
    return 0;
}
static void TagEnd(void) { Add("\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0", 16); Sync(6, (unsigned)(Len - 10)); }
// A v2.3 / v2.4 frame: encoding byte + raw bytes.
static void Frame(int Version, const char *pId, unsigned Enc, const void *p, size_t n)
{
    Add(pId, 4);
    const size_t At = Len;
    Add("\0\0\0\0\0\0", 6);
    if (Version == 4) Sync(At, (unsigned)(n + 1)); else Be32(At, (unsigned)(n + 1));
    AddByte(Enc);
    Add(p, n);
}
static void Audio(void) { AddByte(0xFF); AddByte(0xFB); AddByte(0x90); AddByte(0x00); for (int k = 0; k < 200; ++k) AddByte(0); }
static void V1(const char *pTitle, size_t TitleLen, const char *pArtist, size_t ArtistLen, unsigned Track)
{
    unsigned char t[128] = "TAG";
    memcpy(t + 3, pTitle, TitleLen);
    memcpy(t + 33, pArtist, ArtistLen);
    if (Track) t[126] = (unsigned char)Track;
    t[127] = 0xFF;
    Add(t, 128);
}

static Id3Tags_t Read(long *pAudio)
{
    FILE *pFile = tmpfile();
    assert(pFile);
    fwrite(Buf, 1, Len, pFile);
    rewind(pFile);
    Id3Tags_t Tags;
    Id3_Read(pFile, &Tags, true);
    unsigned char Sync2[2] = {0};
    *pAudio = ftell(pFile);
    fread(Sync2, 1, 2, pFile);
    assert(Sync2[0] == 0xFF && Sync2[1] == 0xFB);     // left at the audio
    fclose(pFile);
    return Tags;
}

int main(void)
{
    long At;

    // v2.3, UTF-16 with BOM, album art first (skipped), track "3/12"
    TagStart(3);
    unsigned char Art[3000] = {0};
    Frame(3, "APIC", 0, Art, sizeof(Art));
    const unsigned char Yoru[] = {0xFF, 0xFE, 0x1C, 0x59, 0x6B, 0x30, 0xC6, 0x99, 0x51, 0x30, 0x8B, 0x30, 0, 0};  // 夜に駆ける
    Frame(3, "TIT2", 1, Yoru, sizeof(Yoru));
    Frame(3, "TRCK", 0, "3/12", 4);
    Frame(3, "TPOS", 0, "2/2", 3);
    TagEnd();
    Audio();
    Id3Tags_t t = Read(&At);
    assert(strcmp(t.Title, "夜に駆ける") == 0 && t.Track == 3 && t.Disc == 2);

    // v2.4, UTF-8, syncsafe sizes; album artist stands in for a missing artist
    TagStart(4);
    Frame(4, "TIT2", 3, "봄날", strlen("봄날"));
    Frame(4, "TPE2", 3, "방탄소년단", strlen("방탄소년단"));
    Frame(4, "TALB", 3, "YOU NEVER WALK ALONE", 20);
    TagEnd();
    Audio();
    t = Read(&At);
    assert(strcmp(t.Title, "봄날") == 0 && strcmp(t.Artist, "방탄소년단") == 0 && strcmp(t.Album, "YOU NEVER WALK ALONE") == 0);

    // Latin-1 that is really Shift-JIS (common in old Japanese rips)
    TagStart(3);
    const char Sjis[] = "\x82\xD3\x82\xED\x82\xD3\x82\xED\x8E\x9E\x8A\xD4";       // ふわふわ時間
    Frame(3, "TIT2", 0, Sjis, sizeof(Sjis) - 1);
    const char Cafe[] = "Caf\xE9 del Mar";                                          // real Latin-1
    Frame(3, "TPE1", 0, Cafe, sizeof(Cafe) - 1);
    TagEnd();
    Audio();
    t = Read(&At);
    assert(strcmp(t.Title, "ふわふわ時間") == 0 && strcmp(t.Artist, "Café del Mar") == 0);

    // ID3v1 only: EUC-KR title, Windows-1252 artist with curly apostrophes, v1.1 track
    Len = 0;
    Audio();
    const char Kr[] = "\xBB\xE7\xB6\xFB\xC7\xDF\xB3\xAA\xBA\xC1";                  // 사랑했나봐
    const char Mj[] = "Don\x92t Stop \x92Til";
    V1(Kr, sizeof(Kr) - 1, Mj, sizeof(Mj) - 1, 9);
    t = Read(&At);
    assert(At == 0);
    assert(strcmp(t.Title, "사랑했나봐") == 0 && strcmp(t.Artist, "Don’t Stop ’Til") == 0 && t.Track == 9);

    // Long titles are cut on a character boundary
    char Long[200];
    char Utf8[400] = "";
    for (int k = 0; k < 40; ++k) strcat(Utf8, "あ");
    Id3_CopyUtf8(Long, 50, Utf8);
    assert(strlen(Long) == 48);

    // Loudness tags: ReplayGain (TXXX) wins over iTunes Sound Check (COMM iTunNORM).
    {
        long At;
        TagStart(3);
        Frame(3, "TIT2", 0, "Gain", 4);
        static const char Norm[] = "engiTunNORM\0 00000FA0 00000FA0 00002000 00002000 00000000 00000000 00007FFF 00007FFF 00000000 00000000";
        Frame(3, "COMM", 0, Norm, sizeof(Norm) - 1);
        TagEnd(); Audio();
        Id3Tags_t T = Read(&At);
        assert(T.HasGain && T.GainCentiDb == -602);         // 4000/1000 W: -6.02 dB
        TagStart(4);
        Frame(4, "COMM", 0, Norm, sizeof(Norm) - 1);
        static const char Rg[] = "REPLAYGAIN_TRACK_GAIN\0-7.25 dB";
        Frame(4, "TXXX", 3, Rg, sizeof(Rg) - 1);
        TagEnd(); Audio();
        T = Read(&At);
        assert(T.HasGain && T.GainCentiDb == -725);
        // UTF-16 with BOMs, lower-case name.
        TagStart(3);
        static const unsigned char Wide[] = {0xFF,0xFE,'r',0,'e',0,'p',0,'l',0,'a',0,'y',0,'g',0,'a',0,'i',0,'n',0,'_',0,
            't',0,'r',0,'a',0,'c',0,'k',0,'_',0,'g',0,'a',0,'i',0,'n',0,0,0,0xFF,0xFE,'+',0,'2',0,'.',0,'5',0,0,0};
        Frame(3, "TXXX", 1, Wide, sizeof(Wide));
        TagEnd(); Audio();
        T = Read(&At);
        assert(T.HasGain && T.GainCentiDb == 250);
        TagStart(3);
        Frame(3, "TIT2", 0, "None", 4);
        TagEnd(); Audio();
        T = Read(&At);
        assert(!T.HasGain);
    }
    // Year: iTunes writes a full date; the recording date wins over the release's.
    {
        long At;
        static const struct { int Version; const char *pId, *pText; unsigned Year; } kYears[] = {
            {3, "TYER", "1969", 1969}, {4, "TDRC", "2014-09-09T07:00:00Z", 2014}, {3, "TYER", "2014-09-09T07:00:00Z", 2014},
            {4, "TDRC", "2021-11", 2021}, {3, "TYER", "09/09/2014", 2014}, {4, "TDRL", "1999", 1999},
            {3, "TYER", "", 0}, {3, "TYER", "0000", 0}, {3, "TYER", "unknown", 0}, {3, "TYER", "99", 0},
        };
        for (size_t k = 0; k < sizeof(kYears) / sizeof(kYears[0]); ++k)
        {
            TagStart(kYears[k].Version);
            Frame(kYears[k].Version, kYears[k].pId, kYears[k].Version == 4 ? 3 : 0, kYears[k].pText, strlen(kYears[k].pText));
            TagEnd(); Audio();
            assert(Read(&At).Year == kYears[k].Year);
        }
        TagStart(4); Frame(4, "TDRC", 3, "1975", 4); Frame(4, "TDRL", 3, "2015", 4); TagEnd(); Audio();
        assert(Read(&At).Year == 1975);
        TagStart(4); Frame(4, "TDRL", 3, "2015", 4); Frame(4, "TDRC", 3, "1975", 4); TagEnd(); Audio();
        assert(Read(&At).Year == 1975);

        static const struct { const char *pText, *pGenre; } kGenre[] = {
            {"Rock", "Rock"}, {"(17)", "Rock"}, {"17", "Rock"}, {"(17)Hard Rock", "Hard Rock"}, {"(4)(17)", "Disco"}, {"0", "Blues"},
            {"(79)", "Hard Rock"}, {"(255)", ""}, {"K-Pop", "K-Pop"}, {"((Live)", "(Live)"}, {"(What)", "(What)"}, {"80s", "80s"},
            {"2020", "2020"}, {"", ""}, {"R&B/Soul", "R&B/Soul"},
        };
        for (size_t k = 0; k < sizeof(kGenre) / sizeof(kGenre[0]); ++k)
        {
            TagStart(3);
            Frame(3, "TCON", 0, kGenre[k].pText, strlen(kGenre[k].pText));
            TagEnd(); Audio();
            if (strcmp(Read(&At).Genre, kGenre[k].pGenre) != 0) { printf("genre %s: %s\n", kGenre[k].pText, Read(&At).Genre); return 1; }
        }
        TagStart(3); Frame(3, "TPE1", 0, "Singer", 6); Frame(3, "TPE2", 0, "Band", 4); TagEnd(); Audio();
        assert(strcmp(Read(&At).Artist, "Singer") == 0 && strcmp(Read(&At).AlbumArtist, "Band") == 0);
        TagStart(3); Frame(3, "TPE2", 0, "Band", 4); TagEnd(); Audio();
        assert(strcmp(Read(&At).Artist, "Band") == 0);

        // ID3v1 only: its year and genre number.
        Len = 0; Audio();
        V1("Song", 4, "Me", 2, 1);
        memcpy(Buf + Len - 128 + 93, "1987", 4);
        Buf[Len - 1] = 20;
        assert(Read(&At).Year == 1987 && strcmp(Read(&At).Genre, "Alternative") == 0);
    }
    puts("PASS: ID3v2.3/2.4 encodings, album art skipped, legacy Japanese/Korean/Windows-1252, ID3v1");
    return 0;
}
