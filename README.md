# BlueTunes

**Bluetooth headphones and an MP3 player for the [ModRetro Chromatic](https://modretro.com/).**

BlueTunes is a fork of [ChroMagic](https://github.com/cursedtoast2/ChroMagic) 1.0.1 by cursedtoast2, the custom Chromatic firmware for backing up cartridges and playing backups from the SD card. It keeps all of that and adds:

- **Bluetooth headphones.** Pair once, and they reconnect when Bluetooth is on. Built and tested with AirPods 4 ANC; other Bluetooth headphones (A2DP) should work but haven't been tested yet.
- **Game sound in your headphones**, from cartridges and SD games. The volume wheel sets the headphones' volume.
- **An MP3 player** for songs on the SD card, through the headphones or the speaker, while you play or on its own:
  - albums in track order, read from the songs' tags (ID3), including Japanese, Korean and accented characters;
  - shuffle, SHUFFLE ALL and playlists;
  - MUSIC MODE: a now-playing screen that can turn the screen off and lock the buttons, for listening with the console in your pocket;
  - MUTE GAME (game sound off while music plays) and STOP MUSIC (game sound back to normal right away);
  - AirPods squeeze to play and pause. If the headphones disconnect, the music carries on through the speaker.
  - several saved Bluetooth devices (headphones, speakers, car stereos), and skimming through songs (hold LEFT/RIGHT in MUSIC MODE);
  - names too long for the screen scroll, like on a phone.
- **SOUND settings** (AUDIO > SOUND): SOUND CHECK evens out the volume between songs, and between music and game sound (MUSIC+GAME, MUSIC ONLY or OFF); equalizer presets; mono; and playback speed from 0.75x to 1.5x.
- **GAME BOY MODE:** Color games that also run on the original Game Boy (Pokemon Gold/Silver, Link's Awakening DX...) can start as a Game Boy game, from the SD card (SELECT in BACKUPS) or from a cartridge (PLAY IN GB MODE on HOME).
- **A HOME menu at power-on** (optional): PLAY CARTRIDGE, SD GAMES, MUSIC MODE or SETTINGS, plus EXIT GAME to leave a game without turning the console off.

> **This is a beta.** It runs well on the developer's Chromatic, and now it needs testers. Read [Testing](#help-test-it) below, and keep backups of your saves.

## What you need

- A ModRetro Chromatic with an SD card, on **stock firmware or ChroMagic**: the installer works from either.
- A computer with a USB data cable to the Chromatic. On Windows, the installer brings its own flashing tools.
- The Chromatic's USB drivers. If you've ever updated it with ModRetro's MR Updater or used ChroMagician on this computer, you have them; otherwise follow [ModRetro's MR Updater setup](https://support.modretro.com/en_us/chromatic-firmware-updater-ryhoYnzCx).

## Install

BlueTunes has two parts, and the installer writes both: the ESP32 firmware (menus, Bluetooth, music) and FPGA file 18.42 (the game hardware, with an audio link, game sound level and GAME BOY MODE added). It also writes a new partition table, because BlueTunes doesn't fit in the old 1 MB app slot. Your settings are kept.

**Windows**

1. Download `bluetunes-v0.2.0-beta.zip` from the [latest release](https://github.com/yogurtnight/BlueTunes/releases). Right-click it, choose **Extract All**, and open the extracted folder.
2. Turn the Chromatic on and connect it by USB. Close ChroMagician and MR Updater.
3. Double-click **install-bluetunes.bat** and follow the window. It finds the Chromatic by itself, checks it can reach it before changing anything, then writes the ESP32 firmware and the FPGA file. If Windows shows "Windows protected your PC", click **More info**, then **Run anyway**.
4. When it says **Done!**, turn the Chromatic off and on. Open the menu: there's a new **AUDIO** tab after BACKUPS.

**macOS / Linux:** use esptool (`pip install esptool`) and openFPGALoader (ChroMagician's or your own) in the `files` folder of the unzipped download, with your port:
```
esptool.py --chip esp32 --port PORT --baud 460800 --before default_reset --after hard_reset write_flash --flash_mode dio --flash_freq 40m --flash_size 4MB 0x1000 bootloader.bin 0x8000 partition-table.bin 0x10000 bluetunes-mcu.bin
openFPGALoader --cable gwu2x --write-flash --verify --reset bluetunes-fpga-18.42.fs
```

**Updating from v0.1.0-beta:** run the new installer the same way. Both parts change in v0.2, so let it finish both. Your settings, paired headphones and playlists are kept.

**Going back:** open ChroMagician, then **Firmware**, and install ChroMagic: it replaces both parts. For stock firmware, do that first, then install stock with ModRetro's own updater, [MRUpdater](https://support.modretro.com/en_us/chromatic-firmware-updater-ryhoYnzCx). (ChroMagician's own stock install currently stops with "The stock MCU version could not be determined".) Always swap both parts together: with BlueTunes' FPGA but other ESP32 firmware, games start about 4 seconds late; with BlueTunes' ESP32 firmware but another FPGA, there's no game sound or speaker music through the audio link. The bootloader and partition table BlueTunes writes can stay: stock and ChroMagic run normally with them.

**If the screen shows green lines or flickers** after installing, take the batteries out for a minute or two. The screen controller sometimes keeps a bad state until it loses power completely. A little flicker left after that usually fades within about 5 to 10 minutes of play, as it does after ModRetro's own updates.

## Using it

- **Music:** put MP3 files in a folder called `MUSIC` at the top of the SD card. Folders inside it work as albums. The firmware creates `MUSIC` the first time you open the music list, which is handy for copying songs over USB.
- **Pairing:** AUDIO → BLUETOOTH on → PAIR NEW. For AirPods: in the case, lid open, hold the button on the back until the light flashes white, then pick them from the list.
- **Playlists** are saved in `PLAYLISTS` on the SD card.
- **GAME SOUND** chooses where game sound goes while headphones are connected: HEADPHONES or SPEAKER.
- **SOUND CHECK** is in AUDIO > SOUND. On the speaker and wired headphones, the game's sound is lowered to the music's level in steps; if it's too quiet or too loud for you, the serial command `audio gamecut 0|6|12|18` (dB lower, default 18) changes it.
- **GAME BOY MODE:** in BACKUPS, press SELECT on a game to mark it (it shows `(GB)`); press SELECT twice on a Color-only game to force it. For a cartridge, pick PLAY IN GB MODE on HOME. Saves work the same either way.
- **BOOT MENU** (in HOME) turns the HOME menu at power-on on or off.
- To save battery, Bluetooth turns itself off after 3 minutes with no headphones connected, or 15 minutes with headphones connected and nothing playing.

## Help test it

See **[TESTING.md](TESTING.md)** for what to test and how to send a useful report: there's a checklist, and an issue form on GitHub for bugs. The most valuable reports right now:

- **Other headphones and earbuds** (Sony, Bose, Galaxy Buds, cheap ones…): pairing, sound, volume, buttons.
- **Saves** in SD games while Bluetooth and music are in use.
- **Battery life** with Bluetooth on.
- Anything that freezes, crashes, stutters or sounds wrong, with the serial log if you can capture it.

## Known issues

- Ripped games whose contents don't match their header checksum are refused (`VIRTUAL_CART=FAIL error=ESP_ERR_INVALID_CRC`): that's almost always a bad rip. Clean the cartridge and rip it again.
- The FPGA is now completely full, so new FPGA features will need room made first.

- Turning Bluetooth off can stall the console for a moment; once, the settings menu froze while Bluetooth was turned off. A save check in an SD game can fail during that moment. It is retried, and the save is still written.
- ChroMagician sees BlueTunes as ChroMagic. If it offers a ChroMagic update and you install it, that replaces BlueTunes (run the BlueTunes installer again to get it back).
- With Bluetooth on, the battery drains faster: the ESP32 can't use its light sleep while the radio is on.
- The game sound in headphones goes through a small buffer when music has been played. If game sound over Bluetooth ever sounds warped, STOP MUSIC fixes it; please report it with the log.

## Building from source

The firmware builds with ESP-IDF 5.3 (`cd mcu`, `idf.py build`), and the FPGA with Gowin EDA for the GW5A-25A. The development notes in [docs/DEV_NOTES.md](docs/DEV_NOTES.md) cover how everything works, the console commands, and the FPGA changes. The host tests are in `mcu/tests/host`.

## Make it yours

The full source is here: the ESP32 firmware, the FPGA design, the installer and the development notes. Fork it, build on it and release your own version, with or without AI help. See [CONTRIBUTING.md](CONTRIBUTING.md) for where things are and the one rule (keep it open under GPLv3). What's planned is in [ROADMAP.md](ROADMAP.md).

## License and credits

BlueTunes is free software under the **GNU General Public License v3**, the same license as ChroMagic and ModRetro's Chromatic sources: see [mcu/LICENSE](mcu/LICENSE) and [fpga/LICENSE](fpga/LICENSE). [NOTICE](NOTICE) lists what changed and everyone it builds on:

- [ChroMagic](https://github.com/cursedtoast2/ChroMagic) by cursedtoast2, based on ModRetro's Chromatic firmware and FPGA design.
- The MiSTer Game Boy core, SameBoy's boot ROM sources, and the other projects named in NOTICE.
- [minimp3](https://github.com/lieff/minimp3) by lieff (public domain, CC0) for MP3 decoding.
- [Fusion Pixel Font](https://github.com/TakWolf/fusion-pixel-font) by TakWolf (SIL Open Font License 1.1) for song names.

BlueTunes is not affiliated with ModRetro or with the ChroMagic project. Please report BlueTunes problems here, not to them.
