#pragma once

#include <stdbool.h>
#include <stddef.h>

// The language of the menus. Saved by number: only add at the end. The order in
// the Language menu is in osd/status/language.c.
typedef enum Lang {
    kLang_English,
    kLang_Spanish,
    kLang_Portuguese,
    kLang_French,
    kLang_German,
    kLang_Italian,
    kLang_Swedish,
    kLang_Polish,
    kLang_Tagalog,
    kLang_Ukrainian,
    kLang_Japanese,         // with kanji
    kLang_JapaneseKana,     // kana only, for children
    kLang_Korean,
    kLang_Russian,
    kLang_Greek,
    kLang_ChineseSimplified,
    kLang_ChineseTraditional,
    kNumLangs,
} Lang_t;

// The text in the chosen language. The code (and the console) keep the English
// text; what has no translation (names, for example) comes back as it is.
// The translations are in tools/languages/, made into lang_table.c by
// tools/make_languages.py.
const char *Tr(const char *pEnglish) __attribute__((format_arg(1)));

Lang_t Lang_Get(void);
void Lang_Set(Lang_t Lang);             // OSD_SetLanguage also adapts the menu fonts
const char *Lang_Name(Lang_t Lang);     // in that language: "Deutsch"
bool Lang_IsTall(void);                 // kana, kanji, Hangul, Chinese: taller than Latin letters

// lang_table.c
extern const size_t kLangNumTexts;
extern const char *const kLangKeys[];                       // English, sorted (strcmp)
extern const char *const *const kLangTexts[kNumLangs];      // same order; NULL for English
