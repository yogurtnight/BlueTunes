"""Writes main/game_table.inc: the games BlueTunes knows.

    python tools/make_game_table.py [folder with libretro-database's metadat]

From libretro-database (https://github.com/libretro/libretro-database, CC BY-SA
4.0, names from No-Intro; which files: see FILES) and tools/games/games.txt.
"""
import collections
import pathlib
import re
import sys
import unicodedata
import zlib

import wikipedia_lists

HERE = pathlib.Path(__file__).parent
DATA = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else HERE.parent.parent / "game-database"
SYSTEMS = ("Nintendo - Game Boy", "Nintendo - Game Boy Color")
FILES = {"developer": "developer", "publisher": "publisher", "genre": "genre",
         "releaseyear": "year", "maxusers": "players"}

# The database's genres -> ours (translated in tools/languages).
GENRES = {
    "Action": ("Action",), "Adventure": ("Adventure",), "Board games": ("Board",), "Card games": ("Card",),
    "Casual": ("Casual Game",), "Collection": ("Compilation",), "Demo": ("Demo",), "Educational": ("Educational",),
    "Fighting": ("Fighting", "Beat'em Up"), "Gambling": ("Gambling",), "Music": ("Music / Dancing",),
    "Pinball": ("Pinball",), "Platformer": ("Platform",), "Puzzle": ("Puzzle", "Thinking"), "Quiz": ("Quiz",),
    "Racing": ("Racing",), "Role-playing": ("Role-playing (RPG)",), "Shooter": ("Shooter", "Shoot'em Up"),
    "Simulation": ("Simulation",), "Sports": ("Sports", "Sports with Animals", "Hunting and Fishing"),
    "Strategy": ("Strategy",), "Other": ("Various",),
}
GENRE_IDS = {name: k + 1 for k, name in enumerate(GENRES)}          # 0: not known
GENRE_OF = {theirs: name for name, all_ in GENRES.items() for theirs in all_}
NOTES = {"game boy": 1, "dual": 2, "chromatic": 4, "file": 16}


def games(kind, system):
    text = (DATA / kind / f"{system}.dat").read_text(encoding="utf-8")
    for block in re.split(r"\n\)\s*", text):
        crc = re.search(r'\bcrc "?([0-9A-Fa-f]{8})', block)
        if crc:
            yield int(crc[1], 16), block


# Regions as No-Intro writes them, with the language spoken there if none is
# named. Languages under their own names, so nobody has to translate them.
REGIONS = {"USA": "En", "Europe": "En", "World": "En", "Australia": "En", "United Kingdom": "En", "Canada": "En",
           "Japan": "Ja", "Germany": "De", "France": "Fr", "Spain": "Es", "Italy": "It", "Netherlands": "Nl",
           "Sweden": "Sv", "Brazil": "Pt", "Korea": "Ko", "Taiwan": "Zh", "China": "Zh", "Hong Kong": "Zh"}
LANGUAGES = {"En": "English", "Ja": "日本語", "De": "Deutsch", "Fr": "Français", "Es": "Español", "It": "Italiano",
             "Nl": "Nederlands", "Sv": "Svenska", "Pt": "Português", "Ko": "한국어", "Zh": "中文"}


def release_of(name):
    """(language, region, version) of a file name in the database."""
    groups = re.findall(r"\(([^)]*)\)", name)
    regions = groups[0].split(", ") if groups else []
    if not regions or any(r not in REGIONS for r in regions):
        return None
    spoken = next((g for g in groups[1:] if re.fullmatch(r"[A-Z][a-z](-[A-Z][a-z]+)?([,+][A-Z][a-z](-[A-Z][a-z]+)?)*", g)), "")
    codes = re.split(r"[,+]", spoken) if spoken else sorted({REGIONS[r] for r in regions})
    language = LANGUAGES.get(codes[0], codes[0]) if len(codes) == 1 else "/".join(codes)
    version = next((m for g in groups[1:] if (m := re.fullmatch(r"Rev (\d+)|v(\d[\d.]*\w?)", g))), None)
    return language, ", ".join(regions), ("1." + version[1] if version[1] else version[2]) if version else ""


def tidy_title(file_name):
    title = re.sub(r"\.gbc?$", "", file_name)
    title = re.sub(r"\s*\(.*", "", title)
    # "Legend of Zelda, The - Link's Awakening" -> "The Legend of Zelda - ..."
    m = re.match(r"(.*?), (The|A|An|Le|La|Les|Der|Die|Das|El|Los|Las|Il)( - .*|$)", title)
    return f"{m[2]} {m[1]}{m[3]}" if m else title


