#include "cart_mapper.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static CartMapperInfo_t Decode(uint8_t Type)
{
    CartMapperInfo_t Info;
    assert(CartMapper_Decode(Type, &Info));
    return Info;
}

static void TestDecode(void)
{
    static const uint8_t Supported[] = {
        0x00, 0x01, 0x02, 0x03, 0x05, 0x06, 0x08, 0x09,
        0x0f, 0x10, 0x11, 0x12, 0x13,
        0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e,
    };
    CartMapperInfo_t Info;
    for (size_t i = 0; i < sizeof(Supported); ++i)
    {
        assert(CartMapper_Decode(Supported[i], &Info));
        assert(Info.Type == Supported[i]);
    }
    assert(!CartMapper_Decode(0x0b, &Info));
    assert(!CartMapper_Decode(0x20, &Info));
    assert(!CartMapper_Decode(0x22, &Info));
    assert(!CartMapper_Decode(0xfc, &Info));
    assert(strcmp(CartMapper_TypeName(0x22),
                  "MBC7+SENSOR+RUMBLE+RAM") == 0);
}

static void TestGeometry(void)
{
    uint32_t RamSize;
    CartMapperInfo_t Info = Decode(0x06);
    assert(CartMapper_ResolveGeometry(&Info, 256 * 1024, 0, &RamSize));
    assert(RamSize == 512);
    assert(!CartMapper_ResolveGeometry(&Info, 512 * 1024, 0, &RamSize));

    Info = Decode(0x1b);
    assert(CartMapper_ResolveGeometry(&Info, 8 * 1024 * 1024,
                                      128 * 1024, &RamSize));
    assert(RamSize == 128 * 1024);

    Info = Decode(0x1e);
    assert(CartMapper_ResolveGeometry(&Info, 4 * 1024 * 1024,
                                      64 * 1024, &RamSize));
    assert(!CartMapper_ResolveGeometry(&Info, 4 * 1024 * 1024,
                                       128 * 1024, &RamSize));

    Info = Decode(0x09);
    assert(CartMapper_ResolveGeometry(&Info, 32 * 1024, 8 * 1024,
                                      &RamSize));
    assert(!CartMapper_ResolveGeometry(&Info, 32 * 1024, 32 * 1024,
                                       &RamSize));
}

static void TestRomPlans(void)
{
    CartMapperPlan_t Plan;
    CartMapperInfo_t Info = Decode(0x1b);
    assert(CartMapper_PlanRomBank(&Info, 0x101, &Plan));
    assert(Plan.WindowAddress == 0x4000 && Plan.WriteCount == 2);
    assert(Plan.Writes[0].Address == 0x3000 && Plan.Writes[0].Value == 1);
    assert(Plan.Writes[1].Address == 0x2000 && Plan.Writes[1].Value == 1);
    assert(CartMapper_PlanRomBank(&Info, 0, &Plan));
    assert(Plan.WindowAddress == 0 && Plan.WriteCount == 0);

    Info = Decode(0x06);
    assert(CartMapper_PlanRomBank(&Info, 15, &Plan));
    assert(Plan.WriteCount == 1 && Plan.Writes[0].Address == 0x2100 &&
           Plan.Writes[0].Value == 15);
    assert(!CartMapper_PlanRomBank(&Info, 16, &Plan));

    Info = Decode(0x03);
    assert(CartMapper_PlanRomBank(&Info, 0x20, &Plan));
    assert(Plan.WindowAddress == 0 && Plan.WriteCount == 2);
    assert(Plan.Writes[0].Address == 0x6000 && Plan.Writes[0].Value == 1);
    assert(Plan.Writes[1].Address == 0x4000 && Plan.Writes[1].Value == 1);
}

// Reads every bank the way a backup does: a write that wouldn't change anything
// since the last bank is left out. Clone: a repro cartridge with one bank
// register at 0x2000-0x3fff (seen on a repro of a 1 MB MBC5 game: its bank 1
// came out as bank 0).
static void TestMbc5Banks(bool Clone, uint32_t Banks)
{
    const CartMapperInfo_t Info = Decode(0x1b);
    unsigned Low = 1, High = 0, One = 1;
    int Sent[2] = {-1, -1};         // 0x2000, 0x3000
    for (uint32_t Bank = 0; Bank < Banks; ++Bank)
    {
        CartMapperPlan_t Plan;
        assert(CartMapper_PlanRomBank(&Info, Bank, &Plan));
        for (size_t i = 0; i < Plan.WriteCount; ++i)
        {
            const uint8_t Value = Plan.Writes[i].Value;
            const bool IsHigh = Plan.Writes[i].Address >= 0x3000;
            if (Sent[IsHigh] == Value) continue;
            Sent[IsHigh] = Value;
            if (IsHigh) High = Value & 1; else Low = Value;
            One = Value;
        }
        if (Bank == 0) assert(Plan.WindowAddress == 0x0000);
        else assert(Plan.WindowAddress == 0x4000 && Bank == (Clone ? One : (High << 8 | Low)));
    }
}

static void TestRamAndRestorePlans(void)
{
    CartMapperPlan_t Plan;
    CartMapperInfo_t Info = Decode(0x1e);
    assert(CartMapper_PlanRamBank(&Info, 7, &Plan));
    assert(Plan.WriteCount == 1 && Plan.Writes[0].Address == 0x4000 &&
           Plan.Writes[0].Value == 7);
    assert(!CartMapper_PlanRamBank(&Info, 8, &Plan));
    assert(CartMapper_PlanRestore(&Info, &Plan));
    assert(Plan.WriteCount == 4);
    assert(Plan.Writes[2].Address == 0x3000 && Plan.Writes[2].Value == 0);
    assert(Plan.Writes[3].Address == 0x2000 && Plan.Writes[3].Value == 1);

    Info = Decode(0x1b);
    assert(CartMapper_PlanRamBank(&Info, 15, &Plan));

    Info = Decode(0x06);
    assert(CartMapper_PlanRamBank(&Info, 0, &Plan));
    assert(Plan.WriteCount == 0);
    assert(!CartMapper_PlanRamBank(&Info, 1, &Plan));
    assert(CartMapper_PlanRestore(&Info, &Plan));
    assert(Plan.WriteCount == 2 && Plan.Writes[1].Address == 0x2100);
}

int main(void)
{
    TestDecode();
    TestGeometry();
    TestRomPlans();
    TestMbc5Banks(false, 512);
    TestMbc5Banks(true, 256);
    TestRamAndRestorePlans();
    puts("cart_mapper_test: PASS");
    return 0;
}
