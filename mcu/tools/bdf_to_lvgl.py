#!/usr/bin/env python3
"""Converts a BDF bitmap font into an LVGL 8 font (lv_font_fmt_txt, 1 bpp).

Used for components/fonts/fusion10.c, the menu's font for song titles, artists,
albums and file names (accented Latin, punctuation, kana, kanji, Hangul):

    python tools/bdf_to_lvgl.py fusion-pixel-10px-proportional-ja.bdf \
        components/fonts/fusion10.c fusion10 --line-height 12 --base-line 2

The characters that Chinese draws differently (fusion10_zhs.c with zh_hans,
fusion10_zht.c with zh_tw; used in front of fusion10):

    python tools/bdf_to_lvgl.py fusion-pixel-10px-proportional-zh_hans.bdf \
        components/fonts/fusion10_zhs.c fusion10_zhs --line-height 12 --base-line 2 \
        --differs-from fusion-pixel-10px-proportional-ja.bdf --variant zh_hans

The source is Fusion Pixel Font 10px proportional (ja), by TakWolf, under the
SIL Open Font License 1.1 (see components/fonts/LICENSE-fusion-pixel).
Glyphs are cropped to their ink; character mapping uses dense ranges where
the codes run on, and sorted lists elsewhere. range_length is the last
code minus the first: LVGL 8 tests `rcp > range_length`, so a range covers
one code more than its length says.
"""
import argparse
import sys

# Unicode blocks to keep (inclusive).
RANGES = [
    (0x0020, 0x024F),   # Basic Latin, Latin-1, Latin Extended-A/B
    (0x0250, 0x02FF),   # IPA, spacing modifiers
    (0x0370, 0x04FF),   # Greek, Cyrillic
    (0x1E00, 0x1EFF),   # Latin Extended Additional (Vietnamese...)
    (0x2000, 0x2BFF),   # punctuation, currency, letterlike, arrows, symbols, dingbats
    (0x3000, 0x30FF),   # CJK punctuation, hiragana, katakana
    (0x3130, 0x318F),   # Hangul compatibility jamo
    (0x31F0, 0x33FF),   # katakana extensions, enclosed and compatibility CJK
    (0x3400, 0x4DBF),   # CJK Extension A
    (0x4E00, 0x9FFF),   # CJK unified ideographs
    (0xAC00, 0xD7A3),   # Hangul syllables
    (0xF900, 0xFAFF),   # CJK compatibility ideographs
    (0xFE30, 0xFE4F),   # CJK compatibility forms
    (0xFF00, 0xFFEF),   # halfwidth and fullwidth forms
    (0xFFFD, 0xFFFD),   # replacement character
]

DENSE_MIN = 16          # runs at least this long get a range of their own