known = {}
for system in SYSTEMS:
    for crc, block in games("no-intro", system):
        name = re.search(r'rom \( name "([^"]+)"', block)[1]
        known[crc] = {"color": "Color" in system, "title": tidy_title(name), "release": release_of(name), "chromatic": "(ModRetro Chromatic)" in name,
                      "official": not re.search(r"Proto|Beta|Demo|Sample|Aftermarket|Unl|Pirate", name)}
for system in SYSTEMS:
    for kind, field in FILES.items():
        for crc, block in games(kind, system):
            m = re.search(r'\b(?:developer|publisher|genre|releaseyear|users) (?:"([^"]*)"|(\d+))', block)
            if crc in known and m:
                value = (m[1] or m[2] or "").replace("???", "").strip()
                if value:
                    known[crc].setdefault(field, value)

# The first version, where there is a later one for the same region.
later = collections.defaultdict(set)
for g in known.values():
    if g["release"] and g["release"][2]:
        later[g["title"]].update(g["release"][1].split(", "))
for g in known.values():
    if g["release"] and not g["release"][2] and later[g["title"]] & set(g["release"][1].split(", ")):
        g["release"] = (*g["release"][:2], "1.0")
# Lists show the version of games that came out in several.
versions = collections.defaultdict(set)
for g in known.values():
    if g["release"]:
        versions[g["title"]].add(g["release"][2])
for g in known.values():
    if g["release"]:
        g["release"] = (*g["release"], int(g["release"][2] != "" and len(versions[g["title"]]) > 1))
releases = sorted({g["release"] for g in known.values() if g["release"]})
release_ids = {r: k + 1 for k, r in enumerate(releases)}

def name_hash(title):
    """What is left of a name when only its words count; as HashName in game_table.c."""
    text = unicodedata.normalize("NFD", title).encode("ascii", "ignore").decode().lower().replace("'", "")
    words = [{"ii": "2", "iii": "3", "iv": "4"}.get(w, w) for w in re.findall(r"[a-z0-9]+", text)
             if w not in ("the", "a", "an", "and", "version")]
    joined = "".join(words)
    return zlib.crc32(joined.encode()) if len(joined) >= 3 else 0


# What is still missing: from Wikipedia's lists, by region. Its makers get the
# names they have here already ("Capcom Co., Ltd." -> "Capcom").
def maker_key(name):
    name = unicodedata.normalize("NFD", name).encode("ascii", "ignore").decode().lower()
    name = re.sub(r"\b(co|ltd|inc|corp|corporation|company|limited|llc|gmbh|sa|the)\b|[^a-z0-9]", "", name)
    return re.sub(r"(entertainment|interactive|software|games|studios?)$", "", name) or name


here = collections.Counter(g[f] for g in known.values() for f in ("developer", "publisher") if f in g)
maker_names = {}
for name, _ in here.most_common():
    maker_names.setdefault(maker_key(name), name)
AREAS = {"USA": "NA", "Canada": "NA", "Japan": "JP", "Europe": "EU", "Australia": "EU", "United Kingdom": "EU",
         "Germany": "EU", "France": "EU", "Spain": "EU", "Italy": "EU", "Netherlands": "EU", "Sweden": "EU"}
wiki, wiki_short = {}, collections.defaultdict(list)
for row in wikipedia_lists.rows(DATA / "wikipedia"):
    for title, _ in row["titles"]:
        wiki.setdefault((row["color"], name_hash(title)), row)
        if ": " in title:
            wiki_short[row["color"], name_hash(title.split(": ")[0])].append(row)
compared = []                                   # years known from both
filled, matched, new_makers = collections.Counter(), 0, collections.Counter()
for g in known.values():
    if not g["official"] or not g["release"]:
        continue
    row = own_list = None
    for color in (g["color"], not g["color"]):
        for title in (g["title"], g["title"].split(" - ")[0]):
            short = wiki_short.get((color, name_hash(title)), []) if title == g["title"] else []
            row = row or wiki.get((color, name_hash(title))) or (short[0] if len(short) == 1 else None)
        if row and own_list is None:
            own_list = color == g["color"]
    if not row:
        continue
    matched += 1
    areas = list(dict.fromkeys(AREAS[r] for r in g["release"][1].split(", ") if r in AREAS))
    if g["release"][1] == "World":
        areas = ["NA", "EU", "JP"]
    years = [row["year"][a] for a in areas if a in row["year"]]
    if g["color"] and years and years[0] < 1998:
        years = []                              # that was the one before it, for the Game Boy
    if "year" in g and years:
        compared.append((g["title"], g["release"][1], int(g["year"]), years[0]))
        # Before the console existed: the arcade game's or the first version's.
        # Much later: another game's with the same name.
        was = int(g["year"])
        if was < (1998 if g["color"] else 1989) or (own_list and not g["color"] and was - years[0] >= 4):
            g["year"] = str(years[0])
            for part in ("month", "day"):
                g.pop(part, None)
            filled["year corrected"] += 1
    if "year" not in g and years:
        g["year"] = str(years[0])
        filled["year"] += 1
    for field in ("developer", "publisher"):
        names = [n for a in areas for n, only in row[field] if not only or a in only]
        if field not in g and names:
            name = unicodedata.normalize("NFC", unicodedata.normalize("NFD", names[0]).replace("\u0304", ""))
            g[field] = maker_names.setdefault(maker_key(name), name)
            new_makers[g[field]] += g[field] not in here
            filled[field] += 1

