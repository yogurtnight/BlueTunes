// Runs the Chromatic's CGB boot ROM (with BlueTunes' GAME BOY MODE) in SameBoy
// until the game's first instruction, then reports what the game sees.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gb.h"

extern uint8_t bluetunes_ff50;
extern int bluetunes_rule, bluetunes_unmapped;

static uint32_t rgb(GB_gameboy_t *gb, uint8_t r, uint8_t g, uint8_t b) { (void)gb; return (r << 16) | (g << 8) | b; }
static void vblank(GB_gameboy_t *gb, GB_vblank_type_t t) { (void)gb; (void)t; }

int main(int argc, char **argv)
{
    if (argc != 4) { fprintf(stderr, "usage: harness boot.bin flag ff50\n"); return 2; }
    static uint8_t rom[0x8000];
    memset(rom, 0xFF, sizeof(rom));
    const uint8_t entry[4] = {0x00, 0xC3, 0x50, 0x01};
    memcpy(rom + 0x100, entry, 4);
    memcpy(rom + 0x134, "BTEST", 5);
    rom[0x143] = (uint8_t)strtol(argv[2], NULL, 0);
    rom[0x147] = 0x00; rom[0x148] = 0; rom[0x149] = 0;
    uint8_t x = 0; for (int i = 0x134; i <= 0x14C; ++i) x = x - rom[i] - 1; rom[0x14D] = x;
    rom[0x150] = 0x18; rom[0x151] = 0xFE;     // jr -2
    FILE *f = fopen("/tmp/boottest/t.gb", "wb"); fwrite(rom, 1, sizeof(rom), f); fclose(f);

    static GB_gameboy_t gb;
    GB_init(&gb, GB_MODEL_CGB_E);
    static uint32_t screen[160 * 144];
    GB_set_pixels_output(&gb, screen);
    GB_set_rgb_encode_callback(&gb, rgb);
    GB_set_vblank_callback(&gb, vblank);
    if (GB_load_boot_rom(&gb, argv[1])) { fprintf(stderr, "boot rom\n"); return 2; }
    if (GB_load_rom(&gb, "/tmp/boottest/t.gb")) { fprintf(stderr, "rom\n"); return 2; }
    bluetunes_ff50 = (uint8_t)strtol(argv[3], NULL, 0);
    if (getenv("OLDRULE")) bluetunes_rule = 0;
    GB_reset(&gb);
    GB_registers_t *r = GB_get_registers(&gb);
    long steps = 0;
    while (!(r->pc == 0x100 && steps > 10) && steps < 200000000) { GB_run(&gb); ++steps; }
    printf("flag=%s ff50=%s -> pc=%04x A=%02x F=%02x B=%02x cgb_mode=%d boot_rom_unmapped=%d\n", argv[2], argv[3], r->pc, r->a, r->f, r->b,
           GB_is_cgb_in_cgb_mode(&gb) ? 1 : 0, bluetunes_unmapped);
    return 0;
}
