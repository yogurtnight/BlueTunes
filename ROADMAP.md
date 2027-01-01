# BlueTunes roadmap

Ideas and plans, roughly in order. Want to help with one? Open an issue or a pull request (see [CONTRIBUTING.md](CONTRIBUTING.md)).

## v0.2 (beta released)
- ✅ More fast memory (IRAM) so music and game sound each keep a full-size buffer; `audio mem` memory gauge.
- ✅ Several saved Bluetooth devices (headphones, speakers): pick one in the AUDIO menu, reconnect to the last one or whichever is around, forget them one by one.
- ✅ Equalizer presets (OFF, BASS, TREBLE, VOCAL, BASS+TREBLE) in AUDIO > SOUND.
- ✅ Sound check (volume levelling between songs), with a limiter so nothing clips. Each song is measured once (the next song in the queue while the current one plays; a quick measurement if a song comes up unmeasured) and remembered in `MUSIC/.loudness.txt`; until then a ReplayGain or iTunes Sound Check (iTunNORM) tag is used if the song has one.
- More Bluetooth controls (auto-off timer, volume steps).
- Smarter music library: search, recently played, resume where you left off. (Sorting by artist and album is in v0.4.)
- ✅ GAME BOY MODE for cartridges (FPGA 18.41): PLAY IN GB MODE on the HOME screen. The boot ROM reads a bit the console sets and starts the game as on an original Game Boy.
- ✅ GAME BOY MODE for SD games: Color games that also run on the original Game Boy (Pokemon Gold/Silver, Link's Awakening DX...) can start as a Game Boy game, in the palette chosen for Game Boy games. SELECT on the game in the BACKUPS list. Color-only games can be forced (SELECT twice), to see their "Color only" screen or for testing.
- ✅ Skimming in MUSIC MODE (hold LEFT/RIGHT), song length shown.
- ✅ Mono mode (both ears get the same sound): music, and game sound over Bluetooth.
- ✅ Playback speed for music, 0.75x to 1.5x, like a tape (pitch follows). Maybe later: speed without changing pitch (time-stretching).
- ✅ Sound check for game sound too (MUSIC+GAME): levelled as it plays over Bluetooth; on the speaker the FPGA lowers it to the music's level (FPGA 18.42) and eases it back in after music.
- ✅ Long names scroll (wait, scroll, pause, repeat); smoother menus while music plays (240 MHz, optimized menu code, menu on the other core); no clicks when sounds start and stop.

## v0.3 (beta)
- ✅ SD games: bad memory reads that could freeze a game are caught and read again; faster saving, with a message on screen.
- ✅ Newer Chromatic boards.
- ✅ Menus in 17 languages, one font everywhere, and a tidier AUDIO tab.
- ✅ Music in the webcam sound (speaker and wired headphones).
- ✅ HOME menu inside the firmware, so it works without an SD card.
- ✅ Auto-Pause, shuffle for one folder or playlist, 0.025x speed steps.

## v0.4 (beta)
- ✅ Browse music by artist, album, song, genre and year, with artists sorted by last name.
- ✅ Song Quiz: guess the song from a few seconds of it.
- ✅ Repeat: all or one song.
- ✅ About page with credits, and the BlueTunes version on the Firmware page.

## v0.5 (beta)
- ✅ Extras in SYSTEM. Games: Song Quiz (moved here), Ping-Pong, Bricks and High Scores. Applications: calculator, stopwatch and timer.

## v0.6 (beta)
- ✅ Game library: proper titles, maker, year, genre, players, language and version for about 4,600 games, lists by all of these, and renaming files (with their saves) to the games' titles.
- ✅ Backups go into one folder per console, starting with Game Boy (Color).
- ✅ Repros and modified games with a wrong built-in checksum can be backed up and played.

## Next
- Installers for Mac and Linux (being tested).
- A sleep mode for falling asleep to music.
- More small games.
- Other systems, starting with NES, Game Gear, Master System, Lynx and Channel F (see below).
- Audiobooks (M4B) that remember where you left off.
- An app for copying files and updating, for phones and computers, with faster music copying.
- More languages: maybe Arabic and Hebrew.
- M4A support: AAC (and maybe Apple Lossless) in the MP4 container. Needs a GPL-compatible AAC decoder (FAAD2 is GPLv2-or-later; Espressif's own codec library is closed, so it can't ship in a GPL project) and an MP4 reader that streams the song's tables from the SD card instead of loading them. Depends on the memory audit: AAC decoding needs more RAM than MP3. Songs bought with old iTunes copy protection (.m4p) can't play.
- More for the game library: popular ROM hacks and homebrew, per-game settings.
- WiFi mode (WiFi and Bluetooth share one radio and memory, so it's one or the other at a time): clock sync for games with a clock, updates. Backport ChroMagic 2 features once its source is published.
- Car stereos (don't work yet).
- Maybe: song titles on car stereos and headphones that show them (depends on the Bluetooth library).

## Later: FPGA work
- Achievements (our own, and maybe RetroAchievements): needs the ESP32 to read game memory every frame.
- Wireless link cable between two Chromatics, and with PC emulators through BGB's documented network link protocol (phone emulators if they support it).

## Separate track: other systems
Each system is its own FPGA design, adapted from an open-source core and swapped in at load time. Small systems first:
- NES, Sega Master System and Game Gear, Atari Lynx, Fairchild Channel F, Atari 2600, Game & Watch.
- Arcade: one core per arcade board; small early boards first. Big boards (CPS, Neo Geo) need far more logic and memory than the FPGA has.

## Not possible on this hardware
- USB-C headphones and USB music in cars: the Chromatic's USB port only works as a device (for computers), not as a host, and the ESP32 has no USB. Use Bluetooth instead.
