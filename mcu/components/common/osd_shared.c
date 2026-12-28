#include "osd_shared.h"
#include "color.h"
#include "lvgl.h"

#include <stdbool.h>
#include <string.h>

LV_FONT_DECLARE(chibit_mr);
LV_FONT_DECLARE(jf_dot_k14);
LV_FONT_DECLARE(fusion10);
LV_FONT_DECLARE(fusion10_zhs);      // only what Chinese draws differently
LV_FONT_DECLARE(fusion10_zht);

// The menu font: the same letters as the name font (so every menu can show any
// text), on 10 px lines: a capital's top is the line's top, the baseline is
// 7 px below it. Spaces are a little narrower, for the narrow menu columns.
static bool MenuGlyph(const lv_font_t *pFont, lv_font_glyph_dsc_t *pDsc, uint32_t Letter, uint32_t Next)
{
    const bool Found = lv_font_get_glyph_dsc_fmt_txt(pFont, pDsc, Letter, Next);
    if (Letter == ' ') pDsc->adv_w = 3;
    return Found;
}

// The same with 8 px lines, for tight tables: tails (g, y) sit 1 px higher.
static bool SmallLineGlyph(const lv_font_t *pFont, lv_font_glyph_dsc_t *pDsc, uint32_t Letter, uint32_t Next)
{
    const bool Found = MenuGlyph(pFont, pDsc, Letter, Next);
    if (Found && pDsc->ofs_y < -1 && !Lang_IsTall()) pDsc->ofs_y = -1;
    return Found;
}

static lv_font_t MenuFont, MenuBase;
static lv_font_t SmallLineFont, SmallLineBase;
static lv_font_t NameFont;

typedef bool (*GlyphFn_t)(const lv_font_t *, lv_font_glyph_dsc_t *, uint32_t, uint32_t);

// The font's letters with these lines. In Chinese, the characters it draws
// differently come first; pBase has all the others.
static void SetFont(lv_font_t *pFont, lv_font_t *pBase, GlyphFn_t fnGlyph, lv_coord_t LineHeight, lv_coord_t BaseLine)
{
    const lv_font_t *const pChinese = Lang_Get() == kLang_ChineseSimplified  ? &fusion10_zhs :
                                      Lang_Get() == kLang_ChineseTraditional ? &fusion10_zht : NULL;
    lv_font_t Font = fusion10;
    Font.get_glyph_dsc = fnGlyph;
    Font.line_height = LineHeight;
    Font.base_line = BaseLine;
    if (pBase != NULL) *pBase = Font;
    if (pChinese != NULL)
    {
        Font.dsc = pChinese->dsc;
        Font.fallback = pBase != NULL ? pBase : &fusion10;
    }
    *pFont = Font;
}

// Kana, kanji, Hangul and Chinese are about 10 px tall: their lines are further apart.
// The first line stays where it is (baseline 7 px below the label's top).
static void SetFonts(void)
{
    const bool Tall = Lang_IsTall();
    SetFont(&MenuFont, &MenuBase, MenuGlyph, Tall ? 12 : 10, Tall ? 5 : 3);
    SetFont(&SmallLineFont, &SmallLineBase, SmallLineGlyph, Tall ? 11 : 8, Tall ? 3 : 1);
    SetFont(&NameFont, NULL, fusion10.get_glyph_dsc, fusion10.line_height, fusion10.base_line);
}

void OSD_SetLanguage(Lang_t Lang)
{
    Lang_Set(Lang);
    SetFonts();
}

static lv_style_t _StyleTextWhite;
static lv_style_t _StyleTextGrey;
static lv_style_t _StyleTextBlack;
static lv_style_t _StyleTextWhite_L;

OSD_Result_t OSD_Common_Init(void)
{
    SetFonts();

    lv_style_init(&_StyleTextWhite);
    lv_style_init(&_StyleTextGrey);
    lv_style_init(&_StyleTextBlack);
    lv_style_init(&_StyleTextWhite_L);

    lv_style_set_text_color(&_StyleTextWhite, lv_color_hex(kColor_White));
    lv_style_set_text_font(&_StyleTextWhite, &MenuFont);

    lv_style_set_text_color(&_StyleTextGrey,lv_color_hex(kColor_Grey));
    lv_style_set_text_font(&_StyleTextGrey, &MenuFont);

    lv_style_set_text_color(&_StyleTextBlack,lv_color_hex(kColor_Black));
    lv_style_set_text_font(&_StyleTextBlack, &MenuFont);

    lv_style_set_text_color(&_StyleTextWhite_L, lv_color_hex(kColor_White));
    lv_style_set_text_font(&_StyleTextWhite_L, &jf_dot_k14);

    return kOSD_Result_Ok;
}

