# Sources of the game library

What `mcu/tools/make_game_table.py` reads to write `mcu/main/game_table.inc`:

- `no-intro`, `developer`, `publisher`, `genre`, `releaseyear`, `maxusers`: unchanged files from [libretro-database](https://github.com/libretro/libretro-database), names from No-Intro. The exact version is in `SOURCE.txt`.
- `wikipedia`: the text of Wikipedia's [List of Game Boy games](https://en.wikipedia.org/wiki/List_of_Game_Boy_games) and [List of Game Boy Color games](https://en.wikipedia.org/wiki/List_of_Game_Boy_Color_games), by Wikipedia's contributors, from December 28, 2026.

All of these are under [CC BY-SA 4.0](https://creativecommons.org/licenses/by-sa/4.0/). There are no games here, only names, dates and fingerprints (checksums).
