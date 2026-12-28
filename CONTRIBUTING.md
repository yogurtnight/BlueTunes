# Building on BlueTunes

BlueTunes is meant to be built on. Fork it, change it, add to it, release your own version: you don't need to ask. Contributions are welcome whether you write the code yourself, with an AI assistant, or both. BlueTunes itself was built with one.

## The one rule: keep it open

BlueTunes is under the GNU GPL v3, like ChroMagic and ModRetro's Chromatic sources it comes from. In plain words, if you share your version with anyone:

- keep it under GPLv3 and keep the license files (`mcu/LICENSE`, `fpga/LICENSE`);
- publish the source of your version alongside it (a public fork does that);
- keep the credits in [NOTICE](NOTICE), and add a line saying what you changed;
- give it your own name if it goes its own way, so people know whose version they're running.

That's it. The license text has the details.

## Where things are

| Path | What |
|---|---|
| `mcu/` | ESP32 firmware: menus, Bluetooth, music, saves. ESP-IDF 5.3 (`cd mcu`, `idf.py build`). |
| `mcu/main/bt_audio.c` | Bluetooth headphones (A2DP, AVRCP) |
| `mcu/main/music_player.c`, `id3.c`, `playlists.c` | MP3 player, tags, playlists |
| `mcu/main/library.c`, `artist_sort.c`, `song_quiz.c` | Music lists by artist, album, genre and year; sorting by last name; Song Quiz |
| `mcu/tools/artists/artists.txt` | Artists the firmware knows, for sorting. Additions welcome |
| `mcu/tools/languages/` | The translations. Corrections welcome |
| `mcu/main/audio_out.c`, `audio_backend.c` | Audio buffers and routing (headphones, speaker, game sound) |
| `mcu/components/osd/system/audio_ui.c`, `home_ui.c` | The AUDIO tab and the HOME menu |
| `mcu/tests/host/` | Tests that run on a PC (CMake) |
| `fpga/esp32t/` | FPGA design for the GW5A-25A; builds with Gowin EDA (`build_evt1_x2.bat`; Gowin's tools need a free license from Gowin) |
| `installer/` | The Windows installer from the release zip |
| `docs/DEV_NOTES.md` | How everything works and why: the development log, with console commands and the FPGA changes |

## Sending changes back

Pull requests are welcome: bug fixes, support for more headphones, new features. Say what you changed and how you tested it on a Chromatic, and include a serial log when it's about audio or Bluetooth. If you'd rather keep your own fork, that's fine too: a link back in your README helps people find the family tree.
