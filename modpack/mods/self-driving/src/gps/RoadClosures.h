#pragma once
// Roads the player cannot drive through, and roads a script switched off. No GTA memory reads: Gps.cpp fills RoadState.
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace coop::gps::logic {

// Closed or open as one.
enum class Closure : uint8_t {
    SanFierroGate,  // the main gate of San Fierro airport: as the others, and open while $7200 is 1 ("Mike Toreno")
    AirportGates,   // main.scm's APGATE: from outside they open only near a player with 180 flying skill
    Barriers1,      // the IPL files with the roadblocks round Los Santos, and those before San Fierro and Las Venturas:
    Barriers2,      // the story removes them (missions LA1FIN2 and SYN7)
    Count
};

struct ClosingLine {
    Closure closure;
    float ax, ay, bx, by, z;  // across the road, at its height
};

// The gates are where main.scm puts them, the barriers where the IPL files do, each line across the nearest road. With
// all barriers closed the road map falls into Los Santos, San Fierro and Las Venturas with the country round them.
// The gates of Los Santos airport have no road through them.
// From inside a gate opens for everyone (APGATE: within 4.5 m of the point 5.2 m behind it), so its line closes the road
// only to a car that has a on its right and b on its left: the way in.
constexpr ClosingLine kClosingLines[] = {
    {Closure::SanFierroGate, -1540, -436, -1551, -425, 5},  // San Fierro airport
    {Closure::AirportGates, -1227, 50, -1219, 58, 13},      // San Fierro airport, from the freeway
    {Closure::AirportGates, -1222, 65, -1214, 73, 12},
    {Closure::AirportGates, 1708, 1615, 1703, 1600, 9},     // Las Venturas airport
    {Closure::Barriers1, 54, -1551, 59, -1512, 4},          // cuntw_roadblockld
    {Closure::Barriers1, 27, -1363, 2, -1332, 9},           // cuntw_roadblock01ld
    {Closure::Barriers1, -6, -1352, -30, -1320, 10},        // cuntw_roadblock02ld
    {Closure::Barriers1, -974, -268, -934, -275, 36},       // cuntw_roadblock04ld
    {Closure::Barriers1, -963, -417, -1001, -403, 35},      // cuntw_roadblock05ld
    {Closure::Barriers1, -67, -918, -103, -901, 16},        // CE_Flintwat01ld
    {Closure::Barriers1, 81, -1267, 106, -1298, 13},        // CE_Flintintld
    {Closure::Barriers2, -2656, 1541, -2696, 1541, 60},     // sfw_roadblock1ld
    {Closure::Barriers2, -2667, 2058, -2707, 2058, 55},     // sfw_roadblock2ld
    {Closure::Barriers2, -2657, 1240, -2696, 1229, 54},     // sfw_roadblock3ld
    {Closure::Barriers2, -2730, 2340, -2769, 2333, 71},     // sfn_roadblockld
    {Closure::Barriers2, 457, 599, 424, 576, 18},           // cn2_roadblock01ld
    {Closure::Barriers2, 621, 364, 588, 341, 18},           // cn2_roadblock02ld
    {Closure::Barriers2, -161, 474, -122, 464, 11},         // cn2_roadblock03ld
    {Closure::Barriers2, -174, 264, -213, 275, 11},         // cn2_roadblock04ld
    {Closure::Barriers2, 1713, 389, 1675, 402, 29},         // CE_Makospan1ld
    {Closure::Barriers2, -1578, 609, -1607, 637, 41},       // sfse_roadblock1
    {Closure::Barriers2, -1127, 1085, -1157, 1111, 38},     // sfse_roadblock3
    {Closure::Barriers2, -1827, 410, -1793, 372, 16},       // sfse_roadblock4
    {Closure::Barriers2, -1881, 148, -1865, 172, 37},       // sfse_roadblock5
};

constexpr bool IsGate(Closure closure) { return closure == Closure::SanFierroGate || closure == Closure::AirportGates; }

// Where a car stops before the line. A roadblock's blocks lie up to 16 m along the road.
constexpr float StopBefore(Closure closure) { return IsGate(closure) ? 6.0f : 20.0f; }

// One SWITCH_ROADS_ON or _OFF the game still remembers.
struct RoadSwitch {
    float minX, maxX, minY, maxY, minZ, maxZ;
    bool off;
    bool operator==(const RoadSwitch&) const = default;
};

struct RoadState {
    std::vector<RoadSwitch> switches;  // in the order the scripts made them
    std::array<bool, static_cast<size_t>(Closure::Count)> closed{};

    bool& operator[](Closure c) { return closed[static_cast<size_t>(c)]; }
    bool operator[](Closure c) const { return closed[static_cast<size_t>(c)]; }
    bool operator==(const RoadState&) const = default;
};

}  // namespace coop::gps::logic
