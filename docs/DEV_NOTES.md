> **Development log.** These are the notes kept while the mod was built, in order. The early sections describe
> stages that were later replaced (for example "Part 1 does not send game audio"); the later sections are current.
> For installing and testing, see the [README](../README.md) and [TESTING.md](../TESTING.md).

# ChroMagic audio mod — Part 1: Bluetooth headphones + MP3 player

This adds an **AUDIO** tab to the ChroMagic 1.0.1 menu (to the right of BACKUPS) with:

- **Bluetooth headphones**, designed around AirPods 4 ANC (any A2DP headphones should work). Pair once; they reconnect when you turn Bluetooth on.
- **MP3 player** for files in a `MUSIC` folder on the SD card, streamed to the headphones.
- AirPods press = play/pause. Volume is set in the menu.

**Part 1 does not send game audio to the headphones yet**, and music plays only over Bluetooth (not the speaker). Both need an FPGA change; that's Part 2.

> **Status: written but never compiled with ESP-IDF or run on a Chromatic.** The new C files pass a syntax/type check against stand-in headers, the ESP-IDF Bluetooth API names were checked against Espressif's 5.3 docs, and the resampler has a passing unit test. Expect to fix a few build errors on first compile. Send them to me and I'll fix them.

---

## What changed

| File | What |
|---|---|
| `mcu/main/bt_audio.c/.h` | Bluetooth: on-demand start/stop, scanning, pairing, auto-reconnect, A2DP streaming, AVRCP play/pause, idle auto-off |
| `mcu/main/music_player.c/.h` | MP3 folder browsing, decoding (minimp3), playlist, pause/next/previous |
| `mcu/main/audio_out.c/.h` | Buffer between the player and Bluetooth, volume |
| `mcu/main/resampler.c/.h` | 32/44.1/48 kHz → 44.1 kHz conversion |
| `mcu/main/audio_backend.c/.h` | Wires the pieces to the menu |
| `mcu/components/osd/system/audio_ui.c/.h` | The AUDIO tab screens |
| `mcu/components/menu_mgr/*` | New tab ID, tab button, "AUDIO" title bitmap |
| `mcu/components/osd/osd_default.c` | Registers the tab |
| `mcu/main/sd_card.c/.h` | **Shared SD mount** (reference counted) so music doesn't block game saves |
| `mcu/main/main.c` | Starts the audio code (non-fatal if it fails) |
| `mcu/components/minimp3/` | Wrapper for the minimp3 decoder (you add `minimp3.h`) |
| `mcu/sdkconfig.defaults` | Classic Bluetooth + A2DP on, BLE off, custom partition table |
| `mcu/partitions.csv` | 3 MB app slot (was 1 MB); NVS unchanged |

The FPGA is **not** changed in Part 1.

---

## Battery behaviour

- Bluetooth is **off at every boot** and draws nothing until you turn it on.
- While Bluetooth is on, the ESP32 can't use its normal light sleep, so battery drains faster. How much faster is something to measure (see the test plan).
- The audio stream pauses 4 s after music stops, so the AirPods and the encoder go idle.
- Bluetooth **turns itself off after 3 minutes** with nothing playing.
- A paused player frees its memory after 5 minutes with no headphones.

Timings are constants at the top of `bt_audio.c` and `music_player.c`.

---

## 1. Set up the tools

