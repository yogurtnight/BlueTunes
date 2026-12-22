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
- [ ] Cartridge games boot and play, with and without the HOME menu (BOOT MENU on and off).
- [ ] SD games load from SD GAMES / BACKUPS, and EXIT GAME goes back to HOME.
- [ ] Saves in SD games: save in a game, wait a few seconds, look for `VIRTUAL_CART_SAVE=PASS` in the log, then turn off, turn on, and check the save.
- [ ] Brightness, palettes and the rest of the settings still work.

**B. Headphones** (please say which model you use)
- [ ] Pairing with PAIR NEW.
- [ ] After turning Bluetooth off and on, or the console off and on, they reconnect by themselves.
- [ ] Game sound in the headphones (GAME SOUND = HEADPHONES): clear, no crackling or warping.
- [ ] The volume wheel changes the headphones' volume.
- [ ] Headphone buttons: play/pause, next, previous.
- [ ] FORGET clears the saved headphones.

**C. Music**
- [ ] Songs in `MUSIC` play through the headphones and, with Bluetooth off, through the speaker and the headphone jack.
- [ ] Album folders play in track order; names show correctly (try songs with Japanese, Korean or accented titles).
- [ ] SHUFFLE, SHUFFLE ALL, NEXT TRACK, PLAY/PAUSE.
- [ ] Playlists: make one, add songs and folders, rename it, play it, remove songs.
- [ ] MUSIC MODE: screen off, lock, then unlock and back.
- [ ] Music while playing a game, with MUTE GAME on and off. STOP MUSIC brings normal game sound back.
- [ ] Disconnect the headphones mid-song (case closed, or out of range): music carries on through the speaker, and moves back to the headphones when they reconnect.
- [ ] Long session: an hour of music while playing. Any dropouts or stutters?

**C3. GAME BOY MODE (SD games)**
- [ ] In BACKUPS, select a Color game that also runs on a Game Boy (Pokemon Gold/Silver, Link's Awakening DX, Wario Land II...) and press SELECT: the hint says `GB MODE: ON` and the game shows `(GB)`.
- [ ] Start it: it plays as an original Game Boy game (Game Boy palette; the log says `VIRTUAL_CART_GB_MODE on`). Saving and loading work, and the save still works in color mode.
- [ ] SELECT on a color-only game asks `COLOR ONLY: FORCE?`; SELECT again within 2 seconds says `GB MODE: FORCED`, and the game starts as on a Game Boy (Pokemon Crystal shows its "please play on a Game Boy Color" screen). On a Game Boy game, SELECT says `ALREADY GB GAME`.
- [ ] SELECT again turns it off; the setting survives a restart (it's in `CHROMAGIC/GBMODE.TXT`).

**C4. GAME BOY MODE (cartridges, FPGA 18.42)**
- [ ] HOME shows PLAY IN GB MODE under PLAY CARTRIDGE (only with FPGA 18.41 or newer).
- [ ] With a dual-mode cartridge (Pokemon Gold/Silver, Link's Awakening DX), PLAY IN GB MODE starts it as a Game Boy game; the log says `HOME play cartridge in GAME BOY MODE`. Saves on the cartridge still work.
- [ ] With a color-only cartridge (Pokemon Crystal) it shows the game's own "Game Boy Color only" screen.
- [ ] After EXIT GAME, PLAY CARTRIDGE starts the same cartridge in color again, and HOME and SD games look normal.

**C2. SOUND (AUDIO > SOUND)**
- [ ] SOUND CHECK on: a quiet song and a loud song in a row end up at about the same volume. The log shows `MUSIC sound check:` lines (how each song's level was found, and the next song being measured).
- [ ] No dropouts while the next song is being measured (the first ~30 seconds of each song).
- [ ] EQUALIZER: each preset sounds different, and loud songs don't distort.
- [ ] MONO: the same sound in both ears, music and (over Bluetooth) game sound.
- [ ] SPEED: LEFT/RIGHT changes it while a song plays; A goes back to 1.00x. Skimming and the song time still work.
- [ ] SOUND CHECK MUSIC+GAME, headphones: switching between a game and music, they sound about equally loud. No click when music starts after a game.
- [ ] SOUND CHECK MUSIC+GAME, speaker and wired headphones: the game is never louder than the music, and it fades in when music stops. No distortion at the top of the volume wheel.
- [ ] Long names (songs, folders, games) wait a moment, scroll, pause, and repeat. Menus stay responsive while music plays, and the music doesn't stutter with the menu open.
- [ ] The settings are still there after turning the console off and on.

**D. Battery**
- [ ] Same game, full batteries: how long with Bluetooth off, and with Bluetooth streaming? Approximate times are fine.

## Reporting

Open an issue on GitHub: **Issues → New issue → Bug report** (or **Test report** for "this works"). Include:

- what you did, what happened, and what you expected;
- your headphones model, and whether a cartridge or an SD game was running;
- the log (attach it as a .txt file if it's long).