const lv_font_t *OSD_GetSmallLineFont(void)
{
    return &SmallLineFont;
}

lv_style_t* OSD_GetStyleTextWhite(void)
{
    return &_StyleTextWhite;
}

lv_style_t* OSD_GetStyleTextGrey(void)
{
    return &_StyleTextGrey;
}

lv_style_t* OSD_GetStyleTextBlack(void)
{
    return &_StyleTextBlack;
}

lv_style_t* OSD_GetStyleTextWhite_L(void)
{
    return &_StyleTextWhite_L;
}

// ---------------------------------------------------------------------------
// Menu text
// ---------------------------------------------------------------------------

// Plain letters for U+00C0..U+017F (Latin-1 letters and Latin Extended-A).
// '*' marks the few that need two letters (see TwoLetters).
static const char kLatinLetters[] =
    "AAAAAA*CEEEEIIIIDNOOOOOXOUUUUY**"     // U+00C0
    "AAAAAA*CEEEEIIIIDNOOOOO/OUUUUY*Y"     // U+00E0
    "AAAAAACCCCCCCCDDDDEEEEEEEEEEGGGG"     // U+0100
    "GGGGHHHHIIIIIIIIII**JJKKKLLLLLLL"     // U+0120
    "LLLNNNNNNNNNOOOOOO**RRRRRRSSSSSS"     // U+0140
    "SSTTTTTTUUUUUUUUUUUUWWYYYZZZZZZS";    // U+0160

static const char *TwoLetters(uint32_t Cp)
{
    switch (Cp)
    {
        case 0x00C6: case 0x00E6: return "AE";
        case 0x00DE: case 0x00FE: return "TH";
        case 0x00DF: return "SS";
        case 0x0132: case 0x0133: return "IJ";
        case 0x0152: case 0x0153: return "OE";
        default: return "?";
    }
}

// What to show for one code point outside plain ASCII.
static const char *Replacement(uint32_t Cp, char Single[2])
{
    if (Cp >= 0x00C0 && Cp <= 0x017F)
    {
        const char c = kLatinLetters[Cp - 0x00C0];
        if (c == '*') return TwoLetters(Cp);
        Single[0] = c;
        Single[1] = '\0';
        return Single;
    }
    switch (Cp)
    {
        // Apostrophes and single quotes (the curly one is what most song
        // file names use: "Don't" typed on a phone or a Mac).
        case 0x2018: case 0x2019: case 0x201A: case 0x201B: case 0x2032:
        case 0x00B4: case 0x02B9: case 0x02BB: case 0x02BC: case 0x02BD:
        case 0x0060:
            return "'";
        // Double quotes
        case 0x201C: case 0x201D: case 0x201E: case 0x201F: case 0x2033:
        case 0x00AB: case 0x00BB: case 0x2039: case 0x203A:
            return "\"";
        // Dashes, hyphens, minus
        case 0x2010: case 0x2011: case 0x2012: case 0x2013: case 0x2014:
        case 0x2015: case 0x2212: case 0x00AD:
            return "-";
        case 0x2026: return "...";
        case 0x2022: case 0x00B7: case 0x30FB: return ".";
        case 0x00A0: case 0x2002: case 0x2003: case 0x2009: case 0x200A:
        case 0x202F: case 0x3000:
            return " ";
        case 0x200B: case 0x200C: case 0x200D: case 0xFEFF: case 0xFE0F:
            return "";              // invisible joiners / byte order mark
        case 0x00A1: return "!";
        case 0x00BF: return "?";
        case 0x00D7: return "X";
        case 0x00B0: return "O";    // degree sign
        case 0x00A9: return "(C)";
        case 0x00AE: return "(R)";
        case 0x2122: return "TM";
        case 0x00BD: return "1/2";
        case 0x00BC: return "1/4";
        case 0x00BE: return "3/4";
        case 0x00B9: return "1";
        case 0x00B2: return "2";
        case 0x00B3: return "3";
        case 0x20AC: return "EUR";
        case 0x00A3: return "GBP";
        case 0x00A5: return "YEN";
        case 0x266A: case 0x266B: return "#";   // music notes
        case 0xFF06: return "&";
        default:
            break;
    }
    if (Cp >= 0xFF01 && Cp <= 0xFF5E)
    {
        // Full-width ASCII (common in Japanese file names)
        char c = (char)(Cp - 0xFF01 + '!');
        if (c >= 'a' && c <= 'z') c = (char)(c - ('a' - 'A'));
        Single[0] = c;
        Single[1] = '\0';
        return Single;
    }
    return "?";
}

