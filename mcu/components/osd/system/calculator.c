#include "calculator.h"

#include "osd.h"
#include "px_draw.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

// ---------------------------------------------------------------------------
// Calculating. x and / go before + and -. Numbers are doubles, shown with ten
// digits.
// ---------------------------------------------------------------------------
enum {
    kDigits = 10,
    kCells = 12,                // characters on the display (the point has no cell)
    kSmallest = -5,             // below this power of ten: 6.98E-6, zeros in front leave no room for digits
};

static struct {
    double Sum, Term;           // what's entered so far is Sum + Term
    bool Minus;                 // Term is being taken away (+ and - only change the sign)
    char Op;                    // waits for the next number (0: none)
    bool HasX;                  // a number is there: typed, or worked out (X)
    bool Typing, Negative;
    uint64_t Typed;             // its digits,
    int Count, Decimals;        // how many, and how many after the point (-1: no point)
    double X;
    bool Result;                // X is what = gave
    char RepeatOp;              // = again does this again
    double RepeatX;
    bool Error;
    char Line[64];              // the sum so far, as text
} C;

static double PowerOf10(int Power)
{
    double Value = 1;
    for (int k = Power < 0 ? -Power : Power; k > 0; --k) Value *= 10;
    return Power < 0 ? 1 / Value : Value;
}

static double Number(void)
{
    if (!C.Typing) return C.HasX ? C.X : 0;
    const double Value = (double)C.Typed / PowerOf10(C.Decimals > 0 ? C.Decimals : 0);
    return C.Negative ? -Value : Value;
}

// Without the crumbs that 0.3 - 0.1 - 0.2 leaves.
static double Add(double A, double B)
{
    const double Sum = A + B;
    return fabs(Sum) < 1e-13 * (fabs(A) + fabs(B)) ? 0 : Sum;
}

// A number for the display: at most kCells characters without the point.
static void Format(double Value, char *pOut, size_t Size)
{
    const bool Minus = Value < 0;
    double V = fabs(Value);
    if (V == 0) { snprintf(pOut, Size, "0"); return; }
    int Exponent = 0;                               // V = d.ddd * 10^Exponent
    while (V >= 1e10) { V /= 1e10; Exponent += 10; }
    while (V >= 10) { V /= 10; ++Exponent; }
    while (V < 1e-9) { V *= 1e10; Exponent -= 10; }
    while (V < 1) { V *= 10; --Exponent; }
    // (from the number itself again: fewer roundings)
    if (Exponent > -300 && Exponent < 300) V = fabs(Value) / PowerOf10(Exponent);

    bool Scientific = Exponent >= kDigits || Exponent < kSmallest;
    int Digits = kDigits;
    uint64_t Whole = 0;
    for (int Pass = 0; Pass < 2; ++Pass)            // (rounding can add a digit in front)
    {
        Digits = kDigits;
        if (Scientific)
        {
            const int Size10 = Exponent < 0 ? -Exponent : Exponent;
            const int Used = 1 + (Exponent < 0) + (Size10 >= 100 ? 3 : Size10 >= 10 ? 2 : 1) + (Minus ? 1 : 0);
            if (Digits > kCells - Used) Digits = kCells - Used;
        }
        else if (Exponent < 0)
        {
            const int Room = kCells - (Minus ? 1 : 0) + Exponent;       // (zeros in front)
            if (Digits > Room) Digits = Room;
        }
        Whole = (uint64_t)(V * PowerOf10(Digits - 1) + 0.5);
        if (Whole < (uint64_t)(PowerOf10(Digits) + 0.5)) break;
        V /= 10;
        ++Exponent;
        Scientific = Exponent >= kDigits || Exponent < kSmallest;
    }
    while (Digits > 1 && Whole % 10 == 0) { Whole /= 10; --Digits; }

    char Text[24];
    for (int k = Digits; k-- > 0; Whole /= 10) Text[k] = (char)('0' + Whole % 10);
    Text[Digits] = '\0';
    size_t At = 0;
#define PUT(c) do { if (At + 1 < Size) pOut[At++] = (c); } while (0)
    if (Minus) PUT('-');
    const int Point = Scientific ? 1 : Exponent + 1;       // digits before the point
    if (Point <= 0)
    {
        PUT('0');
        PUT('.');
        for (int k = Point; k < 0; ++k) PUT('0');
    }
    for (int k = 0; k < Digits || k < Point; ++k)
    {
        if (k == Point && k > 0) PUT('.');
        PUT(k < Digits ? Text[k] : '0');
    }
#undef PUT
    pOut[At] = '\0';
    if (Scientific) snprintf(pOut + At, Size - At, "E%d", Exponent);
}

