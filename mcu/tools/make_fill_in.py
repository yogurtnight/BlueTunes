"""Makes a text file with every menu text for someone to translate, or turns a
filled-in one into a language file.

    python tools/make_fill_in.py Pirate out.txt
    python tools/make_fill_in.py --read out.txt tools/languages/pirate.txt
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
from make_languages import buttons, read       # noqa: E402

# Where a text is shown, by the source file it is in; the first one counts.
PLACES = [
    ('MENU TITLES (the big words at the top)', ['components/menu_mgr/menu_mgr.c']),
    ('SETTINGS MENUS', ['components/osd/osd_default.c', 'components/osd/status', 'components/osd/controls',
                        'components/osd/display', 'components/osd/palette', 'components/battery',
                        'components/osd/system/about.c', 'components/osd/system/silent.c',
                        'components/osd/system/player_num.c', 'components/osd/system/serial_num.c',
                        'components/osd/system/pc_backup_mode.c', 'components/osd/system/cart_backup_ui.c']),
    ('START SCREEN (when the Chromatic is turned on)', ['components/osd/system/home_ui.c']),
    ('SD GAMES', ['components/osd/system/rom_browser_ui.c']),
    ('MUSIC AND BLUETOOTH', ['components/osd/system/audio_ui.c']),
    ('MESSAGES', ['main', 'components']),
]


def sources(places):
    for place in places:
        p = ROOT / place
        for f in sorted(p.rglob('*.c')) if p.is_dir() else [p]:
            if f.name not in ('lang_table.c', 'minimp3.c'):
                yield f.read_text(encoding='utf-8', errors='replace')


def rooms():
    """Letters a line where a text is shown (5.6 pixels each, on average)."""
    lines = (ROOT / 'tools/text_room.txt').read_text(encoding='utf-8').splitlines()[1:]
    return {k: int(int(w) / 5.6) for k, w in zip(lines[::2], lines[1::2])}


def make(language, out):
    keys = list(read('es'))
    groups = [(title, '\n'.join(sources(places)).replace('\\"', '"')) for title, places in PLACES]
    where = {k: next((t for t, code in groups if '"%s"' % k in code), PLACES[-1][0]) for k in keys}
    lines = f"""BLUETUNES IN {language.upper()}

Write the {language} version after each "{language}:" and send the whole file back.
Anything left empty stays in English, so you can stop and go on whenever you like.

A few rules:

1. Keep these exactly as they are, they're the buttons on the console:
   START  SELECT  MENU  A  B
2. Keep the codes that start with %. The Chromatic puts something there:
   %s is a name, %u and %d are numbers. Keep them in the same order.
   Example: "Connected: %s" becomes "Connected: AirPods" on the screen.
3. \\n starts a new line. You can move it or use more or fewer of them.
4. The screen is tiny. "Room" says how many letters fit in a line.
   "It scrolls" means longer is fine, but short is easier to read.
5. Don't change the numbers or the English lines.
""".split('\n')
    n, room_for = 0, rooms()
    for title, _ in PLACES:
        group = [k for k in keys if where[k] == title]
        if not group:
            continue
        lines += ['', '=' * 60, title, '=' * 60, '']
        for k in group:
            n += 1
            room = room_for.get(k)
            lines += ['%d.  (%s)' % (n, 'Room: about %d letters%s' % (room, ' a line' if '\\n' in k else '')
                                     if room else 'It scrolls'),
                      'English: ' + k, language + ': ', '']
    pathlib.Path(out).write_text('\r\n'.join(lines), encoding='utf-8-sig', newline='')
    print(n, 'texts')


def convert(source, out):
    text = pathlib.Path(source).read_text(encoding='utf-8-sig').replace('\r\n', '\n')
    keys, result, bad = set(read('es')), {}, 0
    for m in re.finditer(r'^English: (.*)\n[^:\n]+:[ \t]*(.*)$', text, re.M):
        key, new = m[1], m[2].strip()
        if key not in keys:
            print('Not one of the texts:', key)
            bad += 1
        elif new and (re.findall(r'%.', key) != re.findall(r'%.', new) or buttons(key) != buttons(new)):
            print('Codes or buttons differ:', key, '->', new)
            bad += 1
        result[key] = new or key
    for key in keys - set(result):
        print('Missing:', key)
        bad += 1
    pathlib.Path(out).write_text(''.join('%s\n\t%s\n' % (k, result[k]) for k in read('es') if k in result),
                                 encoding='utf-8', newline='\n')
    print(len(result), 'texts,', bad, 'to look at')


if __name__ == '__main__':
    if sys.argv[1] == '--read':
        convert(sys.argv[2], sys.argv[3])
    else:
        make(sys.argv[1], sys.argv[2])
