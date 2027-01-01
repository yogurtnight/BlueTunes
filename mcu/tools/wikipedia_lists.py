"""Reads Wikipedia's "List of Game Boy games" and "List of Game Boy Color games"
(wikitext, CC BY-SA 4.0) for make_game_table.py: the years and makers that
libretro-database doesn't have.

rows(folder) gives, for each game: {"titles": [(title, regions)], "developer":
[(name, regions)], "publisher": [...], "year": {"JP": 1990, "NA": ...}}.
regions is empty when it counts everywhere.
"""
import html
import pathlib
import re

FILES = ("List_of_Game_Boy_games.txt", "List_of_Game_Boy_Color_games.txt")
CODES = {"JP": "JP", "JPN": "JP", "J": "JP", "NA": "NA", "US": "NA", "USA": "NA", "EU": "EU", "PAL": "EU", "UK": "EU",
         "AU": "EU", "EUR": "EU", "DE": "EU", "GER": "EU", "FR": "EU", "ES": "EU", "IT": "EU"}


def plain(text):
    text = re.sub(r"\[\[(?:[^\]|]*\|)?([^\]|]*)\]\]", r"\1", text)
    text = re.sub(r"<[^>]*>|'{2,}", "", text)
    text = re.sub(r" \((?:game developer|company|video game)\)", "", html.unescape(text)).replace("°", " Degrees")
    return re.sub(r"\s+", " ", text).strip(" ,;•")


def parts(cell):
    """The names in a cell, each with the regions written small behind it."""
    cell = re.sub(r"<ref[^>]*/>|<ref.*?</ref>|<!--.*?-->|<span[^>]*>\s*</span>|\{\{(?:anchor|efn|refn)[^{}]*\}\}", "", cell, flags=re.S)
    cell = re.sub(r'^\s*(?:[\w-]+\s*=\s*(?:"[^"]*"|\w+)\s*)+\|', "", cell)       # data-sort-value="..."|
    cell = re.sub(r"\{\{(?:hlist|ubl|unbulleted list|plainlist)\s*\|(.*)\}\}", lambda m: re.sub(r"\|(?![^\[]*\]\])", "<br>", m[1]), cell, flags=re.S | re.I)
    result = []
    for piece in re.split(r"<br\s*/?>|\n", cell, flags=re.I):
        small = " ".join(re.findall(r"<sup>(.*?)</sup>|<small>\(?(.*?)\)?</small>", piece) and
                         ["/".join(t) for t in re.findall(r"<sup>(.*?)</sup>|<small>\(?(.*?)\)?</small>", piece)])
        regions = {CODES[c] for c in re.findall(r"[A-Z]+", re.sub(r"\{\{.*?\}\}", "", plain(small))) if c in CODES}
        name = plain(re.sub(r"<sup>.*?</sup>|<small>.*?</small>|\{\{.*?\}\}", "", piece))
        if name and name not in ("?", "-", "—", "–"):
            result.append((name, regions))
    return result


def rows(folder):
    for file in FILES:
        text = (pathlib.Path(folder) / file).read_text(encoding="utf-8")
        color = "Color" in file
        for table in re.findall(r"^\{\|.*?^\|\}", text, flags=re.S | re.M):
            if "Title" not in table or "eveloper" not in table:
                continue
            for row in re.split(r"^\|-.*$", table, flags=re.M)[1:]:
                cells = re.split(r"^\|\|?|\|\|", row, flags=re.M)[1:]
                if len(cells) < 4 or row.lstrip().startswith("!"):
                    continue
                if color:
                    cells = [cells[0], *cells[3:]]
                    if len(cells) < 4:
                        continue
                    dates = re.findall(r"\b([A-Z]{1,3})\s*\|\s*((?:19|20)\d\d)", cells[3])
                    year = {CODES[c]: int(y) for c, y in reversed(dates) if c in CODES}
                else:
                    if len(cells) < 6:
                        continue                # unlicensed ones: another layout
                    found = [re.search(r"\{\{dts\|((?:19|20)\d\d)", c) for c in cells[3:6]]
                    year = {code: int(m[1]) for code, m in zip(("JP", "NA", "EU"), found) if m}
                titles = parts(cells[0])
                if titles:
                    yield {"titles": titles, "developer": parts(cells[1]), "publisher": parts(cells[2]), "year": year, "color": color}
