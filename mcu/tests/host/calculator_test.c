// The calculator's arithmetic and how it shows numbers.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../components/osd/system/calculator.c"

static int Failed;
static void Is(const char *pKeys, const char *pShown, const char *pLine)
{
    char Text[32];
    Clear();
    for (const char *p = pKeys; *p; ++p) Key(*p);
    Display(Text, sizeof(Text));
    if (strcmp(Text, pShown) == 0 && (pLine == NULL || strcmp(C.Line, pLine) == 0)) return;
    printf("FAILED %s: %s [%s], not %s [%s]\n", pKeys, Text, C.Line, pShown, pLine ? pLine : "");
    ++Failed;
}

int main(void)
{
    // Typing
    Is("", "0", ""); Is("007", "7", ""); Is("0.050", "0.050", ""); Is(".5", "0.5", ""); Is("1.2.3", "1.23", "");
    Is("12345678901", "1234567890", ""); Is("12n", "-12", ""); Is("n5", "-5", ""); Is("5nn", "5", ""); Is("5.", "5.", "");
    Is("0.0000000001", "0.000000000", "");
    // Deleting
    Is("123b", "12", ""); Is("1.5b", "1.", ""); Is("1.5bb", "1", ""); Is("1b", "0", ""); Is("12+3b", "12", "12 + ");
    Is("12+b", "0", ""); Is("1+2=b", "0", ""); Is("0.05bb7", "0.7", ""); Is("5r b", "0", "");
    // Sums, x and / first
    Is("1+2=", "3", "1 + 2 ="); Is("2+3x4=", "14", "2 + 3 x 4 ="); Is("2x3+4x5=", "26", "2 x 3 + 4 x 5 ="); Is("10-4/2=", "8", "10 - 4 \u00f7 2 =");
    Is("10-2x3x2=", "-2", NULL); Is("7-10=", "-3", NULL); Is("5n-3n=", "-2", "-5 - -3 ="); Is("100/8/5=", "2.5", NULL);
    Is("0.1+0.2=", "0.3", NULL); Is("0.3-0.1-0.2=", "0", NULL); Is("1.1x1.1=", "1.21", NULL); Is("1/3=", "0.3333333333", NULL);
    Is("1/3=x3=", "1", NULL); Is("2/3=", "0.6666666667", NULL); Is("9999999999+1=", "1E10", NULL);
    // While it goes on
    Is("2+3+", "5", "2 + 3 + "); Is("2+3x", "3", "2 + 3 x "); Is("10-2x3x", "6", NULL); Is("10-2x3x2+", "-2", NULL);
    Is("5+-x2=", "10", "5 x 2 ="); Is("5x+2=", "7", "5 + 2 ="); Is("+5=", "5", "0 + 5 ="); Is("-5=", "-5", "0 - 5 =");
    Is("5+=", "5", NULL); Is("5=", "5", "5 ="); Is("=", "0", "");
    // = again, and going on with the result
    Is("2+3==", "8", "5 + 3 ="); Is("2x3===", "54", "18 x 3 ="); Is("10-1===", "7", NULL); Is("2+3=4", "4", ""); Is("2+3=x4=", "20", "5 x 4 =");
    Is("2+3=n", "-5", NULL); Is("5==", "5", NULL);
    // Percent
    Is("200+10%", "20", NULL); Is("200+10%=", "220", "200 + 20 ="); Is("200-10%=", "180", NULL); Is("50%", "0.5", ""); Is("200x10%=", "20", "200 x 0.1 =");
    Is("50+50=10%", "0.1", NULL); Is("50+50=%", "1", "");
    // Roots
    Is("9r", "3", ""); Is("2r", "1.414213562", ""); Is("16r+9r=", "7", "4 + 3 ="); Is("9+16=r", "5", ""); Is("2r=", "1.414213562", NULL);
    // Errors, and out of them
    Is("5/0=", "Error", ""); Is("5/0+", "Error", ""); Is("4nr", "Error", ""); Is("5/0=7", "7", ""); Is("5/0=C", "0", ""); Is("5/0=b", "0", "");
    Is("0/5=", "0", NULL); Is("5C", "0", "");
    // Sizes
    Is("9999999999x9999999999=", "1E20", NULL); Is("1/9999999999=", "1E-10", NULL);

    // The usual checks for a calculator (Sam's list)
    Is("1/3=x3=", "1", NULL); Is("2+3x4=", "14", NULL); Is("2/3x3-2=", "0", NULL); Is("2/3=x3=-2=", "0", NULL);
    Is("1/0=", "Error", NULL); Is("9999999999+1=", "1E10", NULL); Is("99999999+1=", "100000000", NULL);
    for (int k = 1; k <= 9; ++k)
    {
        char Keys[24], Shown[12];
        snprintf(Keys, sizeof(Keys), "12345679x%d=", 9 * k);
        memset(Shown, '0' + k, 9); Shown[9] = '\0';
        Is(Keys, Shown, NULL);
    }
    Is("8888888888", "8888888888", ""); Is("1234567890", "1234567890", "");

    // Every number fits, and says what it is.
    static const double kNumbers[] = {0, 1, -1, 0.1, 1234567890, 9999999999.4, 9999999999.6, 99999.999999, 0.00012345678912, -0.00012345678912, 1e-7, 1.5e-8,
                                      1e10, -1.23456789123e10, 1e99, 1e100, -1.23456789e-100, 1.7e308, 2e-308, 123456.789, 0.99999999999, -9.9999999999e-8};
    for (long k = 0; k < 400000; ++k)
    {
        double V = 0;
        if (k < (long)ARRAY_SIZE(kNumbers)) V = kNumbers[k];
        else { V = (double)rand() * 32768.0 + rand(); for (int e = rand() % 40 - 24; e != 0; e += e < 0 ? 1 : -1) V = e < 0 ? V / 10 : V * 10; if (rand() % 2) V = -V; }
        char Text[32];
        Format(V, Text, sizeof(Text));
        size_t Cells = 0; int Mantissa = 0;
        for (const char *p = Text; *p; ++p) Cells += *p != '.';
        if (Cells > kCells || Cells == 0) { printf("FAILED: %u cells %s\n", (unsigned)Cells, Text); ++Failed; break; }
        // back again
        double Back = 0, Unit = 1; int Exp = 0; const char *p = Text; const bool Minus = *p == '-'; if (Minus) ++p;
        for (; *p >= '0' && *p <= '9'; ++p, ++Mantissa) Back = Back * 10 + (*p - '0');
        if (*p == '.') for (++p; *p >= '0' && *p <= '9'; ++p, ++Mantissa) { Unit /= 10; Back += (*p - '0') * Unit; }
        if (*p == 'E') Exp = atoi(p + 1);
        for (int e = Exp; e != 0; e += e < 0 ? 1 : -1) Back = e < 0 ? Back / 10 : Back * 10;
        if (Minus) Back = -Back;
        const double Off = Back - V, Most = (V < 0 ? -V : V) * 6e-6;
        if (Off > Most || -Off > Most) { printf("FAILED: %s\n", Text); ++Failed; if (Failed > 20) break; }
        if (k < (long)ARRAY_SIZE(kNumbers)) printf("%s  ", Text);
    }
    puts("");

    // Any keys in any order, against the same sum done directly
    for (long n = 0; n < 60000; ++n)
    {
        long long Sum = 0, Term = 0; int Sign = 1; char Op = '+';
        Clear();
        for (int k = 0, Terms = 1 + rand() % 6; k < Terms; ++k)
        {
            const int X = rand() % 100;
            if (X >= 10) Key((char)('0' + X / 10));
            Key((char)('0' + X % 10));
            if (Op == 'x') Term *= X; else { Sum += Sign * Term; Sign = Op == '-' ? -1 : 1; Term = X; }
            Op = "+-x"[rand() % 3];
            Key(k + 1 < Terms ? Op : '=');
        }
        Sum += Sign * Term;
        if (C.X != (double)Sum) { printf("FAILED: %s\n", C.Line); ++Failed; break; }
    }
    static const char kAll[] = "0123456789.+-x/=C%rnb0123456789+-x/=";
    for (long n = 0; n < 400000; ++n)
    {
        char Text[32];
        Key(kAll[rand() % (sizeof(kAll) - 1)]);
        Display(Text, sizeof(Text));
        size_t Cells = 0;
        for (const char *p = Text; *p; ++p) Cells += *p != '.';
        if (Cells == 0 || Cells > kCells || strlen(C.Line) >= sizeof(C.Line)) { printf("FAILED: %s [%s]\n", Text, C.Line); ++Failed; break; }
    }
    if (Failed) { printf("%d FAILED\n", Failed); return 1; }
    puts("PASS: calculator");
    return 0;
}