# Another version of the same game has the same developer, genre and players.
# Its publisher and year only if all versions that have one agree.
same = collections.defaultdict(lambda: collections.defaultdict(list))
for g in known.values():
    for field in FILES.values():
        if field in g:
            same[g["title"]][field].append(g[field])
for g in known.values():
    for field, values in same[g["title"]].items():
        if field in ("developer", "genre", "players") or len(set(values)) == 1:
            g.setdefault(field, values[0])
for g in known.values():
    if "genre" in g:
        g["genre"] = GENRE_OF[g["genre"]]

own, renamed = [], {}
for n, line in enumerate((HERE / "games/games.txt").read_text(encoding="utf-8-sig").splitlines(), 1):
    if not line.strip() or line.lstrip().startswith("#"):
        continue
    part = [p.strip() for p in line.split("|")]
    if part[0].startswith("rename "):
        if len(part) != 2 or not part[1]:
            sys.exit(f"games.txt line {n}: rename Old title | New title")
        renamed[part[0][7:].strip()] = part[1]
        continue
    if len(part) != 8 or not part[0] or '"' in line or "\\" in line:
        sys.exit(f"games.txt line {n}: seven | expected, and no quotes")
    crc = re.fullmatch(r"crc ([0-9A-Fa-f]{8})", part[0])
    key = "" if crc else re.sub(r"[^A-Z0-9]", "", part[0].upper())
    if not crc and len(key) < 5:
        sys.exit(f"games.txt line {n}: at least 5 letters or digits to recognise it by")
    date = re.fullmatch(r"(?:(\d{4})(?:-(\d\d)-(\d\d))?)?", part[2])
    if not date or (date[1] and not 1980 <= int(date[1]) <= 2200) or (date[2] and not (1 <= int(date[2]) <= 12 and 1 <= int(date[3]) <= 31)):
        sys.exit(f"games.txt line {n}: the date is a year or like 2025-12-31")
    if part[5] and part[5] not in GENRES:
        sys.exit(f"games.txt line {n}: the genres are {', '.join(GENRES)}")
    notes, release = 0, None
    for note in filter(None, (p.strip().lower() for p in part[7].split(","))):
        if (m := re.fullmatch(r"version (\d[\d.]{0,7})", note)) and crc:
            release = ("", "", m[1], 1)
            if release not in release_ids:
                releases.append(release)
                release_ids[release] = len(releases)
            continue
        if note not in NOTES:
            sys.exit(f"games.txt line {n}: the notes are {', '.join(NOTES)}")
        notes |= NOTES[note]
    own.append({"crc": int(crc[1], 16) if crc else 0, "key": key, "title": part[1], "year": date[1], "month": date[2],
                "day": date[3], "developer": part[3], "publisher": part[4], "genre": part[5], "players": part[6],
                "notes": notes, "release": release})

for old in set(renamed) - {g["title"] for g in known.values()}:
    sys.exit(f"games.txt: no game is called {old}")
for g in known.values():
    g["old title"] = g["title"]
    g["title"] = renamed.get(g["title"], g["title"]).replace("Pokemon", "Pokémon")


# Files that aren't an exact copy are known by their name: the whole title, or
# what is before " - " if only one game is called so.
crcs = sorted(known)
facts = lambda crc: (known[crc]["official"], sum(1 for f in FILES.values() if known[crc].get(f)))
names_of = lambda g: {g["title"], g["old title"]}
by_name, short = {}, collections.defaultdict(set)
for k, crc in enumerate(crcs):
    for title in names_of(known[crc]):
        h = name_hash(title)
        if h and (h not in by_name or facts(crc) > facts(crcs[by_name[h]])):
            by_name[h] = k
        if " - " in title:
            short[name_hash(title.split(" - ")[0])].add(k)
