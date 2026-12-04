// Races with classic cars (launcher: F1CE_CLASSIC_RACES; menus and grid in hle_frontend.cpp's Lua patch). The classic
// cars were made for Time Trial, which has no pit stops: the pit crew's nose props (0x334A14:
// Animations/pitcrew/Props/NoseOn and NoseOff, the new nose of a stop, slots 7 and 6) are mounted on the car model's
// "pitsnose" node (Models/<car>/CarParts.sg), which the 2006 cars have and the classics lack, so the mount lookup
// 0x3345C8 gets no node and the race load faults on it. A car model without the node asked for gets its "lod0" node
// (every car model has one).
#include <initializer_list>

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
