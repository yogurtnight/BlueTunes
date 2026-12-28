The Windows installer that goes in the release zip, next to `files/` (firmware), `tools/` (esptool, openFPGALoader and libusb, the builds ChroMagician ships) and `licenses/`.

At the end it runs `check-chromatic.ps1`, which only reads: it asks the Chromatic (console command `fpgarxtrace`) which FPGA file is running and which board it has.
