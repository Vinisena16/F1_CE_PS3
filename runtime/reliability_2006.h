#pragma once

#include <algorithm>
#include <array>

namespace reliability2006 {
struct Team { const char* id; double completion; };
inline constexpr std::array<Team, 11> teams{{
    {"Renault", .96}, {"Ferrari", .95}, {"McLaren", .90}, {"Toyota", .90},
    {"Honda", .87}, {"BMW", .84}, {"ToroRosso", .80}, {"SuperAguri", .77},
    {"RedBull", .75}, {"Williams", .73}, {"Midland", .70}
}};

// Initial balance assumption; measure separately from mechanical retirements.
inline constexpr double other_dnf = .02;
enum class Fault { none, engine, gearbox, suspension };
struct Plan { Fault fault{}; double fraction{}; };

inline Plan schedule(double completion, double uniform) {
    const double risk = std::max(0.0, 1.0 - completion / (1.0 - other_dnf));
    if (uniform >= risk) return {};
    // A single uniform draw partitions the failure budget into three equal
    // component bands. Position within the band sets the time after lap two.
    const double position = 3.0 * uniform / risk;
    const int band = std::min(2, static_cast<int>(position));
    constexpr Fault faults[]{Fault::engine, Fault::gearbox, Fault::suspension};
    return {faults[band], position - band};
}
}
