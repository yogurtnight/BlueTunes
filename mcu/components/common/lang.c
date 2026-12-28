#include "lang.h"

#include <string.h>

static Lang_t Current = kLang_English;

static const char *const kNames[kNumLangs] = {
    [kLang_English]      = "English",
    [kLang_Spanish]      = "Español",
    [kLang_Portuguese]   = "Português",
    [kLang_French]       = "Français",
    [kLang_German]       = "Deutsch",
    [kLang_Italian]      = "Italiano",
    [kLang_Swedish]      = "Svenska",
    [kLang_Polish]       = "Polski",
    [kLang_Tagalog]      = "Tagalog",
    [kLang_Ukrainian]    = "Українська",
    [kLang_Japanese]     = "日本語",
    [kLang_JapaneseKana] = "にほんご",
    [kLang_Korean]       = "한국어",
    [kLang_Russian]      = "Русский",
    [kLang_Greek]        = "Ελληνικά",
    [kLang_ChineseSimplified]  = "简体中文",
    [kLang_ChineseTraditional] = "繁體中文",
};

Lang_t Lang_Get(void)
{
    return Current;
}

void Lang_Set(Lang_t Lang)
{
    if ((unsigned)Lang < kNumLangs) Current = Lang;
}

const char *Lang_Name(Lang_t Lang)
{
    return (unsigned)Lang < kNumLangs ? kNames[Lang] : "?";
}

bool Lang_IsTall(void)
{
    return (Current >= kLang_Japanese && Current <= kLang_Korean) ||
           Current == kLang_ChineseSimplified || Current == kLang_ChineseTraditional;
}

const char *Tr(const char *pEnglish)
{
    if (pEnglish == NULL || Current == kLang_English) return pEnglish;
    const char *const *pTexts = kLangTexts[Current];
    if (pTexts == NULL) return pEnglish;
    size_t Low = 0, High = kLangNumTexts;
    while (Low < High)
    {
        const size_t Middle = (Low + High) / 2;
        const int Order = strcmp(pEnglish, kLangKeys[Middle]);
        if (Order == 0) return pTexts[Middle] != NULL ? pTexts[Middle] : pEnglish;
        if (Order < 0) High = Middle;
        else Low = Middle + 1;
    }
    return pEnglish;
}
