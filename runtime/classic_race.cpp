// Races with classic cars (launcher: F1CE_CLASSIC_RACES; menus and grid in hle_frontend.cpp's Lua patch). The classic
// cars were made for Time Trial, which has no pit stops: the pit crew's nose props (0x334A14:
// Animations/pitcrew/Props/NoseOn and NoseOff, the new nose of a stop, slots 7 and 6) are mounted on the car model's
// "pitsnose" node (Models/<car>/CarParts.sg), which the 2006 cars have and the classics lack, so the mount lookup
// 0x3345C8 gets no node and the race load faults on it. A car model without the node asked for gets its "lod0" node
// (every car model has one).
#include <algorithm>
#include <initializer_list>
#include <iterator>

#include "kernel.h"

namespace {
constexpr u32 kToc = 0x70F138, kFindNode = 0x3F8078, kNameHash = 0x3FD19C;

// Calls guest code at addr (not an OPD) and leaves the caller's registers as they were.
u64 call_code(PPUContext& c, u32 addr, std::initializer_list<u64> args) {
    const PPUContext saved = c;
    int i = 0;
    for (u64 a : args) c.r[3 + i++] = a;
    c.r[2] = kToc;
    call_indirect(c, addr);
    const u64 r = c.r[3];
    c = saved;
    return r;
}
}  // namespace

// probe at 0x334674 in 0x3345C8 (a pit crew prop's mount on the car), before the node lookup 0x3F8078(r3 = the car
// model's root, r4 -> the node's name hash)
void prop_mount_probe(PPUContext& c) {
    const u32 root = (u32)c.r[3];
    if (!root || call_code(c, kFindNode, {root, c.r[4]}) != 0) return;
    static u32 lod0 = 0;   // a guest word holding the hash of "lod0" (main thread only)
    if (!lod0) {
        const u32 name = mem::alloc(16);
        memcpy(gmem(name), "lod0", 5);
        lod0 = mem::alloc(16);
        st32(lod0, (u32)call_code(c, kNameHash, {name, 4}));
    }
    static bool logged = false;
    if (!logged) LOG_I("classic race: the car model has no node %08x for a pit crew prop, its lod0 node instead",
                       ld32((u32)c.r[4]));
    logged = true;
    c.r[4] = lod0;
}

// The race takes each player's driving aids from the profile's options (game + 0x9C + 12 n: +0 gearbox, +4, and the aid
// bits at +8: steering, braking, ABS, spin recovery, racing line, markers) in 0x1C3980 (race start), 0x1C32C0
// (game.updateInGameOptions) and 0x1C464C, except for a car whose id is one of the eight classics (Alfa158 Lotus49c
// Lotus72e WilliamsFW06 WilliamsFW18 CooperClimax RenaultRS01 HondaRA272): then only the first word is taken and the
// race keeps its own aids (the racing line showed with it off). That is Time Trial's rule (its Driving Aids menu shows
// those rows OFF for a classic car); outside Time Trial the probes before the first compare of the car id (r8) make a
// classic car's id match none, so it gets the player's aids as a 2006 car does. Game mode = word 0 of the game object,
// mode_testdrive at game + 0x7044 (the Lua constant's field).
void classic_aids_probe(PPUContext& c) {
    static const bool on = [] {
        const char* e = getenv("F1CE_CLASSIC_RACES");
        return e && *e && *e != '0';
    }();
    if (!on) return;
    static constexpr u32 kClassic[] = {0x977A908B, 0x2413A909, 0x2CC26BAE, 0x424AA64D,
                                       0xBCE9BA0B, 0xA61774A6, 0x32B2DF9F, 0xB892100D};
    const u32 id = (u32)c.r[8];
    if (std::find(std::begin(kClassic), std::end(kClassic), id) == std::end(kClassic)) return;
    // the register holding game + 0x9C (the option records) in each of the three functions
    const u32 opts = (u32)(c.cur_fn == 0x1C32C0 ? c.r[29] : c.cur_fn == 0x1C3980 ? c.r[31] : c.r[12]);
    const u32 game = opts - 0x9C, mode = ld32(game), testdrive = ld32(game + 0x7044);
    static int logged = 0;
    if (logged++ < 3)
        LOG_I("classic race: %s aids for car %08x (fn %06x, game mode %u, Time Trial %u, aid bits %04x / %04x)",
              mode == testdrive ? "Time Trial's" : "the player's", id, c.cur_fn, mode, testdrive, ld16(opts + 8),
              ld16(opts + 20));
    if (mode != testdrive) c.r[8] = 0;
}
