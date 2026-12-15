#include "stations.h"

#include <cmath>

namespace gasoline {
namespace {

constexpr Station2D kGroundStations[] = {
    {1944.852f, -1769.554f},   // Idlewood, LS
    {2209.816f, 2481.934f},    // Emerald Isle, LV
    {604.8804f, 1705.273f},    // Bone County
    {-2414.49f, 982.081f},     // Juniper Hollow, SF
    {-2244.623f, -2561.828f},  // Angel Pine
    {-1327.512f, 2678.107f},   // El Quebrados
    {-95.1488f, -1174.303f},   // Flint County
    {-1679.982f, 408.9051f},   // Easter Basin, SF
    {652.03f, -571.34f},       // Dillimore
    {-1605.897f, -2714.252f},  // Whetstone
    {-1471.48f, 1864.31f},     // Tierra Robada South
    {1596.5f, 2199.1f},        // Redsands West, LV
    {2145.9f, 2748.16f},       // Spinybed, LV
    {2642.11f, 1106.53f},      // Strip East, LV
    {2117.42f, 920.42f},       // Come-A-Lot, LV
    {1381.68f, 456.26f},       // Montgomery
    {1005.3403f, -936.0178f},  // Temple / Mulholland, LS
    {-741.2739f, 2740.3254f},  // Tierra Robada North
};

constexpr Station3D kAirStations[] = {
    {357.8f, 2539.9f, 16.7f, 25.7f},    // Verdant Meadows
    {1410.4f, 1790.9f, 10.8f, 20.8f},   // LV Airport
    {1434.4f, -2453.4f, 13.5f, 25.5f},  // LS Airport
    {-1164.0f, -199.5f, 14.1f, 25.1f},  // SF Airport
};

constexpr Station3D kBoatStations[] = {
    {-2192.2026f, 2451.7988f, 1.4503f, 5.4503f},   // Bayside Marina
    {-1679.1454f, 1476.4565f, 1.2309f, 5.4503f},   // SF North
    {-1635.8868f, 187.7887f, 0.6777f, 5.4503f},    // Easter Basin Docks
    {192.7418f, -1947.5878f, 1.4659f, 5.4503f},    // Santa Maria Marina
    {2702.3762f, -2294.0823f, 1.4937f, 5.4503f},   // Ocean Docks
    {2313.3f, 514.686f, 1.6188f, 5.4503f},         // Palomino / Fisher's Lagoon
    {258.6f, 2959.2f, 1.0f, 5.4503f},              // LV North Coast
};

}  // namespace

const Station2D* GroundStations(size_t& count) {
    count = sizeof(kGroundStations) / sizeof(kGroundStations[0]);
    return kGroundStations;
}

const Station3D* AirStations(size_t& count) {
    count = sizeof(kAirStations) / sizeof(kAirStations[0]);
    return kAirStations;
}

const Station3D* BoatStations(size_t& count) {
    count = sizeof(kBoatStations) / sizeof(kBoatStations[0]);
    return kBoatStations;
}

float Distance2D(float x1, float y1, float x2, float y2) {
    float dx = x1 - x2;
    float dy = y1 - y2;
    return std::sqrt(dx * dx + dy * dy);
}

float Distance3D(fuel::Position a, fuel::Position b) {
    float dx = a.x - b.x;
    float dy = a.y - b.y;
    float dz = a.z - b.z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

bool InAirRefuelZone(fuel::Position pos) {
    for (const auto& st : kAirStations) {
        if (Distance3D(pos, {st.x, st.y, st.z}) <= kAirZoneRadius) return true;
    }
    return false;
}

bool InBoatRefuelZone(fuel::Position pos) {
    for (const auto& st : kBoatStations) {
        if (Distance3D(pos, {st.x, st.y, st.z}) <= kBoatZoneRadius) return true;
    }
    return false;
}

int FindNearbyLowFuelStation(fuel::Position pos, float* outDist) {
    float bestDist = kNearbyMaxDist + 1.0f;
    int bestIdx = -1;
    for (size_t i = 0; i < sizeof(kGroundStations) / sizeof(kGroundStations[0]); ++i) {
        float d = Distance2D(pos.x, pos.y, kGroundStations[i].x, kGroundStations[i].y);
        if (d < bestDist) {
            bestDist = d;
            bestIdx = static_cast<int>(i);
        }
    }
    if (bestIdx < 0 || bestDist > kNearbyMaxDist || bestDist < kNearbyMinDist) return -1;
    if (outDist) *outDist = bestDist;
    return bestIdx;
}

}  // namespace gasoline