def parse_bdf(path):
    glyphs = {}
    with open(path, encoding='utf-8') as f:
        it = iter(f)
        for line in it:
            if not line.startswith('STARTCHAR'):
                continue
            enc, dw, bbx, rows = None, 0, None, []
            for line in it:
                if line.startswith('ENCODING'):
                    enc = int(line.split()[1])
                elif line.startswith('DWIDTH'):
                    dw = int(line.split()[1])
                elif line.startswith('BBX'):
                    bbx = tuple(int(v) for v in line.split()[1:5])
                elif line.startswith('BITMAP'):
                    for line in it:
                        if line.startswith('ENDCHAR'):
                            break
                        rows.append(int(line.strip() or '0', 16))
                    break
            w, h, xo, yo = bbx
            nbits = ((w + 7) // 8) * 8
            bits = [[(r >> (nbits - 1 - x)) & 1 for x in range(w)] for r in rows]
            glyphs[enc] = dict(dw=dw, w=w, h=h, xo=xo, yo=yo, bits=bits)
    return glyphs


def crop(g):
    """Returns (box_w, box_h, ofs_x, ofs_y, rows) cropped to the ink."""
    bits = g['bits']
    ys = [y for y, r in enumerate(bits) if any(r)]
    if not ys:
        return 0, 0, 0, 0, []
    xs = [x for r in bits for x, b in enumerate(r) if b]
    x0, x1, y0, y1 = min(xs), max(xs), ys[0], ys[-1]
    rows = [r[x0:x1 + 1] for r in bits[y0:y1 + 1]]
    box_w, box_h = x1 - x0 + 1, y1 - y0 + 1
    ofs_x = g['xo'] + x0
    ofs_y = g['yo'] + (g['h'] - 1 - y1)      # bottom of the box, from the baseline
    return box_w, box_h, ofs_x, ofs_y, rows


def pack(rows):
    """1 bpp, rows run on without padding (lv_font_fmt_txt layout)."""
    out, acc, n = [], 0, 0
    for r in rows:
        for b in r:
            acc = (acc << 1) | b
            n += 1
            if n == 8:
                out.append(acc)
                acc, n = 0, 0
    if n:
        out.append(acc << (8 - n))
    return out


def build_cmaps(codes):
    """Splits sorted codes into ranges: dense runs and sorted lists between them."""
    runs = []
    for c in codes:
        if runs and c == runs[-1][1] + 1:
            runs[-1][1] = c
        else:
            runs.append([c, c])
    cmaps, sparse = [], []

    def flush():
        if sparse:
            cmaps.append(('sparse', sparse[0], list(sparse)))
            sparse.clear()

    for a, b in runs:
        if b - a + 1 >= DENSE_MIN:
            flush()
            cmaps.append(('dense', a, list(range(a, b + 1))))
        else:
            for c in range(a, b + 1):
                if sparse and c - sparse[0] > 0xFFF0:
                    flush()
                sparse.append(c)
    flush()
    return cmaps


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('bdf')
    ap.add_argument('out')
    ap.add_argument('name')
    ap.add_argument('--line-height', type=int, default=12)
    ap.add_argument('--base-line', type=int, default=2)
    ap.add_argument('--differs-from', help='only the CJK glyphs that look different in this BDF')
    ap.add_argument('--variant', default='ja')
    a = ap.parse_args()

    glyphs = parse_bdf(a.bdf)
    codes = sorted(c for c in glyphs if any(lo <= c <= hi for lo, hi in RANGES))
    if a.differs_from:
        base = parse_bdf(a.differs_from)
        codes = [c for c in codes if c >= 0x3000 and
                 (c not in base or (crop(base[c]), base[c]['dw']) != (crop(glyphs[c]), glyphs[c]['dw']))]
    cmaps = build_cmaps(codes)
    if len(codes) > 65000:
        sys.exit('too many glyphs for 16-bit glyph ids')

    bitmap, dscs = [], []
    for kind, start, members in cmaps:
        for c in members:
            g = glyphs[c]
            bw, bh, ox, oy, rows = crop(g)
            if bw > 255 or bh > 255 or not -128 <= ox < 128 or not -128 <= oy < 128:
                sys.exit(f'glyph U+{c:04X} too big')
            dscs.append((len(bitmap), g['dw'] * 16, bw, bh, ox, oy, c))
            bitmap.extend(pack(rows))
    if len(bitmap) >= 1 << 20:
        sys.exit('bitmap over 1 MB: needs LV_FONT_FMT_TXT_LARGE')

    N = a.name
    o = []
    o.append('/*******************************************************************************')
    o.append(f' * {N}: Fusion Pixel Font 10px proportional ({a.variant}), 1 bpp, {len(codes)} glyphs')
    o.append(' * Copyright (c) 2022, TakWolf. SIL Open Font License 1.1, see LICENSE-fusion-pixel.')
    o.append(' * Generated by tools/bdf_to_lvgl.py: do not edit.')
    o.append(' ******************************************************************************/')
    o.append('#include "lvgl.h"\n')
    o.append('static LV_ATTRIBUTE_LARGE_CONST const uint8_t glyph_bitmap[] = {')
    for i in range(0, len(bitmap), 24):
        o.append('    ' + ','.join(f'0x{v:02x}' for v in bitmap[i:i + 24]) + ',')
    o.append('};\n')
    o.append('static const lv_font_fmt_txt_glyph_dsc_t glyph_dsc[] = {')
    o.append('    {.bitmap_index = 0, .adv_w = 0, .box_w = 0, .box_h = 0, .ofs_x = 0, .ofs_y = 0},')
    for bi, adv, bw, bh, ox, oy, c in dscs:
        o.append(f'    {{{bi},{adv},{bw},{bh},{ox},{oy}}},')
    o.append('};\n')
    gid = 1
    cm = []
    for k, (kind, start, members) in enumerate(cmaps):
        if kind == 'sparse':
            o.append(f'static const uint16_t unicode_list_{k}[] = {{')
            offs = [c - start for c in members]
            for i in range(0, len(offs), 16):
                o.append('    ' + ','.join(str(v) for v in offs[i:i + 16]) + ',')
            o.append('};')
            cm.append(f'    {{.range_start = {start}, .range_length = {members[-1] - start}, '
                      f'.glyph_id_start = {gid}, .unicode_list = unicode_list_{k}, '
                      f'.glyph_id_ofs_list = NULL, .list_length = {len(members)}, '
                      f'.type = LV_FONT_FMT_TXT_CMAP_SPARSE_TINY}},')
        else:
            cm.append(f'    {{.range_start = {start}, .range_length = {len(members) - 1}, '
                      f'.glyph_id_start = {gid}, .unicode_list = NULL, '
                      f'.glyph_id_ofs_list = NULL, .list_length = 0, '
                      f'.type = LV_FONT_FMT_TXT_CMAP_FORMAT0_TINY}},')
        gid += len(members)
    o.append('\nstatic const lv_font_fmt_txt_cmap_t cmaps[] = {')
    o.extend(cm)
    o.append('};\n')
    o.append('static lv_font_fmt_txt_glyph_cache_t cache;\n')
    o.append('static const lv_font_fmt_txt_dsc_t font_dsc = {')
    o.append('    .glyph_bitmap = glyph_bitmap,')
    o.append('    .glyph_dsc = glyph_dsc,')
    o.append('    .cmaps = cmaps,')
    o.append('    .kern_dsc = NULL,')
    o.append('    .kern_scale = 0,')
    o.append(f'    .cmap_num = {len(cmaps)},')
    o.append('    .bpp = 1,')
    o.append('    .kern_classes = 0,')
    o.append('    .bitmap_format = 0,')
    o.append('    .cache = &cache,')
    o.append('};\n')
    o.append(f'const lv_font_t {N} = {{')
    o.append('    .get_glyph_dsc = lv_font_get_glyph_dsc_fmt_txt,')
    o.append('    .get_glyph_bitmap = lv_font_get_bitmap_fmt_txt,')
    o.append(f'    .line_height = {a.line_height},')
    o.append(f'    .base_line = {a.base_line},')
    o.append('    .subpx = LV_FONT_SUBPX_NONE,')
    o.append('    .underline_position = -1,')
    o.append('    .underline_thickness = 1,')
    o.append('    .dsc = &font_dsc,')
    o.append('    .fallback = NULL,')
    o.append('    .user_data = NULL,')
    o.append('};')
    with open(a.out, 'w', encoding='utf-8', newline='\n') as f:
        f.write('\n'.join(o) + '\n')
    print(f'{len(codes)} glyphs, {len(cmaps)} ranges, bitmap {len(bitmap)} bytes, '
          f'descriptors {8 * (len(dscs) + 1)} bytes')


if __name__ == '__main__':
    main()