1. Install **ESP-IDF v5.3** (the project's lock file says 5.3.0). Use Espressif's installer on Windows, or on macOS/Linux:
   ```
   git clone -b v5.3 --recursive https://github.com/espressif/esp-idf.git
   cd esp-idf && ./install.sh esp32 && . ./export.sh
   ```
2. Download **`minimp3.h`** from https://github.com/lieff/minimp3 (one file, public domain) and put it in
   `mcu/components/minimp3/minimp3.h`. The build stops with a clear message if it's missing.

## 2. Build

```
cd mcu
rm -f sdkconfig            # important: forces the new defaults (Bluetooth, partitions) to apply
idf.py set-target esp32
idf.py build
idf.py size                # note the "Total sizes" / DRAM numbers and send them to me
```

## 3. Flash

The app no longer fits in the old 1 MB slot, so **the partition table has to be written too**. ChroMagician's firmware installer most likely only writes the app, so flash with ESP-IDF:

1. Install ChroMagic 1.0.1 with ChroMagician as usual (this sets the right FPGA image, 18.38).
2. Close ChroMagician and MR Updater, keep the Chromatic on and plugged in over USB.
3. Find its serial port (the one MR Updater uses: `COM…` on Windows, `/dev/tty.usbmodem…` on macOS, `/dev/ttyACM…` on Linux), then:
   ```
   idf.py -p PORT flash
   ```
   If it can't connect, try a slower speed: `idf.py -p PORT -b 115200 flash`.

The Chromatic's FPGA passes the serial port's DTR/RTS lines to the ESP32's reset and boot pins in the standard ESP32 auto-reset arrangement, so `idf.py flash` should be able to put it in download mode by itself.

**Going back:** MR Updater or ChroMagician can reinstall stock/ChroMagic firmware at any time. The new partition table can stay; a 1 MB app runs fine in the 3 MB slot. Your settings (NVS) are in the same place, so they survive.

## 4. Watch the console (optional but very useful)

`idf.py -p PORT monitor` gives the `mcu>` console. Logs are turned off in this firmware, but these commands print status:

| Command | Does |
|---|---|
| `bt on` / `bt off` | Turn Bluetooth on/off |
| `bt scan` then `bt status` | Search; lists found devices by index |
| `bt pair 0` | Pair with found device 0 |
| `bt connect` / `bt disconnect` / `bt forget` | Saved-headphones control |
| `music ls`, `music cd N`, `music up` | Browse `/sdcard/MUSIC` |
| `music play N` | Play file N (and the rest of the folder) |
| `music pause` / `resume` / `next` / `prev` / `stop` | Playback |
| `music vol 0-16` | Volume |
| `music status` | State + **free heap, minimum heap, largest free block, buffer underruns** |

---

## 5. Test plan

Put a few MP3s in a folder called `MUSIC` at the top of the SD card (subfolders are fine).

**A. Nothing broken**
- [ ] Boots, games run from cartridge and from BACKUPS, saves still write (play a game with saves from BACKUPS, save, power-cycle, check).
- [ ] Menu: Left/Right goes through all tabs; AUDIO comes after BACKUPS; the tab button and "AUDIO" title look right.
- [ ] `music status` right after boot: write down `heap_free` and `heap_min`.

**B. Pairing AirPods**
- [ ] AUDIO → PAIR NEW. Put the AirPods in the case, lid open, hold the back button until the light flashes white.
- [ ] They appear in the list (name may show as "DEVICE xx:xx:xx" on some headphones). A → HEADPHONES shows CONNECTING, then CONNECTED.
- [ ] Note: if your iPhone is nearby and grabs the AirPods, turn its Bluetooth off for this test.

**C. Music**
- [ ] MUSIC → pick a file → plays in the AirPods. Hint line shows `> TITLE 0:12`.
- [ ] Next track, pause/resume from the menu, AirPods press pauses/resumes.
- [ ] Volume 0–16 works.
- [ ] Try a 48 kHz file, a mono file, a file with album art. Sound right, no chipmunk/slow-mo.
- [ ] Play for 10+ minutes while playing a game. Any dropouts? Check `underruns` in `music status`.

**D. Reconnect & power**
- [ ] Turn Bluetooth off and on → reconnects to the saved AirPods automatically.
- [ ] Put the AirPods in the case mid-song → music carries on through the speaker (if the AirPods paused it when they left your ears, that pause is undone when they disconnect within 20 s). Reconnect → it moves back to the AirPods.
- [ ] Leave it idle with nothing playing: Bluetooth turns off after ~3 min (BLUETOOTH row shows OFF).
- [ ] FORGET → press A twice → saved headphones cleared.

**E. Memory (most likely problem area)**
- [ ] `music status` while playing: `heap_free`, `heap_min`, `heap_largest`. If anything fails with "NOT ENOUGH MEMORY" or crashes, send me these numbers plus the `idf.py size` output.

**F. Battery**
- [ ] Same game, full batteries: time with Bluetooth off vs. Bluetooth streaming music. This tells us the real cost.

---

## Known limits / things to tune

- **RAM is tight.** The screen buffer and LVGL memory were moved from static RAM to the heap so the Bluetooth reservation fits. Turning on Bluetooth in the build reserves some RAM for the radio even while it's off (the BLE part is given back at boot). The player needs ~50 KB while playing. If something runs out, the knobs are: `kBufferBytes` in `audio_out.c` (24 KB), `kInBufBytes` in `music_player.c`, (`CONFIG_BTDM_CTRL_BR_EDR_MAX_ACL_CONN` must stay 2: with 1, every outgoing connect fails).
- **Bluetooth lag** is ~150–250 ms. That's fine for music, but noticeable for game audio in Part 2.
- Only one pair of headphones is remembered.
- The menu font is ASCII-only; other characters show as `?`.

# Part 2: speaker music and game sound in the headphones

> **Status: written and checked on a PC, never built or run.** The FPGA part has never been through Gowin's compiler; its logic was checked cycle by cycle in a model, including the ESP32 sampling up to 3 clocks late. The ESP32 part passes a type check, and its mixer and the 43.7 kHz conversion pass PC tests.

## What it adds

- **Music through the speaker and wired headphones** when no Bluetooth headphones are in use (Bluetooth off, or nothing paired). With Bluetooth on and headphones saved, songs still wait for the headphones, as in Part 1.
- **Game sound in the Bluetooth headphones.** AUDIO → **GAME SOUND**: `HEADPHONES` (default) sends it to the headphones and mutes the speaker while they're connected; `SPEAKER` keeps it on the speaker. Expect ~150–250 ms of lag, which is Bluetooth itself.
- **Volume:** the wheel is the volume for everything, speaker or headphones. (Part 2 had a separate MUSIC VOL for music next to the game; Part 3 removed it, so the wheel is the only volume control and music plays at full level.)
- With the stock 18.38 FPGA everything from Part 1 still works, and GAME SOUND says it needs the FPGA update.

## How it works

The FPGA becomes the clock master of the four spare "I2S" pins to the ESP32, running at 43,690.67 Hz, which is exactly a third of the speaker chip's rate:

- **FPGA → ESP32:** game sound, before the volume and mute. The ESP32 converts it to 44.1 kHz and mixes it with music for Bluetooth.
- **ESP32 → FPGA:** music. The FPGA steps it up to the speaker rate and mixes it with the game, clipping instead of wrapping around if the sum is too loud.

Two unused bits of the control word the ESP32 already sends turn the link on (bit 15) and into test mode (bit 8). The stock ESP32 firmware leaves both at 0, so the new FPGA behaves like 18.38 with it. The FPGA reports version **18.39**.

| File | What |
|---|---|
| `fpga/esp32t/src/rtl/BSP/esp_audio_link.v` | New: the link (I2S master, averaging, interpolation, test mode) |
| `fpga/esp32t/src/rtl/BSP/aud_system_top.v` | Mixes music in, with clipping |
| `fpga/esp32t/src/top.v` | The pins become the link; `I2S_BCLK` no longer carries the unused "menu closed" flag |
| `fpga/esp32t/src/board/evt1_x2/evt1_x2.cst` | Pin settings; the music input is pulled down |
| `fpga/esp32t/src/rtl/BSP/system_monitor.sv` | Version 18.39 |
| `fpga/esp32t/build.tcl`, `evt1_x2.gprj` | Add the new file |
| `fpga/esp32t/sim/esp_audio_link_tb.sv` | Testbench (Icarus Verilog), optional |
| `mcu/main/fpga_audio.c/.h` | New: the ESP32 side of the link and `audio linktest` |
| `mcu/main/audio_out.c/.h` | Music to the speaker or to Bluetooth; game + music mixer for Bluetooth |
| `mcu/main/audio_backend.c/.h` | Picks speaker or Bluetooth, mutes the speaker, `audio` console command |
| `mcu/main/music_player.c` | Converts to whichever rate the output uses |
| `mcu/main/fpga_tx.c`, `fpga_rx.c` | Control-word bits; FPGA version hook |
| `mcu/components/osd/system/audio_ui.c/.h` | GAME SOUND row, MUSIC VOL |

## P1. Build the FPGA

1. Install **Gowin EDA Standard** (the Education edition can't build for this chip) and point it at your license file.
2. In `fpga\esp32t\build_evt1_x2.bat`, change the first line to where your `gw_sh.exe` is (e.g. `C:\Gowin\Gowin_V1.9.xx_x64\IDE\bin\gw_sh.exe`).
3. In a command prompt in `fpga\esp32t`, run `build_evt1_x2.bat`. The bitstream (`evt1_x2_v07.fs`) lands in `build\`.
4. This is the module's first compile, so errors are possible. Send me the error lines. Also send any **timing** warnings for `gClk`.

## P2. Load it temporarily

Load the `.fs` into the FPGA's **SRAM**, not its flash. Use the same openFPGALoader setup ChroMagician uses (`--cable gwu2x`), **without** `-f`/`--write-flash`:

```
openFPGALoader --cable gwu2x build\evt1_x2_v07.fs
```

This lasts until the Chromatic is switched off. Turning it off and on goes back to the installed 18.38, so a bad build can't brick anything. Installing it permanently comes after it passes the tests.

## P3. Flash the ESP32

`sdkconfig.defaults` didn't change, so the usual is enough:

```
cd mcu
idf.py build
idf.py -p COM4 flash monitor
```

## P4. Test, in this order

Load the FPGA (P2) after the ESP32 has booted, then **open the menu once**. That's when the FPGA reports its version. The console should print `AUDIO FPGA 18.39: speaker link available`.

1. [ ] `audio status`: the link is available.
2. [ ] `audio linktest`: it ends with `PASSED`, and the format it found is saved. If it fails, send me the whole output. It tries all four ESP32 data formats in both directions.
3. [ ] Bluetooth off, play a song: it comes out of the speaker. Try wired headphones too. The wheel changes the volume.
4. [ ] Play a game with music on the speaker (MUTE GAME off). Both are heard.
5. [ ] Bluetooth on, AirPods connected, GAME SOUND = HEADPHONES. Game sound is in the AirPods and the speaker is silent.
6. [ ] Music and game together in the AirPods. The wheel changes the AirPods volume.
7. [ ] GAME SOUND = SPEAKER: the game is on the speaker and music is in the AirPods.
8. [ ] AirPods into the case while gaming: the speaker comes back within about a second, and music pauses.
9. [ ] Power off and on (back to FPGA 18.38): Part 1 still works, and GAME SOUND says it needs the update.
10. [ ] Battery: an hour of gaming with game sound in the AirPods, compared with Part 1. Game sound keeps Bluetooth streaming the whole time.

| Command | Does |
|---|---|
| `audio status` | Link available, where music is going, whether each direction of the link is running, speaker muted, GAME SOUND setting |
| `audio linktest` | Checks the link both ways and saves the data format that works |

# Part 3: music mode, shuffle, playlists, lock

ESP32 only: no FPGA change, so this works with the stock FPGA (18.38) too, just without Part 2's speaker music. Flash it exactly like P3 above.

## What it adds

- **MUSIC MODE** (AUDIO > MUSIC MODE, or START on the AUDIO list): a full-screen player. Picking a song from MUSIC or a playlist opens it too.

  | Button | Does |
  |---|---|
  | A | Play / pause (when nothing is playing: pick music) |
  | LEFT / RIGHT | Previous / next song (LEFT restarts the song if it's past 3 seconds) |
  | UP / DOWN | Nothing (the wheel is the volume) |
  | START | Shuffle on / off |
  | SELECT | Screen off. Any button turns it back on. |
  | B | Back to where you were |
  | Hold SELECT + START for 3 seconds | Lock / unlock |

- **Lock.** Every button does nothing except the volume wheel and the unlock hold. SELECT can still turn the screen off, but not on. The MENU button closes the menu by itself, in the FPGA, so if it gets pressed while locked the ESP32 opens the menu again after about half a second. Locking works from any AUDIO screen and jumps to MUSIC MODE. Switching the Chromatic off clears the lock.
- **Screen off.** The backlight goes to its lowest level and the screen shows black. Your brightness setting isn't changed. Closing the menu (when not locked) turns the screen back on.
- **SHUFFLE ALL** (AUDIO > SHUFFLE ALL): every MP3 in every folder under MUSIC, in random order, without repeats until all have played. It turns SHUFFLE on. It reads all the folders first, which takes a moment with a big library. Up to 256 folders.
- **One volume control.** MUSIC VOL is gone: the wheel sets the volume of everything and music always plays at full level.
- **Wheel and Bluetooth headphones while the menu is closed.** The stock FPGA only tells the ESP32 where the wheel is while the menu is open, so with the menu closed (in a game) the AirPods volume caught up only when the menu opened. The Part 2 FPGA build now also reports the wheel whenever it moves (`system_monitor.sv`, a few cells). Until that FPGA is loaded, the wheel changes the AirPods volume live only while the menu (e.g. MUSIC MODE) is open.
- **SHUFFLE** (AUDIO > SHUFFLE, or START in MUSIC MODE). It is remembered across power-offs. Turning it on mid-song keeps that song playing and shuffles the rest.
- **Playlists** (AUDIO > PLAYLISTS):
  - **+ NEW PLAYLIST** makes "PLAYLIST 1", "PLAYLIST 2", and so on.
  - To add songs, open MUSIC, highlight a song and press START, then pick a playlist (or make a new one). START on a folder adds every song directly inside it. Songs already in the playlist are skipped.
  - In a playlist: PLAY ALL, RENAME (UP/DOWN picks a letter, LEFT/RIGHT moves, START erases, A saves), A on a song plays from there, and START on a song twice removes it.
  - In the playlist list, START twice on a playlist deletes it.
  - They're saved as standard `.m3u8` files in a `PLAYLISTS` folder on the SD card (up to 32 playlists of 256 songs). Computer music players can open them, and playlists made on a computer work too (`.m3u` or `.m3u8`, with the songs under `MUSIC`).
- **MUTE GAME** (AUDIO > MUTE GAME, on by default and remembered). While a song plays in the headphones the game is silent, on the speaker and in the headphones. Pause or stop the music and the game comes back within a quarter second. The volume wheel keeps working as before. With music on the speaker (no headphones) it needs the FPGA's game-control packet (see "Part 3.1" below).
- **Text.** Curly apostrophes (’), quotes, dashes, "…" and accented letters in song, folder and game names now show as plain letters ("DON'T", "BEYONCE") instead of `?`. The fonts already had every keyboard symbol; the `?` came from these characters. The BACKUPS game list uses this too. Characters with no close match, such as Japanese, still show as `?`.

## Test

1. [ ] A song with ’ or é in its name shows correctly in MUSIC and MUSIC MODE.
2. [ ] Pick a song: MUSIC MODE opens. A, LEFT, RIGHT, UP, DOWN, START and B do what the table says.
3. [ ] SELECT: the screen goes dark. Any button wakes it, and that press does nothing else.
4. [ ] Hold SELECT + START: "KEEP HOLDING: LOCK IN 3, 2, 1", then LOCKED. Every button now does nothing; the wheel still changes the volume.
5. [ ] While locked, press MENU: the game shows for a moment, then MUSIC MODE comes back.
6. [ ] Lock, SELECT (screen off), then press buttons: the screen stays dark. Hold SELECT + START: unlocked and the screen is back on.
7. [ ] SHUFFLE ALL: songs come from different folders, and the count ("1/250") is the whole library.
8. [ ] SHUFFLE on: the order is random and "3/12" counts up in the shuffled order. Power off and on: still on.
9. [ ] Make a playlist, add a song and a folder, rename it, play it, remove a song, delete it. Check the `.m3u8` on a computer.
10. [ ] MUTE GAME on, AirPods connected: start a game, then play a song. The game goes quiet. Pause: the game is back. Try both GAME SOUND settings. The wheel still changes the volume.
11. [ ] Jog test: lock with the screen off and the Chromatic in a pocket for a few songs.

| Command | Does |
|---|---|
| `music shuffle on` / `off` | Shuffle |
| `music all` | SHUFFLE ALL |
| `audio status` | Now also shows `mute_game` (the setting) and `game_muted_now` |
| `music status` | Now also shows the folder or playlist playing (`source`) and `shuffle` |
| `playlist ls` / `playlist show N` | List playlists / the songs in one |


# Part 3.1: speaker buffering, game control, audio logging

The FPGA build from Dec 9 (built with Gowin 1.9.12 after the place-and-route crash fix) adds packet **0x11, game control**: bit 0 mutes the game's sound everywhere (speaker, headphone jack, the feed to the ESP32) while music from the ESP32 keeps playing; bit 1 pauses the game core (cartridge or SD) and mutes it. FPGAs without it ignore the packet.

**PnR crash fix (in `evt1_x2.sdc`):** the `clk24p` constraint pointed at a USB PLL output that is turned off (`CLKOUT2_EN = "FALSE"`), and that crashed Gowin 1.9.12's place-and-route (access violation). It is commented out. `aud_shift_clk` is now constrained on `ESP_BOOT_DELAY_COUNTER_0_s0/Q`, the flop synthesis merges with gClkHalf. `// USB Clocks` became `# USB Clocks`. Result: 23026/23040 logic cells (100%), no negative slack on any clock.

ESP32 side:
- **Speaker music is buffered.** Before, music went straight into the I2S DMA, which holds only ~22 ms, so any decoder or SD card hiccup made it choppy. Now it goes through the music ring (up to 93 ms when there is spare IRAM), and a feeder task (`spk_tx`, priority 6) moves it to the DMA. The rate conversion was already there: music is resampled to the link's 43,690.67 Hz for the speaker, and game audio from the link to 44.1 kHz for Bluetooth.
- **MUTE GAME on the speaker** sends game-control bit 0 while music plays (any output).
- **The game pauses** (bit 1) while MUSIC MODE is on screen and while locked. It resumes when you leave MUSIC MODE or close the menu (when not locked).
- **Bigger rings** when IRAM allows: the music and game rings try 4096 frames (93 ms), then 2048 (46 ms) in IRAM, then 1024 in RAM. The size is printed at first use (`AUDIO music buffer: ...`).
- **Logging** (`music debug on`), every 3 s:
  - `AUDIO game: in=… dropped=… mixed=… refills=… lowest=… fill=…`: game frames received from the FPGA, dropped because the buffer was full, and sent to Bluetooth; how often the buffer ran low and had to refill; and the lowest fill seen.
  - `AUDIO speaker: sent=… dry=… fill=…`: frames sent to the FPGA (131072 per 3 s is real time), and how often it ran dry.
  - The existing `AUDIO level:` line's "3000 ms sent in N ms" shows how fast Bluetooth pulls audio.
- `audio status` shows `game_control` (the bits last sent).

### Bluetooth game audio cutting out after 1-2 s (open)
The cause isn't known yet; the logging above is for finding it. To capture it:
1. Load the new FPGA, flash this firmware, open the monitor.
2. `music debug on`.
3. AirPods connected, GAME SOUND = HEADPHONES, music stopped. Start a game and let it cut out.
4. Wait about 10 s, then send the log, plus `audio status` and `bt status`.

## Installing the FPGA permanently

Gowin's `programmer_cli` can load the FPGA's SRAM through the Chromatic's cable, but it can't reach the flash chip ("spi flash not found"). Use the openFPGALoader that comes with ChroMagician, with `-f` (write to flash). Close the ESP monitor and ChroMagician first:

```
& "%LOCALAPPDATA%\Programs\ChroMagician\app\firmware\tools\openFPGALoader.exe" --cable gwu2x -f fpga\esp32t\build\evt1_x2_v07.fs
```

The flash is a Winbond W25Q32. Power-cycle afterwards. FPGA 18.40 was installed this way on 2026-12-15.

## HOME (boot menu)

- Menu: PLAY CARTRIDGE, SD GAMES, MUSIC MODE, SETTINGS, BOOT MENU: ON|OFF. EXIT GAME (in BACKUPS) leaves an SD or cartridge game for HOME.
- HOME runs a tiny built-in ROM (`mcu/main/home_rom.h`, part of the firmware since 0.3; before that it was written to the SD card as `CHROMAGIC/HOME.GB`, which is no longer used), because the menu is drawn into the game's picture. The ROM must never switch the LCD off: version 1 did, and it left the screen controller stuck (green lines, flicker) until the battery was pulled.
- When ChroMagician mode ends, HOME comes up instead of the cartridge starting by itself (unless the cartridge was running and BOOT MENU is off). The game is held (packet 0x11 bit 1) until then.
- With BOOT MENU on, FPGA 18.40+ holds the game at power-on (packet 0x11 bit 1, released after 4 s if the ESP never answers).
- PLAY CARTRIDGE waits for A to be released before closing the menu: the FPGA ignores a MENU toggle while another button is held.

## Tags, track order and characters

- **Tags.** `main/id3.c` reads ID3v2.2/2.3/2.4 (UTF-16, UTF-8, Latin-1; whole-tag and per-frame unsynchronisation; album art skipped) and ID3v1. Text marked Latin-1 that is really Shift-JIS, EUC-KR/CP949 or Windows-1252 (common in older Japanese and Korean files) is recognised and converted: Shift-JIS needs kana or neighbouring kanji, Korean needs an EUC-KR syllable, so Western tags with curly apostrophes stay Western. Tables: `main/legacy_cjk_tables.h` (from `tools/gen_legacy_cjk.py`).
- **Order.** Opening a folder reads every song's tags. Folders come first, then songs by album, disc and track number. Untagged songs come after those, in natural name order ("2" before "10"). Playing a song queues the folder in that order. The log prints `MUSIC tags: … ms`.
- **Where names show.** The song lists, playlists, MUSIC MODE (title, artist, album, source) and the SD games list. Lists show the tag title, or the file name without its extension.
- **Font.** `components/fonts/fusion10.c` is Fusion Pixel 10px (OFL, see `LICENSE-fusion-pixel`), about 25,000 characters: Latin with accents, Greek, Cyrillic, punctuation and symbols, kana, kanji, Hangul and full-width forms. It is built from the BDF by `tools/bdf_to_lvgl.py`. Menu text (settings, hints) stays in the small capitals font.
- **Host tests.** `tests/host`: `id3_test` checks tags and encodings; `music_ui_test` renders the music screens (set `CHROMATIC_TEST_RENDER_DIR` for PPMs).
- **Memory.** A folder's list costs 24 bytes per entry plus its names and titles, packed into 2 KB chunks: no allocation per string, and nothing is copied to grow. Albums are sorted by a key (first 8 letters plus a hash), so no album names are stored. Titles are left out (file names shown) when free RAM is under 24 KB. With the menu closed for 3 seconds (playing a game), the song list and the playlist's titles are freed. They are read again, cursor kept, when the menu shows them. Per song change, playback reads the tags with about 1 KB for a moment.

## Stopping music, restarts, playlist names

- **STOP MUSIC** (AUDIO menu row; DOWN in MUSIC MODE) ends the music. Game sound goes back to normal: MUTE GAME lets go, and the speaker link closes 3 s later.
- **Speaker music fades out** (64 samples down to 1) whenever it stops coming: pause, stop, between songs, an underrun. The FPGA holds the last sample it got (it ignores silent frames), and without the fade that held sample was a constant offset added to the game, which distorted it (the mixer no longer saturates).
- **Restarts.** The ESP32 prints why it started (`BOOT ESP32 start: …`). The boot menu takes over only after a real power-on. After a crash or software restart the FPGA and the game kept running, so HOME leaves them alone.
- **Playlist names** can use any printable ASCII, < > ? : / * " included. FAT can't hold those in a file name, so the file uses their full-width twins (＜ ＞ ？ …), and the menu shows the plain ones.
- **Bluetooth off crashed** (btc_a2dp_cb_handler, LoadProhibited at 0xc): AVRCP's close event goes through A2DP's state, and it arrived after A2DP had freed it. Turning off now waits for A2DP and AVRCP to close (up to 2.5 s; the log says `BT off: a2dp closed, remote control closed`), then leaves 0.5 s after each deinit.
- **Album folders** show their songs' album name (when their first songs agree), so "Formula of Love: O+T=<3" shows as itself though Windows can't name a folder that.
- **Look-alike characters.** Names map characters the font lacks onto ones it has: ‹ ˂ ᐸ ❮ ﹤ show as <, their mirror images as >, and ꞉ ⧸ as : and /. Download tools put these in place of < > : / (which Windows forbids in file names). Emoji hearts show as ♥. Invisible marks (joiners, variation selectors, direction marks) are dropped instead of showing as boxes.
- **Game sound over Bluetooth after music.** The music buffer keeps the IRAM block once used, so the game buffer fell back to 23 ms of RAM, and game audio waited for that ring to be completely full before playing: frames dropped, constant refills, garbled. Now a RAM ring is twice the size when over 48 KB is free, and the game starts at half full at most.
- **Game sound over Bluetooth after music, part 2.** With an MP3 paused (headphones disconnected mid-song, then reconnected), the decoder still holds its memory, so the larger RAM ring above didn't fit and the game got 23 ms again: warped game sound, only over Bluetooth. There is IRAM for one big ring only, so while music isn't playing the music ring's IRAM is now lent to the game (`AUDIO game buffer: 92 ms in IRAM (lent by the music player)`). When music plays again it takes the buffer back and the game moves to a RAM ring (`music took its buffer back`); when game sound stops, the buffer goes back to music.
- **Cart link timeouts** (`CARTLINK_RESPONSE_TIMEOUT op=7`, `VIRTUAL_CART_SAVE=DEFERRED`) showed up in that same state. After a failed transaction the log now has a `CARTLINK_DIAG` line (at most every 5 s): bytes waiting in the UART driver (some: the FPGA answered but the ESP32 didn't read it; none: the FPGA didn't answer), the music/Bluetooth/game sound state, buffers and free memory.
- **Headphones disconnecting mid-song** no longer pause the music: it carries on through the speaker (log: `AUDIO headphones gone: music continues on the speaker`) and moves back to the headphones when they reconnect. The player already follows the output's rate (44.1 kHz Bluetooth, 43.69 kHz speaker link) mid-song.
- **Pauses from the AirPods just before they disconnect are ignored.** AirPods pause when they leave your ears and disconnect when they go in the case. If the headphones paused the music and then disconnect within 20 s, the music resumes on the speaker (log: `AUDIO headphones paused, then disconnected: music continues on the speaker`). Not when you turned Bluetooth off, disconnected or forgot the headphones yourself in the settings: then the pause stays.
- **Squeezing the AirPods resumes paused music.** While the music is paused, game sound keeps the Bluetooth stream going, so the AirPods think something is playing and send "pause" again on the next squeeze. A pause while the music is already paused now resumes it.
- **Game sound warped after pausing music over Bluetooth.** A song picked while the player was paused starts without the player's start-up hook, so with MUTE GAME on the game sound wasn't parked: music took its buffer back and the game kept running, muted, on a small RAM buffer, which warped once the pause unmuted it. Now the routing parks game sound whenever music plays with MUTE GAME on, and whenever the music has been paused or stopped for 1.5 s while game sound runs on a small RAM buffer, it moves to the music's IRAM buffer (`AudioOut_UpgradeGame`).
- **Several saved Bluetooth devices** (v0.2). Up to 6 (headphones, speakers, car stereo), most recently used first, in NVS key `bt_devs` (the current one is also kept in `bt_addr`/`bt_name`, where older versions look; an older single saved device is moved into the list on first boot). Any saved device may connect to the Chromatic; the one that does becomes the current one. The automatic reconnect tries them in turn, current first. AUDIO > SAVED DEVICES lists them: A connects (dropping the one connected now), START twice forgets one. Console: `bt use <n>`, `bt forget <n>`, saved list in `bt status`. The root row HEADPHONES is now DEVICE.
- **Skimming in MUSIC MODE** (v0.2). LEFT/RIGHT tapped: previous/next song as before; held (450 ms): skims 10 s a step every 350 ms, 30 s after 2.5 s. `MusicPlayer_Seek(seconds)` (console-free; works while paused, staying paused). The player seeks by byte position: audio starts after the ID3v2 tag and ends before an ID3v1 tag; bytes per second from the Xing/Info or VBRI header's frame count (VBR), else the average bitrate decoded so far, else the first frame's bitrate (CBR). Past the end goes to the next song. MUSIC MODE shows elapsed/length (`Duration_s`: from the header, or the file size at the first frame's bitrate, refined every 10 s for VBR files without a header).

# Version 0.3

The FPGA file and the ESP32 firmware belong together: 0.3 needs FPGA 18.52. The ESP32 reads the FPGA's version and turns newer features on only if they're there.

## FPGA versions

| Version | What it added |
|---|---|
| 18.43 | SD games: each line of game memory is read from the PSRAM twice, compared, and read again if the two differ (`virtual_cart_cache.sv`) |
| 18.44 | SD games keep exact time (`speedcontrol.vhd`, see below) |
| 18.45 | A smaller sound filter (`audio_filter_deterministic.sv`), to make room |
| 18.46 | Music in the USB webcam's sound (`webcam_mix.v`) |
| 18.47 | Fixes for SD games: the picture shifting, and the pause while a save was copied |
| 18.48 | SAVING / SAVED message over the game (`overlaySaving.v`, packet 0x11 bits 5 and 6); the menu keeps up with double speed SD games |
| 18.49 | The headphone jack is reported while the menu is closed too (for Auto-Pause) |
| 18.50 | Louder music on the speaker and wired headphones; the webcam mix expects it |
| 18.51 | Newer boards: cartridge slot power (`cart_slot_power.sv`), link cable, slow charging |
| 18.52 | Newer boards: charging speed by battery temperature, screen dark when switched off. All boards: screen setup timing |
| 18.53 | The charger's 40-second watchdog is on again while running from the battery (`polling_master.v`) |

The FPGA is about 99 % full, so anything new needs room made first.

## SD games: the freeze

Super Mario Land 2 from the SD card could freeze, with the screen fading. The PSRAM controller finds the start of a burst from the strobe, and now and then a whole burst lands one word late. In video that is a few misplaced pixels; in a game it is wrong code. Lines used to be handed to the CPU while they were still arriving. Now a line is used only once it is complete and two reads of it agreed. `fpgarxtrace` and the log show how often a line was read again.

Reading twice takes longer, so when the next byte isn't there yet the whole core (CPU, video, sound, timers) stands still together, and then runs slightly faster until the time is made up. The game can't tell, and its speed stays exact.

## Saving

Some games use their save memory as working memory and write to it all the time, so a copy made while they run is never consistent. After a few tries `virtual_cart.c` treats such a game as busy: it copies the memory without pausing the game, reads it again, and accepts the copy if only working memory changed. It also looks at the memory in between, to notice when the game really saves. The old save file stays until the new one is complete and checked.

## Newer boards

Newer Chromatics have a power switch and a level shifter for the cartridge slot, both controlled by the FPGA (`VERSION_DET` is low on them). Without 18.51 or later their slot is dead. Bit 13 of the version message says which board it is. **Don't put an older FPGA file on a newer board.**

## Menu languages

The code keeps the English text; `Lang` looks up the translation. The translations are in `mcu/tools/languages/`, one file for each language: the English text on a line, the translation on the next line after a tab. After changing one, run `python mcu/tools/make_languages.py`, which checks them and writes `components/common/lang_table.c`. START, SELECT, MENU, A and B stay as they are printed on the Chromatic. The menu is 160 pixels wide, so keep translations short.

The language is saved by its number: add new ones only at the end of the list in `lang.h`.

## Checking which board and FPGA file

`fpgarxtrace` on the console shows the FPGA's version message, which is only sent while the menu is open: `8f0602` and then 16 bits (bits 0-5 major, 6-11 minor, bit 13 newer board). The installer's `check-chromatic.ps1` reads the same.

# Version 0.4

Only the ESP32 firmware changed: 0.4 uses the same FPGA 18.52 as 0.3. The version shown under SYSTEM > Firmware and About is in `mcu/components/common/bluetunes_version.h`.

## Music library

`main/library.c` reads every MP3's tags once and keeps them, sorted, in an index file on the SD card (`MUSIC/.library1.bin`). RAM is short, so nothing the size of the library is held in it: sorting is done in pieces on the card. Up to 65,535 songs. The first time a list is opened after a start (or after files changed over USB), names, sizes and dates are compared with the index, and only new or changed songs are read again. A song replaced by one with the same name, size and date keeps its old tags.

A list, album or group plays as a stretch of one of the sorted lists (`LibraryQueue_t`), so the player doesn't need the songs in memory either.

## Artists by last name

What decides, in this order: START on the artist (saved in `MUSIC/artists.txt` on the card), the song's own sort tag, the built-in list, a guess from the first name and typical band words (`main/artist_sort.c`). The built-in list is `mcu/tools/artists/artists.txt`, one `person: Name` or `band: Name` a line. Lines from someone's own `artists.txt` can be copied there. After a change, run `python mcu/tools/make_artist_table.py`.

## Song Quiz and Repeat

(Since 0.5 Song Quiz is under SYSTEM > Extras > Games.)

`main/song_quiz.c` has the rules and picks the songs from the index, `components/osd/system/quiz_ui.c` draws it, and `MusicPlayer_PlayClip` in `main/music_player.c` plays from somewhere in a song, skipping quiet spots. The timer starts when the clip is heard. An interruption (menu closed, headphones gone) pauses the game, and the round goes on with another song. The best score and the Repeat setting are in NVS.

# Version 0.5

Only the ESP32 firmware changed: 0.5 uses the same FPGA 18.52 as 0.3 and 0.4.

## Extras

`components/osd/system/extras.c` has the table of categories (Games, Applications) and what is in them. An entry is an `ExtrasApp_t` (`extras.h`): it covers the whole screen while it's open and gets the button presses. A new game or application is one file and one line in that table. `px_draw.c` has the shared drawing parts. The best scores are in NVS (`high_scores.c`; Song Quiz saves its own).

## The timer's alarm

`Countdown_Poll` (`countdown.c`) runs on every pass of the menu task, so the timer goes on whatever is on the screen. The alarm is a sound of the music player's output (`main/alarm_sound.c`), so it goes where music would go; a playing song is paused. On Bluetooth and wired headphones it has a fixed, moderate level. On the speaker it's higher pitched and much louder: `AudioOut_SetSpeakerAlarm` adds it after the headroom that music gets, just below clipping (`SoundFx_AlarmPeak`). The volume wheel still counts. If the headphones go away while it rings, it moves to the speaker.

# Version 0.6

0.6 has a new FPGA file, 18.53.

## Not turning on until USB is plugged in

With 0.3 to 0.5, a Chromatic with a charged Power Core sometimes stayed off until it was connected to USB. The charger chip (BQ24296M) can cut the battery off (REG07 bit 5). Only USB power, a register write or reset, or its watchdog brings it back, and 18.52 and stock since 18.12 turn the watchdog off. The likely cause is that this bit gets set by accident while switching off, but that isn't proven. Since 18.53 the watchdog is only off while USB power is there, so on battery the chip resets itself after 40 seconds.

If the console is switched off for that long, the charger also goes back to its own charge current (2 A instead of 1 A) until BlueTunes runs again. ModRetro's firmware up to 18.8 did the same.

## Game library

`main/games.c` keeps an index of all SD games on the card (`CHROMAGIC/.games1.bin`), brought up to date in the background while the list is open. Each new game is read once as a whole for its CRC32, which is what the database knows it by. Use `read()` for that, not `fread()`: newlib's `fread` gets 128 bytes at a time from the card, and without a buffer single bytes, so a game took minutes. The log shows a line per game: `GAMES read "file" size=.. ms=.. crc=.. exact / not an exact copy: Title`.

A game that isn't an exact copy is looked up by its file name, and in our own list also by the name inside its header. It gets a title and details, but no language, region or version, and isn't offered for renaming.

`main/game_table.c` looks games up in `main/game_table.inc`, which `python tools/make_game_table.py` writes from:
- `game-database/`: files from libretro-database (names from No-Intro) and two lists from Wikipedia, all CC BY-SA 4.0;
- `mcu/tools/games/games.txt`: our own list, for Chromatic games, homebrew and corrections. How to add a game is explained at its top.

A new table has another `GAME_TABLE_ID`, and all games are then looked up again without reading them again.

## Wrong checksums

The Game Boy doesn't check a game's global checksum, and repros or modified games often have a wrong one. When it doesn't match, the ROM is read a second time, both for a backup (`cart_backup.c`) and when an SD game starts (`ReadAgain` in `virtual_cart.c`). The same twice is accepted. Such a backup is called `NAME (modified)`, so it never replaces the original's backup or save.

The same data twice doesn't prove a backup is right. On MBC5 cartridges the bank's low byte was written to 0x2000 first and the high bit to 0x3000 after it. A repro with a single bank register at 0x2000-0x3fff took the 0 for the high bit as the bank number, so bank 1 came out as a copy of bank 0, both times. `CartMapper_PlanRomBank` now writes 0x3000 first; `cart_mapper_test` covers both kinds of cartridge.

The FPGA captures each cartridge byte into the block memory and into the block's CRC on the same clock edge. When a data line isn't stable at that moment, the two can differ, and the block then fails its check every time it is fetched (`ESP_ERR_INVALID_CRC`). `cart_backup.c` selects and reads such a ROM bank again, up to four times. A save bank is read up to eight times, and after a misread only two reads that agree count. Some cartridges name save memory in their header but seem to have none; then the game is kept without a save ("Game OK, no save"). A failed backup shows the stage, bank, offset and, after SAME (wrong in the FPGA) or DIFF (lost on the way), the byte and bits that differed.