// What the display shows.
static void Display(char *pOut, size_t Size)
{
    if (C.Error) { snprintf(pOut, Size, "Error"); return; }
    if (C.Typing)
    {
        char Digits[24];
        const int After = C.Decimals > 0 ? C.Decimals : 0;
        snprintf(Digits, sizeof(Digits), "%0*llu", After + 1, (unsigned long long)C.Typed);
        const int Before = (int)strlen(Digits) - After;
        snprintf(pOut, Size, "%s%.*s%s%s", C.Negative ? "-" : "", Before, Digits, C.Decimals >= 0 ? "." : "", Digits + Before);
        return;
    }
    const double Total = Add(C.Sum, C.Term);
    Format(C.HasX ? C.X : C.Op == 'x' || C.Op == '/' ? (C.Minus ? -C.Term : C.Term) : Total, pOut, Size);
}

static void AddToLine(const char *pText)
{
    const size_t Length = strlen(C.Line), More = strlen(pText);
    if (Length + More >= sizeof(C.Line))
    {
        // (the start goes; only the end is on the screen anyway)
        size_t Drop = Length + More + 1 - sizeof(C.Line);
        while (Drop < Length && ((unsigned char)C.Line[Drop] & 0xC0) == 0x80) ++Drop;
        memmove(C.Line, C.Line + Drop, Length - Drop + 1);
    }
    snprintf(C.Line + strlen(C.Line), sizeof(C.Line) - strlen(C.Line), "%s", pText);
}

static const char *OpText(char Op)
{
    return Op == '+' ? " + " : Op == '-' ? " - " : Op == 'x' ? " x " : " ÷ ";
}

static void Clear(void)
{
    memset(&C, 0, sizeof(C));
    C.Decimals = -1;
}

static void Check(double Value)
{
    if (isfinite(Value)) return;
    Clear();
    C.Error = true;
}

static void Apply(char Op, double X)
{
    if (Op == 'x' || Op == '/')
    {
        C.Term = Op == 'x' ? C.Term * X : X != 0 ? C.Term / X : (double)INFINITY;
        return;
    }
    C.Sum = Op == 0 ? 0 : Add(C.Sum, C.Term);
    C.Minus = Op == '-';
    C.Term = C.Minus ? -X : X;
}

static void DropNumber(void)
{
    C.HasX = C.Typing = C.Negative = C.Result = false;
    C.Typed = 0;
    C.Count = 0;
    C.Decimals = -1;
}

static void SetNumber(double X)
{
    DropNumber();
    C.HasX = true;
    C.X = X;
}

// The number that's there becomes part of the sum.
static void Commit(void)
{
    char Text[24];
    const double X = Number();
    Format(X, Text, sizeof(Text));
    if (C.Result) C.Line[0] = '\0';
    AddToLine(Text);
    Apply(C.Op, X);
    DropNumber();
}

static void StartTyping(void)
{
    if (C.Typing) return;
    if (C.Result) Clear();
    DropNumber();
    C.HasX = C.Typing = true;
}

// Keys: 0-9 . + - x / = C, % percent, r square root, n plus/minus, b delete.
static void Key(char K)
{
    if (C.Error || K == 'C') Clear();
    if (K >= '0' && K <= '9')
    {
        StartTyping();
        // (zeros in front of a number don't count as digits)
        if (C.Count >= kDigits || C.Decimals >= kDigits - 1) return;
        C.Typed = C.Typed * 10 + (uint64_t)(K - '0');
        if (C.Typed != 0) ++C.Count;
        if (C.Decimals >= 0) ++C.Decimals;
        return;
    }
    switch (K)
    {
        case '.':
            StartTyping();
            if (C.Decimals < 0 && C.Count < kDigits) C.Decimals = 0;
            break;
        case 'n':
            if (C.HasX && !C.Typing) C.X = -C.X;
            else { StartTyping(); C.Negative = !C.Negative; }
            break;
        case '+': case '-': case 'x': case '/':
            if (C.HasX) Commit();
            else if (C.Op != 0 && strlen(C.Line) >= 3)
            {
                // Another one instead.
                char *const pEnd = strrchr(C.Line, ' ');
                char *pStart = pEnd;
                while (pStart > C.Line && *--pStart != ' ') { }
                *pStart = '\0';
            }
            else { AddToLine("0"); Apply(0, 0); }
            C.Op = K;
            AddToLine(OpText(K));
            Check(Add(C.Sum, C.Term));
            break;
        case '=':
            if (C.Result)
            {
                if (C.RepeatOp == 0) break;
                const char Op = C.RepeatOp;
                const double With = C.RepeatX;
                char Text[24];
                C.Op = 0;
                Commit();
                AddToLine(OpText(Op));
                Format(With, Text, sizeof(Text));
                AddToLine(Text);
                Apply(Op, With);
                C.RepeatOp = Op;
                C.RepeatX = With;
            }
            else if (C.HasX)
            {
                C.RepeatOp = C.Op;
                C.RepeatX = Number();
                Commit();
            }
            else if (C.Op == 0) break;
            else C.RepeatOp = 0;
            AddToLine(" =");
            C.Op = 0;
            SetNumber(Add(C.Sum, C.Term));
            C.Result = true;
            Check(C.X);
            break;
        case '%':
            // 200 + 10 %: ten percent of the 200.
            if (!C.HasX) break;
            {
                const double X = Number();
                const bool OfSum = !C.Result && (C.Op == '+' || C.Op == '-');
                if (C.Result) Clear();
                SetNumber(OfSum ? Add(C.Sum, C.Term) * X / 100 : X / 100);
                Check(C.X);
            }
            break;
        case 'r':
            if (!C.HasX) break;
            {
                const double X = Number();
                if (C.Result) Clear();
                SetNumber(X < 0 ? (double)INFINITY : sqrt(X));
                Check(C.X);
            }
            break;
        case 'b':
            if (!C.HasX || C.Result || (!C.Typing && C.Op == 0)) { Clear(); break; }
            if (!C.Typing) { DropNumber(); break; }
            if (C.Decimals == 0) C.Decimals = -1;
            else if (C.Typed == 0 && C.Decimals < 0) DropNumber();
            else
            {
                if (C.Typed != 0) --C.Count;
                C.Typed /= 10;
                if (C.Decimals > 0) --C.Decimals;
                if (C.Typed == 0 && C.Decimals < 0 && !C.Negative) DropNumber();
            }
            break;
        default:
            break;
    }
}

