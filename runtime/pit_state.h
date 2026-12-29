#pragma once

// Where a car is in the pits: car +0x68, bits 28-31 (zone, from the ground under the car) and 23-25 (phase of the stop).
// Zones of one visit in a race, in this order (checked in logs of real visits, 2026-12-29):
//   6 track -> 3 entry road -> 2 pit lane, first part -> 1 pit lane with the boxes -> 5 -> 4 exit road -> 6 track
//   7 = on the grid / start line, 0 = other sessions
// Phases: 0 none, 2 driving in the lane, 3 turning into the box, 4 standing in the box, 5 waiting behind the team mate,
//   7 released from the box

#include "kernel.h"

namespace pit {
enum Zone : u32 { kLaneBoxes = 1, kLaneStart = 2, kEntryRoad = 3, kExitRoad = 4, kLaneEnd = 5 };

inline u32 zone_of(u32 car68) { return car68 >> 28; }
inline u32 phase_of(u32 car68) { return (car68 >> 23) & 7u; }
inline bool on_track(u32 zone) { return zone == 0 || zone > 5; }
inline bool in_lane(u32 zone) { return zone == kLaneBoxes || zone == kLaneStart; }
inline bool leaving(u32 zone) { return zone == kLaneEnd || zone == kExitRoad; }
inline bool stopped_in_box(u32 phase) { return phase == 4; }
}  // namespace pit
