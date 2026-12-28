#pragma once

#include <stdint.h>

// ---------------------------------------------------------------------------
// "No game" is this tiny built-in ROM running as an SD game would: it only
// turns the picture on (black). The menu is drawn into the game's picture, so
// with the core held in reset (the first try) it was simply invisible.
//
// 32 KB; only the start is here, the rest is zeros. The two checksums are
// checked by tests/host/builtin_rom_test.c (and by the loader).
// ---------------------------------------------------------------------------
static const uint8_t kHomeRom[0x170] = {
    [0x100] = 0x00, 0xC3, 0x50, 0x01,   // nop; jp $0150
    [0x104] =                           // logo
        0xce, 0xed, 0x66, 0x66, 0xcc, 0x0d, 0x00, 0x0b,
        0x03, 0x73, 0x00, 0x83, 0x00, 0x0c, 0x00, 0x0d,
        0x00, 0x08, 0x11, 0x1f, 0x88, 0x89, 0x00, 0x0e,
        0xdc, 0xcc, 0x6e, 0xe6, 0xdd, 0xdd, 0xd9, 0x99,
        0xbb, 0xbb, 0x67, 0x63, 0x6e, 0x0e, 0xec, 0xcc,
        0xdd, 0xdc, 0x99, 0x9f, 0xbb, 0xb9, 0x33, 0x3e,
    [0x134] = 'C', 'H', 'R', 'O', 'M', 'A', 'G', 'I', 'C',
    [0x143] = 0x80,                     // works on Game Boy Color
    [0x147] = 0x00, 0x00, 0x00, 0x01,   // ROM only, 32 KB, no save RAM
    [0x14C] = 0x02,                     // version
    [0x14D] = 0xD7, 0x25, 0x8A,         // header checksum, checksum of everything
    // Wait for vertical blank, make every background palette black, then loop
    // forever. The picture is never switched off: on the Chromatic that breaks
    // the LCD stream (version 1 did, and the screen filled with green lines).
    [0x150] =
        0xF3,               // di
        0xF0, 0x44,         // wait: ldh a, [LY]
        0xFE, 0x90,         // cp 144
        0x20, 0xFA,         // jr nz, wait
        0x3E, 0x80,         // ld a, $80
        0xE0, 0x68,         // ldh [BCPS], a      palette index 0, auto-increment
        0x06, 0x40,         // ld b, 64
        0xAF,               // xor a
        0xE0, 0x69,         // loop: ldh [BCPD], a   black
        0x05,               // dec b
        0x20, 0xFB,         // jr nz, loop
        0x18, 0xFE,         // jr @ (forever)
};
