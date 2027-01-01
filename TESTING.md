# Testing BlueTunes

Thanks for helping! You don't need to do everything here: pick what you can, and report what you find, good or bad. "It works with my headphones" is useful too.

**Before you start:** copy the `CHROMAGIC/BACKUPS` folder (your games and `.SAV` files) from the SD card to your computer. BlueTunes writes saves the same way ChroMagic does, but this is a beta.

## Capturing the log

The log is what makes a bug fixable. The Chromatic prints it over USB while it runs.

- **With ESP-IDF:** `idf.py -p PORT monitor` (quit with Ctrl+]).
- **Windows:** [PuTTY](https://www.putty.org/): connection type Serial, your COM port, speed 115200. Close it before running the installer or ChroMagician.
- **macOS / Linux:** `python -m serial.tools.miniterm PORT 115200` (pyserial comes with esptool).

Start the log, reproduce the problem, then copy everything from the start of the log. Lines starting with `BT`, `AUDIO`, `MUSIC`, `CARTLINK` and `VIRTUAL_CART` matter most.

## Checklist

**A. Nothing broken**
- [ ] Cartridge games boot and play, with and without the HOME menu (Boot Menu on and off).
- [ ] SD games load from SD Games / BACKUPS, and Exit Game goes back to HOME.
- [ ] Saves in SD games: save in a game, wait for the SAVING message to turn into SAVED and disappear, then turn off, turn on, and check the save.
- [ ] Brightness, palettes and the rest of the settings still work.

**B. Headphones** (please say which model you use)
- [ ] Pairing with Pair New.
- [ ] After turning Bluetooth off and on, or the console off and on, they reconnect by themselves.
- [ ] Game sound in the headphones (Game Sound = Headphones): clear, no crackling or warping.
- [ ] The volume wheel changes the headphones' volume.
- [ ] Headphone buttons: play/pause, next, previous.
- [ ] START twice on a device in Saved Devices forgets it.

**C. Music**
- [ ] Songs in `MUSIC` play through the headphones and, with Bluetooth off, through the speaker and the headphone jack.
- [ ] Albums and album folders play in track order; names show correctly (try songs with Japanese, Korean or accented titles).
- [ ] Shuffle, Shuffle All, Play/Pause, and SELECT on a folder or playlist to shuffle it.
- [ ] Playlists: make one, add songs and folders, rename it, play it, remove songs.
- [ ] Now Playing: screen off, lock, then unlock and back.
- [ ] Music while playing a game, with Mute Game on and off. Stop Music brings normal game sound back.
- [ ] Disconnect the headphones mid-song (case closed, or out of range): music carries on through the speaker, and moves back to the headphones when they reconnect.
- [ ] Long session: an hour of music while playing. Any dropouts or stutters?

**C3. GB mode (SD games)**
- [ ] In BACKUPS, select a Color game that also runs on a Game Boy (Pokemon Gold/Silver, Link's Awakening DX, Wario Land II...) and press SELECT: the hint says `GB mode: On` and the game shows `(GB)`.
- [ ] Start it: it plays as an original Game Boy game (Game Boy palette; the log says `VIRTUAL_CART_GB_MODE on`). Saving and loading work, and the save still works in color mode.
- [ ] SELECT on a color-only game asks `Color only: Force?`; SELECT again within 2 seconds says `GB mode: Forced`, and the game starts as on a Game Boy (Pokemon Crystal shows its "please play on a Game Boy Color" screen). On a Game Boy game, SELECT says `Already GB game`.
- [ ] SELECT again turns it off; the setting survives a restart (it's in `CHROMAGIC/GBMODE.TXT`).

**C4. GB mode (cartridges, FPGA 18.41 or newer)**
- [ ] HOME shows Play in GB Mode under Play Cartridge (only with FPGA 18.41 or newer).
- [ ] With a dual-mode cartridge (Pokemon Gold/Silver, Link's Awakening DX), Play in GB Mode starts it as a Game Boy game; the log says `HOME play cartridge in GB mode`. Saves on the cartridge still work.
- [ ] With a color-only cartridge (Pokemon Crystal) it shows the game's own "Game Boy Color only" screen.
- [ ] After Exit Game, Play Cartridge starts the same cartridge in color again, and HOME and SD games look normal.

**C2. Playback Settings (in AUDIO)**
- [ ] Sound Check on: a quiet song and a loud song in a row end up at about the same volume. The log shows `MUSIC sound check:` lines (how each song's level was found, and the next song being measured).
- [ ] No dropouts while the next song is being measured (the first ~30 seconds of each song).
- [ ] Equalizer: each preset sounds different, and loud songs don't distort.
- [ ] Mono: the same sound in both ears, music and (over Bluetooth) game sound.
- [ ] Speed: LEFT/RIGHT changes it while a song plays; A goes back to 1.000x. Skimming and the song time still work.
- [ ] Sound Check Music+Game, headphones: switching between a game and music, they sound about equally loud. No click when music starts after a game.
- [ ] Sound Check Music+Game, speaker and wired headphones: the game is never louder than the music, and it fades in when music stops. No distortion at the top of the volume wheel.
- [ ] Long names (songs, folders, games) wait a moment, scroll, pause, and repeat. Menus stay responsive while music plays, and the music doesn't stutter with the menu open.
- [ ] The settings are still there after turning the console off and on.
- [ ] On battery, without USB: turn it off and on many times over a few days. It starts every time.

**C5. New in v0.3**
- [ ] The installer's last check says the FPGA file is correct and shows your board (please tell us which, with your Chromatic's edition).
- [ ] Language (first tab, HOME): pick yours and look through all tabs. Is anything cut off, or translated oddly? It's remembered after switching off.
- [ ] Without an SD card: cartridges play, and Exit Game (in BACKUPS) goes to HOME.
- [ ] Super Mario Land 2 from the SD card, left running for 10 minutes or more: no freeze.
- [ ] Auto-Pause on: music pauses when you unplug wired headphones and when Bluetooth disconnects.
- [ ] Music playing on the speaker moves to Bluetooth headphones when they connect.
- [ ] Webcam (OBS): the game and music on the speaker or wired headphones are both heard.

**C6. New in v0.4**
- [ ] AUDIO > Music Library: Artists, Albums, Songs, Genres and Year show your songs in the right place. LEFT/RIGHT jumps to the next letter.
- [ ] Add, remove or rename a few songs on the card: the lists are right the next time you open them.
- [ ] Artists: people are under their last name, bands under their own name. START on an artist switches it, and it's still like that after a restart.
- [ ] SELECT on an artist, album, genre or year shuffles just that one.
- [ ] Repeat All (an album starts over) and Repeat One.
- [ ] Song Quiz: play a full round on the speaker and one on Bluetooth headphones. Does the timer start when you hear the song? Pause with B and go on.
- [ ] SYSTEM > Firmware shows the BlueTunes version, and SYSTEM > About shows the credits.
- [ ] A big library (1,000 songs or more): how many songs, and how long did reading them take the first time?

**C7. New in v0.5**
- [ ] SYSTEM > Extras > Games: Ping-Pong and Bricks run smoothly, also with music playing. A new best score in Bricks is still there after a restart.
- [ ] High Scores shows the best scores. START twice erases them, B keeps them.
- [ ] Calculator: a few sums you know the answer to.
- [ ] Stopwatch and Timer go on when you leave them, and during a game.
- [ ] The timer's alarm: on the speaker, with wired headphones and with Bluetooth headphones. Music pauses and stays paused.
- [ ] Unplug or disconnect the headphones while the alarm rings: it goes on, on the speaker.

**C8. New in v0.6**
- [ ] BACKUPS, with the list left open until everything is read: are the titles right? How many games, and how long did it take?
- [ ] START on a few games: maker, year, language, region and version.
- [ ] Show: Game Boy, Game Boy Color, Dual mode, Color only, Makers, Genres, Years and Players have the right games.
- [ ] Rename games, then start a renamed game that had a save: the save is still there.
- [ ] Back up a cartridge: it lands in `BACKUPS/Game Boy (Color)`. A when it's done only goes back.
- [ ] A repro or modified game: it backs up, and the backup starts. A repro with the original ROM is recognized as an exact copy, without "(modified)".
- [ ] A cartridge that names a save in its header but has no save chip: the game is backed up, and the screen says "Game OK, no save".

**D. Battery**
- [ ] Same game, full batteries: how long with Bluetooth off, and with Bluetooth streaming? Approximate times are fine.

## Reporting

Open an issue on GitHub: **Issues → New issue → Bug report** (or **Test report** for "this works"). Include:

- what you did, what happened, and what you expected;
- your headphones model, and whether a cartridge or an SD game was running;
- the log (attach it as a .txt file if it's long).