static bool IsEmpty(void)
{
    return !C.Error && !C.HasX && C.Op == 0;
}

// ---------------------------------------------------------------------------
// The screen
// ---------------------------------------------------------------------------
enum {
    kLineY = 2,
    kDisplayY = 17,
    kKeysX = 6, kKeysY = 41,
    kKeyW = 37, kKeyH = 17,
    kColumns = 4, kRows = 5,
    kHintY = 129,
};

static const char kKeys[kRows][kColumns + 1] = { "Cr%/", "789x", "456-", "123+", "n0.=" };

static struct {
    lv_obj_t *pScreen;                  // NULL: not shown
    lv_obj_t *pLine, *pHint;
    lv_color_t Accent;
    int Row, Column;
    bool Shown;
} Ui;

static bool KeyBitmap(char K, const uint8_t **ppRows)
{
    static const uint8_t kPlus[7]   = { 0x00, 0x10, 0x10, 0x7c, 0x10, 0x10, 0x00 };
    static const uint8_t kMinus[7]  = { 0x00, 0x00, 0x00, 0x7c, 0x00, 0x00, 0x00 };
    static const uint8_t kTimes[7]  = { 0x00, 0x44, 0x28, 0x10, 0x28, 0x44, 0x00 };
    static const uint8_t kDivide[7] = { 0x00, 0x10, 0x00, 0x7c, 0x00, 0x10, 0x00 };
    static const uint8_t kEquals[7] = { 0x00, 0x00, 0x7c, 0x00, 0x7c, 0x00, 0x00 };
    static const uint8_t kRoot[7]   = { 0x0f, 0x08, 0x08, 0x48, 0xa8, 0x18, 0x08 };
    static const uint8_t kSign[7]   = { 0x10, 0x10, 0x7c, 0x10, 0x10, 0x00, 0x7c };
    switch (K)
    {
        case '+': *ppRows = kPlus; return true;
        case '-': *ppRows = kMinus; return true;
        case 'x': *ppRows = kTimes; return true;
        case '/': *ppRows = kDivide; return true;
        case '=': *ppRows = kEquals; return true;
        case 'r': *ppRows = kRoot; return true;
        case 'n': *ppRows = kSign; return true;
        default: return false;
    }
}

static void PaintKeys(lv_draw_ctx_t *pDraw)
{
    const lv_color_t White = lv_color_hex(0xffffff);
    for (int Row = 0; Row < kRows; ++Row)
        for (int Column = 0; Column < kColumns; ++Column)
        {
            const char K = kKeys[Row][Column];
            const bool This = Row == Ui.Row && Column == Ui.Column, Digit = (K >= '0' && K <= '9') || K == '.';
            const int X = kKeysX + Column * kKeyW, Y = kKeysY + Row * kKeyH;
            Px_Fill(pDraw, X + 1, Y + 1, kKeyW - 2, kKeyH - 2, This ? Ui.Accent : lv_color_hex(Digit ? 0x333333 : 0x1a1a1a));
            const lv_color_t Color = This || Digit ? White : lv_color_hex(0xcccccc);
            const uint8_t *pRows;
            if (KeyBitmap(K, &pRows))
            {
                Px_Bitmap(pDraw, X + kKeyW / 2 - 3, Y + 5, pRows, 7, Color);
                continue;
            }
            const char Text[2] = { K, '\0' };
            lv_draw_label_dsc_t Dsc;
            lv_draw_label_dsc_init(&Dsc);
            Dsc.font = OSD_GetNameFont();
            Dsc.color = Color;
            Dsc.align = LV_TEXT_ALIGN_CENTER;
            const lv_area_t Area = { (lv_coord_t)X, (lv_coord_t)(Y + 2), (lv_coord_t)(X + kKeyW - 1), (lv_coord_t)(Y + 13) };
            lv_draw_label(pDraw, &Dsc, &Area, Text, NULL);
        }
}

