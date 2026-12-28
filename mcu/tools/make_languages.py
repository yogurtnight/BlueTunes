#!/usr/bin/env python3
"""Makes components/common/lang_table.c from tools/languages/*.txt.

Each file is one language: the English text on a line, its translation on the
next line after a tab. \\n is a line end. Every language needs every text, with
the same %s, %u and %d in the same order. Button names (A, B, START, SELECT,
MENU) stay as they are printed on the Chromatic.
"""
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, '..', 'components', 'common', 'lang_table.c')
LANGS = [('Spanish', 'es'), ('Portuguese', 'pt'), ('French', 'fr'), ('German', 'de'), ('Italian', 'it'),
         ('Swedish', 'sv'), ('Polish', 'pl'), ('Tagalog', 'tl'), ('Ukrainian', 'uk'), ('Japanese', 'ja'),
         ('JapaneseKana', 'ja-kana'), ('Korean', 'ko'), ('Russian', 'ru'), ('Greek', 'el'),
         ('ChineseSimplified', 'zh-hans'), ('ChineseTraditional', 'zh-hant')]


def read(code):
    texts, english = {}, None
    with open(os.path.join(HERE, 'languages', code + '.txt'), encoding='utf-8') as f:
        for n, line in enumerate(f, 1):
            line = line.rstrip('\n')
            if not line or line.startswith('##'):
                continue
            if line.startswith('\t'):
                if english is None or english in texts:
                    sys.exit('%s.txt:%d: translation without its English text' % (code, n))
                texts[english] = line[1:]
            else:
                english = line
    return texts


def buttons(text):
    return sorted(re.findall(r'START|SELECT|MENU|(?<![A-Za-z])[AB](?=[:+])', text))


def quoted(text):
    return '"%s"' % text.replace('"', '\\"')     # \n is already written as \n


def main():
    langs = {name: read(code) for name, code in LANGS}
    keys = sorted(set().union(*langs.values()), key=lambda k: k.replace('\\n', '\n').encode())
    errors = []
    for name, texts in langs.items():
        for key in keys:
            if key not in texts:
                errors.append('%s: missing: %s' % (name, key))
            elif re.findall(r'%.', key) != re.findall(r'%.', texts[key]):
                errors.append('%s: %%s/%%u/%%d differ: %s' % (name, key))
            elif buttons(key) != buttons(texts[key]):
                errors.append('%s: button names differ: %s' % (name, key))
    if errors:
        sys.exit('\n'.join(errors))
    lines = ['// Made by tools/make_languages.py from tools/languages/: do not edit.', '#include "lang.h"', '',
             'const size_t kLangNumTexts = %d;' % len(keys), '', 'const char *const kLangKeys[] = {']
    lines += ['    %s,' % quoted(k) for k in keys] + ['};', '']
    for name, texts in langs.items():
        lines += ['static const char *const k%s[] = {' % name] + ['    %s,' % quoted(texts[k]) for k in keys] + ['};', '']
    lines += ['const char *const *const kLangTexts[kNumLangs] = {'] + \
             ['    [kLang_%s] = k%s,' % (n, n) for n in langs] + ['};', '']
    with open(OUT, 'w', encoding='utf-8', newline='\n') as f:
        f.write('\n'.join(lines))
    print('%d texts, %d languages' % (len(keys), len(langs)))


if __name__ == '__main__':
    main()
