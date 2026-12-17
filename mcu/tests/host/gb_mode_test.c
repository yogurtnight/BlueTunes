// GAME BOY MODE: header and entry patches, and the list of games.
#include "gb_mode.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint8_t Rom[0x4000];

static void MakeRom(uint8_t Flag, const uint8_t Entry[4])
{
    memset(Rom, 0xFF, sizeof(Rom));
    memcpy(Rom + 0x100, Entry, 4);
    memcpy(Rom + 0x134, "POKEMON_SLVAAXE", 15);
    Rom[0x143] = Flag;
    Rom[0x147] = 0x10;
    uint8_t x = 0;
    for (int i = 0x134; i <= 0x14C; ++i) x = (uint8_t)(x - Rom[i] - 1);
    Rom[0x14D] = x;
}

static bool HeaderChecksumOk(void)
{
    uint8_t x = 0;
    for (int i = 0x134; i <= 0x14C; ++i) x = (uint8_t)(x - Rom[i] - 1);
    return Rom[0x14D] == x;
}

// Follows "ld a,1 / jr" (and a trampoline "jp") to where execution goes.
static uint16_t Follow(uint8_t *pA)
{
    assert(Rom[0x100] == 0x3E);
    *pA = Rom[0x101];
    assert(Rom[0x102] == 0x18);
    uint16_t pc = (uint16_t)(0x104 + (int8_t)Rom[0x103]);
    if (Rom[pc] == 0xC3 && pc < 0x100) pc = (uint16_t)(Rom[pc + 1] | (Rom[pc + 2] << 8));
    return pc;
}

int main(void)
{
    uint8_t A;
    // The usual entry, nop / jp $0150.
    MakeRom(0x80, (const uint8_t[]){0x00, 0xC3, 0x50, 0x01});
    assert(GbMode_Kind(Rom, sizeof(Rom)) == kGbMode_Dual);
    assert(GbMode_Patch(Rom, sizeof(Rom)) == kGbPatch_Ok);
    assert(Rom[0x143] == 0x00 && HeaderChecksumOk());
    assert(Follow(&A) == 0x150 && A == 0x01);
    assert(GbMode_Kind(Rom, sizeof(Rom)) == kGbMode_GameBoy);

    // jp to somewhere out of jr's reach: a trampoline in the filler before 0x100.
    MakeRom(0x80, (const uint8_t[]){0x00, 0xC3, 0x00, 0x02});
    memset(Rom + 0x68, 0x00, 0x98);
    assert(GbMode_Patch(Rom, sizeof(Rom)) == kGbPatch_Ok);
    assert(Follow(&A) == 0x200 && A == 0x01 && HeaderChecksumOk());
    // ... and no filler to use: refused, ROM untouched.
    MakeRom(0x80, (const uint8_t[]){0x00, 0xC3, 0x00, 0x02});
    for (int i = 0x68; i < 0x100; ++i) Rom[i] = (uint8_t)i;
    uint8_t Before[0x150];
    memcpy(Before, Rom, sizeof(Before));
    assert(GbMode_Patch(Rom, sizeof(Rom)) == kGbPatch_Entry);
    assert(memcmp(Before, Rom, sizeof(Before)) == 0);

    // jp without the nop, and jr entries.
    MakeRom(0x80, (const uint8_t[]){0xC3, 0x50, 0x01, 0x00});
    assert(GbMode_Patch(Rom, sizeof(Rom)) == kGbPatch_Ok && Follow(&A) == 0x150);
    MakeRom(0x80, (const uint8_t[]){0x00, 0x18, 0x4D, 0x00});      // nop / jr $0150
    assert(GbMode_Patch(Rom, sizeof(Rom)) == kGbPatch_Ok && Follow(&A) == 0x150);

    // Color only: patched the same way when asked (forced; the menu asks first).
    MakeRom(0xC0, (const uint8_t[]){0x00, 0xC3, 0x50, 0x01});
    assert(GbMode_Kind(Rom, sizeof(Rom)) == kGbMode_ColorOnly && GbMode_Patch(Rom, sizeof(Rom)) == kGbPatch_Ok);
    assert(Rom[0x143] == 0x00 && HeaderChecksumOk() && Follow(&A) == 0x150 && A == 0x01);
    // Already Game Boy, odd entry: not patched.
    MakeRom(0x00, (const uint8_t[]){0x00, 0xC3, 0x50, 0x01});
    assert(GbMode_Kind(Rom, sizeof(Rom)) == kGbMode_GameBoy && GbMode_Patch(Rom, sizeof(Rom)) == kGbPatch_NotColor);
    MakeRom(0x80, (const uint8_t[]){0xF3, 0xC3, 0x50, 0x01});      // di / jp
    assert(GbMode_Patch(Rom, sizeof(Rom)) == kGbPatch_Entry);
    assert(GbMode_Kind(Rom, 0x100) == kGbMode_Unknown);

    // The list.
    const char *pList = "gbmode-test.txt";
    remove(pList);
    assert(!GbMode_IsOn(pList, "Pokemon Silver.gbc"));
    assert(GbMode_Set(pList, "Pokemon Silver.gbc", true));
    assert(GbMode_Set(pList, "Zelda/Links Awakening DX.gbc", true));
    assert(GbMode_Set(pList, "pokemon silver.GBC", true));          // already there (case ignored)
    assert(GbMode_IsOn(pList, "POKEMON SILVER.gbc") && GbMode_IsOn(pList, "Zelda/Links Awakening DX.gbc"));
    assert(GbMode_Set(pList, "Pokemon Silver.gbc", false));
    assert(!GbMode_IsOn(pList, "Pokemon Silver.gbc") && GbMode_IsOn(pList, "Zelda/Links Awakening DX.gbc"));
    assert(GbMode_Set(pList, "Zelda/Links Awakening DX.gbc", false));
    assert(!GbMode_IsOn(pList, "Zelda/Links Awakening DX.gbc"));
    remove(pList);
    puts("PASS: GAME BOY MODE (header + entry patches, trampoline, forced color-only, refusals, list)");
    return 0;
}