// Reads one UTF-8 sequence. Returns the number of bytes used (at least 1);
// malformed bytes come back as U+FFFD one at a time.
static size_t DecodeUtf8(const unsigned char *p, uint32_t *pCp)
{
    const unsigned char c = p[0];
    if (c < 0x80) { *pCp = c; return 1; }
    size_t Length;
    uint32_t Cp;
    if ((c & 0xE0) == 0xC0)      { Length = 2; Cp = c & 0x1F; }
    else if ((c & 0xF0) == 0xE0) { Length = 3; Cp = c & 0x0F; }
    else if ((c & 0xF8) == 0xF0) { Length = 4; Cp = c & 0x07; }
    else { *pCp = 0xFFFD; return 1; }
    for (size_t k = 1; k < Length; ++k)
    {
        if ((p[k] & 0xC0) != 0x80) { *pCp = 0xFFFD; return 1; }
        Cp = (Cp << 6) | (p[k] & 0x3F);
    }
    *pCp = Cp;
    return Length;
}

void OSD_MenuText(const char *pIn, char *pOut, size_t OutSize)
{
    if (pOut == NULL || OutSize == 0) return;
    size_t n = 0;
    const unsigned char *p = (const unsigned char *)(pIn != NULL ? pIn : "");
    while (*p != '\0' && n + 1 < OutSize)
    {
        uint32_t Cp;
        p += DecodeUtf8(p, &Cp);

        char Single[2];
        const char *pText;
        if (Cp < 0x80)
        {
            char c = (char)Cp;
            if (c >= 'a' && c <= 'z') c = (char)(c - ('a' - 'A'));
            else if (c == '_' || c < ' ' || c == 0x7F) c = ' ';
            else if (c == '`') c = '\'';
            Single[0] = c;
            Single[1] = '\0';
            pText = Single;
        }
        else
        {
            pText = Replacement(Cp, Single);
        }
        for (; *pText != '\0' && n + 1 < OutSize; ++pText) pOut[n++] = *pText;
    }
    pOut[n] = '\0';
}

// ---------------------------------------------------------------------------
// Names (Unicode)
// ---------------------------------------------------------------------------
const lv_font_t *OSD_GetNameFont(void)
{
    return &NameFont;
}

void OSD_SetScrollStyle(lv_obj_t *pLabel)
{
    // LVGL takes a circular scroll's start delay (a negative act_time) and its
    // pause between loops (repeat_delay) from this template.
    static lv_anim_t Template;
    static bool Ready;
    if (!Ready)
    {
        lv_anim_init(&Template);
        Template.act_time = -kOSD_ScrollStartDelay_ms;
        Template.repeat_delay = kOSD_ScrollPause_ms;
        Ready = true;
    }
    lv_obj_set_style_anim(pLabel, &Template, 0);
    lv_obj_set_style_anim_speed(pLabel, kOSD_ScrollSpeed_pxps, 0);
}