whole = set(by_name)
for h, games in short.items():
    # The English one, if there are others.
    english = {k for k in games if known[crcs[k]]["official"] and "English" in (known[crcs[k]]["release"] or ("",))[0:1]}
    called = english or games
    if h and h not in whole and len({known[crcs[k]]["title"] for k in called}) == 1:
        by_name[h] = max(called, key=lambda k: facts(crcs[k]))

# " - " is how file names write a colon.
for g in known.values():
    g["title"] = g["title"].replace(" - ", ": ", 1)

# Makers in alphabetical order: their numbers sort like their names.
makers = sorted({g[f] for g in [*known.values(), *own] for f in ("developer", "publisher") if g.get(f)},
                key=lambda s: (s.lower(), s))
maker_ids = {name: k + 1 for k, name in enumerate(makers)}


class Pool:
    """Strings one after another, each once. Even places, so 16 bits reach 128 KB."""
    def __init__(self):
        self.at, self.parts, self.size = {}, [], 0

    def add(self, text):
        if text not in self.at:
            raw = text.encode() + b"\0"
            raw += b"\0" * (len(raw) % 2)
            self.at[text] = self.size // 2
            self.parts.append(raw)
            self.size += len(raw)
            assert self.size <= 131072
        return self.at[text]

    def lines(self):
        for raw in self.parts:
            body = raw[:-1].decode().replace("\0", "\\0").replace('"', '\\"').replace("?", "\\?")
            yield f'    "{body}\\0"'


titles, names = Pool(), Pool()
titles.add("")
year = lambda g: int(g["year"]) - 1970 if g.get("year") else 0
info = lambda g, notes: "%d, %d, %d, %d, %d, %d, %d, %d, %d, %d" % (
    release_ids.get(g.get("release"), 0),
    titles.add(g["title"]), maker_ids.get(g.get("developer"), 0), maker_ids.get(g.get("publisher"), 0), year(g),
    GENRE_IDS.get(g.get("genre"), 0), min(int(g.get("players") or 0), 255), notes, int(g.get("month") or 0), int(g.get("day") or 0))

rows = [f"    {{0x{crc:08X}, {{{info(known[crc], 4 if known[crc]['chromatic'] else 0)}}}}}," for crc in sorted(known)]
own_rows = [f'    {{0x{g["crc"]:08X}, "{g["key"]}", {{{info(g, g["notes"])}}}}},' for g in own]
out = ["// Generated by tools/make_game_table.py: do not edit.",
       "// From libretro-database (CC BY-SA 4.0, names from No-Intro), Wikipedia's lists of",
       "// Game Boy and Game Boy Color games (CC BY-SA 4.0) and tools/games/games.txt.",
       "", "static const KnownGame_t kKnownGames[] = {", *rows, "};",
       "", "static const OwnGame_t kOwnGames[] = {", *own_rows, "};",
       "", "// Names (name_hash) and which of the known games they are.",
       "static const uint32_t kNameHashes[] = {" + ", ".join(f"0x{h:08X}" for h in sorted(by_name)) + "};",
       "static const uint16_t kNameGames[] = {" + ", ".join(str(by_name[h]) for h in sorted(by_name)) + "};",
       "", "static const char kTitles[] =", *titles.lines(), "    ;",
       "", "static const uint16_t kMakerAt[] = {0, "
       + ", ".join(str(names.add(m)) for m in makers) + "};",
       "static const char kMakers[] =", *names.lines(), "    ;",
       "", "static const Release_t kReleases[] = {", '    {"", "", "", 0},',
       *('    {"%s", "%s", "%s", %d},' % r for r in releases), "};",
       "", "static const char *const kGenres[] = {", '    "",',
       *(f'    "{g}",' for g in GENRES), "};", ""]
out.insert(3, "#define GAME_TABLE_ID 0x%08Xu        // another one: look the games up again\n" % zlib.crc32("\n".join(out).encode()))
(HERE.parent / "main/game_table.inc").write_text("\n".join(out), encoding="utf-8", newline="\n")
count = lambda f: sum(1 for g in known.values() if g.get(f))
print(f"{len(releases)} releases,", f"{len(known)} games, {len(own)} of our own, {len(makers)} makers; "
      f"{(len(known) * 16 + titles.size + names.size + len(makers) * 2) // 1024} KB")
print("known:", {f: count(f) for f in ("publisher", "developer", "year", "genre", "players")},
      "\nfrom Wikipedia:", dict(filled), "for", matched, "games;", "no maker at all:", sum(1 for g in known.values() if not g.get("publisher") and not g.get("developer")))
