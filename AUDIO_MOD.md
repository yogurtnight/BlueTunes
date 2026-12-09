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
- [ ] Put the AirPods in the case mid-song → music pauses with HEADPHONES DISCONNECTED.
- [ ] Leave it idle with nothing playing: Bluetooth turns off after ~3 min (BLUETOOTH row shows OFF).
- [ ] FORGET → press A twice → saved headphones cleared.

**E. Memory (most likely problem area)**
- [ ] `music status` while playing: `heap_free`, `heap_min`, `heap_largest`. If anything fails with "NOT ENOUGH MEMORY" or crashes, send me these numbers plus the `idf.py size` output.

**F. Battery**
- [ ] Same game, full batteries: time with Bluetooth off vs. Bluetooth streaming music. This tells us the real cost.

---

## Known limits / things to tune

- **RAM is tight.** The screen buffer and LVGL memory were moved from static RAM to the heap so the Bluetooth reservation fits. Turning on Bluetooth in the build reserves some RAM for the radio even while it's off (the BLE part is given back at boot). The player needs ~50 KB while playing. If something runs out, the knobs are: `kBufferBytes` in `audio_out.c` (24 KB), `kInBufBytes` in `music_player.c`, and `CONFIG_BTDM_CTRL_BR_EDR_MAX_ACL_CONN` (already 1).
- **Bluetooth lag** is ~150–250 ms. That's fine for music, but noticeable for game audio in Part 2.
- Only one pair of headphones is remembered.
- The menu font is ASCII-only; other characters show as `?`.

## Part 2 (needs the Gowin FPGA tools)

The FPGA sends game audio straight to the speaker DAC (`rtl/BSP/aud_system_top.v`). The ESP32 never sees it. There are four FPGA↔ESP32 pins labelled I2S in `board.h` / `evt1_x2.cst` (GPIO 25, 26, 27 are unused inputs on the FPGA side; GPIO 33 carries a "menu closed" flag nothing on the ESP32 reads). The plan:

1. FPGA: add an I2S link at ~43.7 kHz (the core's 131 kHz rate divided by 3) with game audio → ESP32, and ESP32 → FPGA for MP3 playback through the speaker, mixed in `aud_system_top`.
2. ESP32: mix game audio into `audio_out`, resample to 44.1 kHz (the resampler is already tested at this rate), and mute the speaker while headphones are connected using the existing software-mute bit.