// Characters the name font lacks that stand for something it has: the
// look-alikes download tools put in place of < > : / (Windows forbids those in
// file names, and some tools do it in tags too), and emoji hearts.
static const struct {
    uint32_t From, To;              // range
    const char *pTo;                // UTF-8
} kNameSubs[] = {
    {0x2039, 0x2039, "<"}, {0x203A, 0x203A, ">"},           // single angle quotes
    {0x02C2, 0x02C2, "<"}, {0x02C3, 0x02C3, ">"},           // modifier arrowheads
    {0x1438, 0x1438, "<"}, {0x1433, 0x1433, ">"},           // Canadian syllabics
    {0x276E, 0x276E, "<"}, {0x276F, 0x276F, ">"},           // ornamental brackets
    {0xFE64, 0xFE64, "<"}, {0xFE65, 0xFE65, ">"},           // small less/greater
    {0x2329, 0x2329, "<"}, {0x232A, 0x232A, ">"},           // angle brackets
    {0x226A, 0x226A, "<<"}, {0x226B, 0x226B, ">>"},
    {0x2264, 0x2264, "<="}, {0x2265, 0x2265, ">="},
    {0xA789, 0xA789, ":"}, {0x29F8, 0x29F8, "/"}, {0x29F9, 0x29F9, "\\"}, {0x2215, 0x2215, "/"},
    {0x2763, 0x2764, "\xE2\x99\xA5"},                       // hearts -> U+2665
    {0x1F493, 0x1F49F, "\xE2\x99\xA5"}, {0x1F5A4, 0x1F5A4, "\xE2\x99\xA5"},
    {0x1F90D, 0x1F90E, "\xE2\x99\xA5"}, {0x1F9E1, 0x1F9E1, "\xE2\x99\xA5"},
    {0x1FA75, 0x1FA77, "\xE2\x99\xA5"},
};

// Accents that are characters of their own, after their letter: names from a
// Mac have "e" + U+0301 for an accented e.
static bool IsAccent(uint32_t Cp) { return Cp >= 0x0300 && Cp <= 0x036F; }

static const struct { uint16_t Letter, Accent, Both; } kAccented[] = {
#include "accent_table.inc"
};

// Two characters that are one, as that one; 0 if they aren't. Also kana with
// voicing marks and the parts of a Korean syllable, which Macs split as well.
static uint32_t Join(uint32_t a, uint32_t b)
{
    if (a >= 0x1100 && a <= 0x1112 && b >= 0x1161 && b <= 0x1175) return 0xAC00 + ((a - 0x1100) * 21 + b - 0x1161) * 28;
    if (a >= 0xAC00 && a <= 0xD7A3 && (a - 0xAC00) % 28 == 0 && b >= 0x11A8 && b <= 0x11C2) return a + b - 0x11A7;
    if (!IsAccent(b) && b != 0x3099 && b != 0x309A) return 0;
    size_t Low = 0, High = sizeof(kAccented) / sizeof(kAccented[0]);
    while (Low < High)
    {
        const size_t Mid = (Low + High) / 2;
        if (kAccented[Mid].Letter == a && kAccented[Mid].Accent == b) return kAccented[Mid].Both;
        if (kAccented[Mid].Letter < a || (kAccented[Mid].Letter == a && kAccented[Mid].Accent < b)) Low = Mid + 1;
        else High = Mid;
    }
    return 0;
}

size_t OSD_LetterBytes(const char *pText)
{
    const unsigned char *p = (const unsigned char *)pText;
    size_t n = 1;
    while ((p[n] & 0xC0) == 0x80) ++n;
    uint32_t Cp, Next;
    (void)DecodeUtf8(p, &Cp);
    while (p[n] >= 0xCC)                        // (the first byte of all that can follow)
    {
        const size_t Used = DecodeUtf8(p + n, &Next);
        const uint32_t Both = Join(Cp, Next);
        if (Both == 0 && !IsAccent(Next)) break;
        if (Both != 0) Cp = Both;
        n += Used;
    }
    return n;
}

// Invisible marks (joiners, variation selectors, direction marks, skin
// tones...): nothing to draw, but the font would show a box for each.
static bool Invisible(uint32_t Cp)
{
    return (Cp >= 0x200B && Cp <= 0x200F) || (Cp >= 0x202A && Cp <= 0x202E) || (Cp >= 0x2060 && Cp <= 0x2064) ||
           (Cp >= 0xFE00 && Cp <= 0xFE0F) || Cp == 0xFEFF || (Cp >= 0xE0000 && Cp <= 0xE007F) ||
           (Cp >= 0x1F3FB && Cp <= 0x1F3FF) || IsAccent(Cp);     // (no letter for it to go on)
}

static bool InNameFont(uint32_t Cp)
{
    lv_font_glyph_dsc_t Dsc;
    return fusion10.get_glyph_dsc(&fusion10, &Dsc, Cp, 0);
}