static void Paint(lv_event_t *pEvent)
{
    lv_draw_ctx_t *const pDraw = lv_event_get_draw_ctx(pEvent);
    char Text[32];
    Display(Text, sizeof(Text));
    const lv_color_t White = lv_color_hex(0xffffff);
    int X = kOSD_Width_px - kKeysX - kPx_CharW;
    for (size_t k = strlen(Text); k-- > 0; )
    {
        if (Text[k] == '.')         // between two characters
        {
            Px_Fill(pDraw, X + kPx_CharW, kDisplayY + kPx_CharH - 2, 2, 2, White);
            continue;
        }
        Px_Char(pDraw, X, kDisplayY, Text[k], White);
        X -= kPx_CharStep;
    }
    PaintKeys(pDraw);
}

static lv_obj_t *Label(int Y, lv_text_align_t Align)
{
    lv_obj_t *pLabel = lv_label_create(Ui.pScreen);
    lv_obj_add_style(pLabel, OSD_GetStyleTextWhite(), 0);
    lv_obj_set_style_text_font(pLabel, OSD_GetNameFont(), 0);
    lv_obj_set_style_text_color(pLabel, lv_color_hex(0x999999), 0);
    lv_obj_set_style_text_align(pLabel, Align, 0);
    lv_label_set_long_mode(pLabel, LV_LABEL_LONG_CLIP);
    lv_obj_set_pos(pLabel, kKeysX, Y);
    lv_obj_set_size(pLabel, kOSD_Width_px - 2 * kKeysX, 12);
    lv_label_set_text(pLabel, "");
    return pLabel;
}

static bool Open(void)
{
    memset(&Ui, 0, sizeof(Ui));
    Ui.Row = 2;                         // on the 5, like a finger would be
    Ui.Column = 1;
    Clear();
    return true;
}

// The end of the sum, as much as fits.
static const char *LineEnd(void)
{
    const char *p = C.Line;
    while (*p != '\0')
    {
        lv_point_t Size;
        lv_txt_get_size(&Size, p, OSD_GetNameFont(), 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_EXPAND);
        if (Size.x <= kOSD_Width_px - 2 * kKeysX) break;
        do ++p; while (((unsigned char)*p & 0xC0) == 0x80);
    }
    return p;
}

static void Draw(lv_obj_t *pScreen, lv_color_t Accent)
{
    if (Ui.pScreen == NULL)
    {
        Ui.Accent = Accent;
        Ui.pScreen = Px_Screen(pScreen, Paint);
        Ui.pLine = Label(kLineY, LV_TEXT_ALIGN_RIGHT);
        Ui.pHint = Label(kHintY, LV_TEXT_ALIGN_CENTER);
    }
    if (Ui.Shown) return;
    Ui.Shown = true;
    OSD_SetText(Ui.pLine, LineEnd());
    OSD_SetText(Ui.pHint, Tr(IsEmpty() ? "B: Back" : "B: Delete   START: ="));
    lv_obj_move_foreground(Ui.pScreen);
    lv_obj_invalidate(Ui.pScreen);
}

static bool OnButton(Button_t Button)
{
    Ui.Shown = false;
    switch (Button)
    {
        case kButton_Up:    Ui.Row = (Ui.Row + kRows - 1) % kRows; break;
        case kButton_Down:  Ui.Row = (Ui.Row + 1) % kRows; break;
        case kButton_Left:  Ui.Column = (Ui.Column + kColumns - 1) % kColumns; break;
        case kButton_Right: Ui.Column = (Ui.Column + 1) % kColumns; break;
        case kButton_A:     Key(kKeys[Ui.Row][Ui.Column]); break;
        case kButton_Start: Key('='); break;
        case kButton_B:
            if (IsEmpty()) return false;
            Key('b');
            break;
        default: break;
    }
    return true;
}

static void Close(void)
{
    if (Ui.pScreen != NULL) lv_obj_del(Ui.pScreen);
    Ui.pScreen = NULL;
}

const ExtrasApp_t Calculator_App = {
    .pName = "Calculator",
    .Buttons = 1u << kButton_Start,
    .Open = Open,
    .Draw = Draw,
    .OnButton = OnButton,
    .Close = Close,
};
