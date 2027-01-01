# BlueTunes

**Bluetooth headphones and an MP3 player for the [ModRetro Chromatic](https://modretro.com/).**

BlueTunes is a fork of [ChroMagic](https://github.com/cursedtoast2/ChroMagic) 1.0.1 by cursedtoast2, the custom Chromatic firmware for backing up cartridges and playing backups from the SD card. It keeps all of that and adds:

- **Bluetooth headphones.** Pair once, and they reconnect when Bluetooth is on. Several headphones and speakers can be saved. Tested most with AirPods; other Bluetooth headphones (A2DP) should work.
- **Game sound in your headphones**, from cartridges and SD games. The volume wheel sets the headphones' volume.
- **An MP3 player** for songs on the SD card, through the headphones or the speaker, while you play or on its own:
  - browse by artist, album, song, genre, year or folder, read from the songs' tags (ID3), including Japanese, Korean, Chinese and accented characters. Artists are sorted by last name, bands by their own name, and LEFT/RIGHT jumps from letter to letter;
  - albums in track order;
  - shuffle (everything, or just one artist, album, folder, playlist...), repeat (all or one song) and playlists, made on the Chromatic or on a computer;
  - Now Playing: a full-screen player that can turn the screen off and lock the buttons, for listening with the console in your pocket. Hold LEFT/RIGHT to skim through a song;
  - Mute Game (game sound off while music plays), Stop Music (game sound back to normal right away) and Auto-Pause (when headphones are unplugged or disconnect);
  - AirPods squeeze to play and pause.
- **Playback settings:** Sound Check evens out the volume between songs, and between music and game sound; equalizer presets; mono; and playback speed from 0.75x to 1.5x.
- **Your music in your stream:** songs on the speaker or wired headphones are in the USB webcam's sound, together with the game.
- **A game library** for your SD games. BlueTunes knows about 4,600 Game Boy and Game Boy Color games (official ones, Chromatic games and some homebrew) by their contents, not their file names:
  - proper titles in the BACKUPS list, and a page for each game with its maker, year, genre, players, language, region and version (1.0, 1.1...);
  - lists by Game Boy, Game Boy Color, dual mode, Color only, maker, genre, year and number of players, besides your own folders;
  - it can rename files to the games' titles, together with their saves, and move loose games into a `Game Boy (Color)` folder. It always asks first.
- **Safer SD games:** bad memory reads that could freeze a game are caught and read again, saves reach the card within seconds, and a message shows while a save is being written.
- **Extras**, in the SYSTEM tab:
  - Games: Song Quiz (hear a few seconds of one of your songs and pick the right title), Ping-Pong, Bricks, and a High Scores page;
  - Applications: a calculator, a stopwatch with lap times, and a timer with an alarm.
- **17 menu languages:** English, Español, Português, Français, Deutsch, Italiano, Svenska, Polski, Tagalog, Українська, Русский, Ελληνικά, 日本語 (kanji, or kana only), 한국어, 简体中文 and 繁體中文.
- **GB mode:** Color games that also run on the original Game Boy (Pokemon Gold/Silver, Link's Awakening DX...) can start as a Game Boy game, from the SD card (SELECT in BACKUPS) or from a cartridge (Play in GB Mode on HOME).
- **A HOME menu at power-on** (optional): Play Cartridge, SD Games, Now Playing or Settings, plus Exit Game to leave a game without turning the console off. It works without an SD card too.
- **Older and newer Chromatic boards:** newer ones switch the cartridge slot's power and measure the battery's temperature. BlueTunes finds out by itself which one it's on.

> **This is a beta.** It runs on the developer's two Chromatics, and now it needs testers. Read [Testing](#help-test-it) below, and keep backups of your saves.

## What you need

- A ModRetro Chromatic on **stock firmware, ChroMagic or an earlier BlueTunes**: the installer works from any of them. Music, backups and SD games need an SD card in it; the rest works without one.
- A computer with a USB data cable to the Chromatic. On Windows, the installer brings its own flashing tools.
- The Chromatic's USB drivers. If you've ever updated it with ModRetro's MR Updater or used ChroMagician on this computer, you have them; otherwise follow [ModRetro's MR Updater setup](https://support.modretro.com/en_us/chromatic-firmware-updater-ryhoYnzCx).

## Install

BlueTunes has two parts, and the installer writes both: the ESP32 firmware (menus, Bluetooth, music) and FPGA file 18.53 (the game hardware, with the audio link, GB mode, steadier SD games and support for newer boards added). It also writes a new partition table, because BlueTunes doesn't fit in the old 1 MB app slot. Your settings are kept.

**Windows**

1. Download `bluetunes-v0.6.0-beta.zip` from the [latest release](https://github.com/yogurtnight/BlueTunes/releases). Right-click it, choose **Extract All**, and open the extracted folder.
2. Turn the Chromatic on and connect it by USB. Close ChroMagician and MR Updater.
3. Double-click **install-bluetunes.bat** and follow the window. It finds the Chromatic by itself, checks it can reach it before changing anything, then writes the ESP32 firmware and the FPGA file. If Windows shows "Windows protected your PC", click **More info**, then **Run anyway**.
4. When it says **Installed!**, turn the Chromatic off and on with the cable still in, and press MENU. The installer then checks that the new FPGA file is running and shows which board you have. In the menu there's a new **AUDIO** tab after BACKUPS.

**macOS / Linux:** easy installers are being tested and will be added later. If you're comfortable with a terminal, you can already use esptool (`pip install esptool`) and openFPGALoader (ChroMagician's or your own) in the `files` folder of the unzipped download, with your port:
```
esptool.py --chip esp32 --port PORT --baud 460800 --before default_reset --after hard_reset write_flash --flash_mode dio --flash_freq 40m --flash_size 4MB 0x1000 bootloader.bin 0x8000 partition-table.bin 0x10000 bluetunes-mcu.bin
openFPGALoader --cable gwu2x --write-flash --verify --reset bluetunes-fpga-18.53.fs
```

**Updating from an earlier BlueTunes:** run the new installer the same way, and let it finish both parts. Your settings, paired headphones and playlists are kept. (Both parts are new in v0.6: v0.3 to v0.5 have FPGA 18.52.) SYSTEM → Firmware shows which BlueTunes version you have.

**Going back:** open ChroMagician, then **Firmware**, and install ChroMagic: it replaces both parts. For stock firmware, do that first, then install stock with ModRetro's own updater, [MRUpdater](https://support.modretro.com/en_us/chromatic-firmware-updater-ryhoYnzCx). (ChroMagician's own stock install currently stops with "The stock MCU version could not be determined".) Always swap both parts together: with BlueTunes' FPGA but other ESP32 firmware, games start about 4 seconds late; with BlueTunes' ESP32 firmware but another FPGA, there's no game sound or speaker music through the audio link. The bootloader and partition table BlueTunes writes can stay: stock and ChroMagic run normally with them.

**If the screen shows green lines or flickers** after installing, take the batteries out for a minute or two. The screen controller sometimes keeps a bad state until it loses power completely. A little flicker on dark colors after installing usually goes away once the screen has had time to settle. ModRetro's own firmware can do it too.

## Using it

- **Language:** open the menu, go to the first tab (HOME) and pick Language, the third row. A is next, B is previous. START, SELECT, MENU, A and B are called the same in every language.
- **Music:** put MP3 files in a folder called `MUSIC` at the top of the SD card. Artists, Albums, Songs, Genres and Year use the songs' tags; Folders shows your folders as they are on the card. The first time you open one of the lists, BlueTunes reads the tags of all your songs, which can take a while with a lot of them; after that it only reads new or changed ones. The firmware creates `MUSIC` the first time you open the music list, which is handy for copying songs over USB.
- **Pairing:** AUDIO → Bluetooth Settings → Bluetooth on → Pair New. For AirPods: in the case, lid open, hold the button on the back until the light flashes white, then pick them from the list.
- **Artists by last name:** "Taylor Swift" is under S, and "Pink Floyd" under P. BlueTunes has a list of artists and guesses the rest. If one is wrong, press START on it in Artists to switch between first and last name. Your choices are saved in `MUSIC/artists.txt` on the SD card.
- **Shuffle:** press SELECT on an artist, album, genre, year or folder, or on a playlist's Play All, to shuffle just that one. Shuffle All plays everything.
- **Repeat:** AUDIO → Music Library → Repeat, or UP in Now Playing. All starts the album, playlist or folder over when it ends; One repeats the song.
- **Games** (SYSTEM → Extras → Games):
  - Song Quiz: 10 songs, five titles each, 10 seconds to pick. B pauses.
  - Ping-Pong: UP/DOWN moves your paddle, and the first to 7 points wins. Easy, Normal or Hard.
  - Bricks: LEFT/RIGHT moves the paddle, A launches the ball. You have 3 balls, and it gets faster with every level.
  - High Scores shows your best scores in Song Quiz and Bricks. START, twice, erases them.
  - Leaving the menu in the middle of a game can end it.
- **Timer** (SYSTEM → Extras → Applications): it goes on when you leave it, also while you play. SELECT turns the screen off while it runs. When the time is up, the alarm rings for up to 5 minutes, until you press a button (in a game, open the menu). Music is paused and stays paused. The alarm plays wherever music would: in connected headphones, else on the speaker, where it's loud. The volume wheel still counts, so **try it at your volume before you rely on it to wake you up**. Switching the console off ends the timer.
- **Stopwatch:** it also goes on when you leave it. START takes a lap time.
- **Playlists** are saved in `PLAYLISTS` on the SD card. To add songs, press START on a song, or on a folder in Folders. Playlists from a computer (`.m3u8`) can have any name the font can show.
- **Game Sound** (AUDIO → Playback Settings) chooses where game sound goes while headphones are connected: headphones or speaker.
- **Sound Check** is there too, and on by default. So is **Mute Game**; turn it off to hear the game and your music together. On the speaker and wired headphones, the game's sound is lowered to the music's level in steps; if it's too quiet or too loud for you, the serial command `audio gamecut 0|6|12|18` (dB lower, default 18) changes it.
- **GB mode:** in BACKUPS, press SELECT on a game to mark it (it shows `(GB)`); press SELECT twice on a Color-only game to force it. For a cartridge, pick Play in GB Mode on HOME. Saves work the same either way.
- **Boot Menu** (on HOME) turns the HOME menu at power-on on or off. It's off at first: to get to HOME, open BACKUPS while a game runs and choose Exit Game.
- **Game library** (BACKUPS):
  - The first row, Show, switches between your folders and the other lists.
  - START on a game shows what BlueTunes knows about it.
  - New games have to be read once from the SD card. That happens while the list is open and no SD game is running, and can take a while with a lot of games. Until then a page says "Reading game...".
  - When games can get their proper names, BlueTunes asks when you open the list. Only exact copies of known games are renamed (`Name - Part 1.gbc`), their saves go with them, and a file is left alone if the name is taken. If you say no, you find Rename games and Move games under Show.
  - Backups you make on the Chromatic go into `BACKUPS/Game Boy (Color)`. Backing up the same cartridge again replaces its earlier backup and save, unless that one has been renamed.
  - Is a game missing or wrong? Open an issue with its title, maker and year. Please don't attach ROM files.
- **Saving in SD games:** close the menu and wait until the SAVING message has turned into SAVED and gone away before you switch the console off.
- **Streaming:** if the webcam sound fades in and out on Windows, turn off "Audio enhancements" for the Chromatic in Windows' sound settings, and mute it as Mic/Aux in OBS if it's also there.
- To save battery, Bluetooth turns itself off after 3 minutes with no headphones connected, or 15 minutes with headphones connected and nothing playing.

## Help test it

See **[TESTING.md](TESTING.md)** for what to test and how to send a useful report: there's a checklist, and an issue form on GitHub for bugs. The most valuable reports right now:

- **1st edition Chromatics:** not tried yet. The installer shows which board you have; please include that.
- **The game library:** are the titles, versions and years right? Did renaming keep your saves?
- **Music lists:** are your artists, albums and years right? Artists in the wrong place are worth reporting too, so they can go in the built-in list.
- **The timer's alarm:** is it loud enough on the speaker, and does it reach your headphones?
- **Translations:** no native speaker has checked them yet.
- **Other headphones and earbuds** (Sony, Bose, Galaxy Buds, cheap ones…): pairing, sound, volume, buttons.
- **Saves** in SD games while Bluetooth and music are in use.
- **Battery life** with Bluetooth on.
- Anything that freezes, crashes, stutters or sounds wrong, with the serial log if you can capture it.

## Known issues

- A game whose contents don't match its built-in checksum now starts anyway, as on a real Game Boy, as long as the SD card gives the same data twice. Repros and modified games are often like that. The Chromatic names such backups `NAME (modified)`. If it's an original cartridge, it's more likely a bad backup: clean the cartridge and back it up again.
- Modified games, ROM hacks and homebrew are mostly not in the library. They keep their file name.
- The FPGA is almost completely full, so new FPGA features will need room made first.
- Car stereos don't work reliably yet.
- Only MP3 files play. M4A is planned.
- In Song Quiz, a song Sound Check hasn't measured yet can take a second or two longer to start.
- Music on Bluetooth headphones isn't in the webcam sound, only music on the speaker or wired headphones.
- The SAVING message is always in English, and it doesn't show while the menu is open. A few games that use their save memory all the time may show it when you haven't saved.
- If the Chromatic doesn't turn on although the battery is charged: leave the switch on for a minute without USB. If it still doesn't start, plug in USB. v0.6 should prevent this (see the FPGA versions in the development notes); please report it if you see it with v0.6.
- Newer boards charge more slowly when the battery is cold or hot (below 16 °C or above 43 °C). That's on purpose.
- Turning Bluetooth off can stall the console for a moment; once, the settings menu froze while Bluetooth was turned off. A save check in an SD game can fail during that moment. It is retried, and the save is still written.
- ChroMagician sees BlueTunes as ChroMagic. If it offers a ChroMagic update and you install it, that replaces BlueTunes (run the BlueTunes installer again to get it back).
- With Bluetooth on, the battery drains faster: the ESP32 can't use its light sleep while the radio is on.
- The game sound in headphones goes through a small buffer when music has been played. If game sound over Bluetooth ever sounds warped, Stop Music fixes it; please report it with the log.

## Building from source

The firmware builds with ESP-IDF 5.3 (`cd mcu`, `idf.py build`), and the FPGA with Gowin EDA for the GW5A-25A. The development notes in [docs/DEV_NOTES.md](docs/DEV_NOTES.md) cover how everything works, the console commands, and the FPGA changes. The host tests are in `mcu/tests/host`.

## Make it yours

The full source is here: the ESP32 firmware, the FPGA design, the installer and the development notes. Fork it, build on it and release your own version, with or without AI help. See [CONTRIBUTING.md](CONTRIBUTING.md) for where things are and the one rule (keep it open under GPLv3). What's planned is in [ROADMAP.md](ROADMAP.md).

## License and credits

BlueTunes is free software under the **GNU General Public License v3**, the same license as ChroMagic and ModRetro's Chromatic sources: see [mcu/LICENSE](mcu/LICENSE) and [fpga/LICENSE](fpga/LICENSE). [NOTICE](NOTICE) lists what changed and everyone it builds on:

- [ChroMagic](https://github.com/cursedtoast2/ChroMagic) by cursedtoast2, based on ModRetro's Chromatic firmware and FPGA design.
- The MiSTer Game Boy core, SameBoy's boot ROM sources, and the other projects named in NOTICE.
- [minimp3](https://github.com/lieff/minimp3) by lieff (public domain, CC0) for MP3 decoding.
- [libretro-database](https://github.com/libretro/libretro-database) (names from No-Intro) and Wikipedia's lists of Game Boy and Game Boy Color games (both CC BY-SA 4.0) for the game library.
- [Fusion Pixel Font](https://github.com/TakWolf/fusion-pixel-font) by TakWolf (SIL Open Font License 1.1) for the menus and song names.

The full credits are also on the Chromatic: SYSTEM → About.

BlueTunes is not affiliated with ModRetro or with the ChroMagic project. Please report BlueTunes problems here, not to them.