void OSD_NameText(const char *pIn, char *pOut, size_t OutSize, bool FileName)
{
    if (pOut == NULL || OutSize == 0) return;
    size_t n = 0;
    const unsigned char *p = (const unsigned char *)(pIn != NULL ? pIn : "");
    while (*p != '\0')
    {
        uint32_t Cp;
        const unsigned char *pStart = p;
        p += DecodeUtf8(p, &Cp);
        // DecodeUtf8 accepts overlong forms and surrogates: show those as U+FFFD.
        const size_t Used = (size_t)(p - pStart);
        if ((Used == 2 && Cp < 0x80) || (Used == 3 && Cp < 0x800) || (Used == 4 && (Cp < 0x10000 || Cp > 0x10FFFF)) ||
            (Cp >= 0xD800 && Cp < 0xE000)) Cp = 0xFFFD;
        if (Cp < 0x20 || Cp == 0x7F || (Cp >= 0x80 && Cp < 0xA0)) Cp = ' ';
        if (FileName && Cp == '_') Cp = ' ';
        // With the accents after it. One the font lacks is left out.
        for (uint32_t Whole = Cp, Next; *p >= 0xCC;)
        {
            const size_t Length = DecodeUtf8(p, &Next);
            const uint32_t Both = Join(Whole, Next);
            if (Both == 0 && !IsAccent(Next)) break;
            p += Length;
            if (Both == 0) continue;
            Whole = Both;
            if (InNameFont(Both)) Cp = Both;
        }
        if (Invisible(Cp)) continue;
        if (Cp >= 0x80 && !InNameFont(Cp))
        {
            const char *pSub = NULL;
            for (size_t k = 0; k < sizeof(kNameSubs) / sizeof(kNameSubs[0]); ++k)
                if (Cp >= kNameSubs[k].From && Cp <= kNameSubs[k].To) pSub = kNameSubs[k].pTo;
            if (pSub != NULL)
            {
                const size_t Length = strlen(pSub);
                if (n + Length + 1 > OutSize) break;
                memcpy(pOut + n, pSub, Length);
                n += Length;
                continue;
            }
        }
        char b[4];
        size_t k;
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
        if (n + k + 1 > OutSize) break;
        memcpy(pOut + n, b, k);
        n += k;
    }
    pOut[n] = '\0';
}

void OSD_SetImage(lv_obj_t *pImage, const void *pSource)
{
    if (lv_img_get_src(pImage) != pSource) lv_img_set_src(pImage, pSource);
}

void OSD_SetPos(lv_obj_t *pObj, lv_coord_t X, lv_coord_t Y)
{
    if (lv_obj_get_style_x(pObj, LV_PART_MAIN) != X || lv_obj_get_style_y(pObj, LV_PART_MAIN) != Y)
        lv_obj_set_pos(pObj, X, Y);
}

void OSD_SetText(lv_obj_t *pLabel, const char *pText)
{
    if (strcmp(lv_label_get_text(pLabel), pText) != 0) lv_label_set_text(pLabel, pText);
}

void OSD_ToggleText(lv_obj_t *pLabel, const char *pEnglish, bool On)
{
    if (strcmp(lv_label_get_text(pLabel), Tr(pEnglish)) == 0) return;     // (called on every pass)
    lv_label_set_text_static(pLabel, Tr(pEnglish));
    if (Lang_Get() == kLang_English) return;
    // Longer than one word: across both halves.
    const bool Both = strchr(pEnglish, ' ') != NULL;
    lv_obj_set_style_text_align(pLabel, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(pLabel, Both ? 62 : 32);
    lv_obj_set_pos(pLabel, On ? 79 : 109, 67);
}

void OSD_Raise(lv_obj_t *pObj)
{
    lv_obj_t *const pParent = lv_obj_get_parent(pObj);
    if (pParent == NULL) return;
    lv_obj_update_layout(pObj);         // where things really are (does nothing if nothing moved)
    lv_area_t Mine;
    lv_obj_get_coords(pObj, &Mine);
    const uint32_t Count = lv_obj_get_child_cnt(pParent);
    for (uint32_t k = lv_obj_get_index(pObj) + 1; k < Count; ++k)
    {
        lv_obj_t *const pOther = lv_obj_get_child(pParent, (int32_t)k);
        if (lv_obj_has_flag(pOther, LV_OBJ_FLAG_HIDDEN)) continue;
        lv_area_t Theirs;
        lv_obj_get_coords(pOther, &Theirs);
        if (Mine.x1 <= Theirs.x2 && Theirs.x1 <= Mine.x2 && Mine.y1 <= Theirs.y2 && Theirs.y1 <= Mine.y2)
        {
            lv_obj_move_foreground(pObj);
            return;
        }
    }
}
