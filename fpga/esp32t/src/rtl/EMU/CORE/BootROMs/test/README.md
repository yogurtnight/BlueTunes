# Boot ROM test: GAME BOY MODE

`cgb_boot.asm` is SameBoy's CGB boot ROM (MIT) with MiSTer's `$FF50` read
register. BlueTunes adds bit 2 of that register: when the console sets it
(packet 0x11 bit 2, FPGA 18.41+), the boot ROM starts the game as an original
Game Boy would (Game Boy palettes, `A = $01`), whatever the cartridge's CGB flag.

## Rebuilding `cgb_boot.mif.vmem`

Needs rgbds 0.7.0 and `hardware.inc` from SameBoy v0.15.8:

    rgbasm -I . -o boot.o cgb_boot.asm && rgblink -o boot.gb boot.o
    # cgb_boot.mif.vmem = the first 0x800 bytes of boot.gb, one "XX " per line, CRLF

The unchanged file assembles to exactly the old `cgb_boot.mif.vmem`, which is
how the toolchain was checked. The changes keep every original byte in place
(same-size `call`/`jp` in place of `ld a, [$143]` and `ld a, $11 / jr`, new code
appended at the end): with the bit off, registers, mode, screen and memory at
the game's first instruction match the original boot ROM in SameBoy. Only
unused CGB palette bytes can differ, from the boot taking ~80 cycles longer.

## Testing in SameBoy

`gbmode_harness.c` runs the boot ROM in SameBoy v0.15.8's core until the game's
first instruction and prints what the game sees. Add this to the top of
`read_high_memory()` in `Core/memory.c`:

    if (addr == 0xFF50 && !gb->boot_rom_finished) return bluetunes_ff50;

(with `uint8_t bluetunes_ff50 = 0;` above it), then build the harness with the
core's sources and run `harness boot.bin <cgb flag> <ff50>`. Expected:

    flag=0x80 ff50=0 -> A=11 cgb_mode=1    (normal)
    flag=0x80 ff50=4 -> A=01 cgb_mode=0    (GAME BOY MODE)
    flag=0xC0 ff50=4 -> A=01 cgb_mode=0    (forced: the game shows its own "Color only" screen)
