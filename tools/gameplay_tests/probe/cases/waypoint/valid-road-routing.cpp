#include <cmath>
#include <vector>

#include "../../Scenario.h"
#include "features/waypoint/Gps.h"
#include "features/waypoint/GpsLogic.h"
#include "shared/config/Config.h"
#include "shared/game/Script.h"

namespace coop::test {
namespace {

constexpr uintptr_t kPaths = 0x96F050;
constexpr uintptr_t kRadarTraces = 0xBA86F0;
constexpr uintptr_t kTargetBlip = game::addr::MenuManager + 0x2C;

constexpr game::CVector kGrove{2490.0f, -1666.0f, 13.5f};
constexpr game::CVector2D kSanFierro{-2020.0f, 150.0f};      // ~4.9 km NW across hills & countryside
constexpr game::CVector2D kOceanTarget{0.0f, -2800.0f};      // Open Pacific ocean south of Los Santos
constexpr game::CVector kSantaMaria{370.0f, -2050.0f, 7.8f}; // Santa Maria Beach
constexpr game::CVector2D kAngelPine{-2150.0f, -2400.0f};    // Straight line crosses open ocean!
constexpr game::CVector kLsAirport{1900.0f, -2500.0f, 13.5f};// Isolated airport runway (flood != 1)
constexpr game::CVector2D kGroveTarget{2490.0f, -1666.0f};

bool BlipAlive(int handle) {
    int i = handle & 0xFFFF;
    if (!handle || i < 0 || i >= 175) return false;
    uintptr_t t = kRadarTraces + (uintptr_t)i * 0x28;
    return (game::Ref<uint8_t>(t + 0x25) & 2) && game::Ref<uint16_t>(t + 0x14) == (uint16_t)(handle >> 16);
}

void ClearMapWaypoint() {
    int& h = game::Ref<int32_t>(kTargetBlip);
    if (h) {
        game::Call<0x587CE0>(h);
        h = 0;
    }
}

bool SetMapWaypoint(game::CVector2D p) {
    ClearMapWaypoint();
    int h = game::Call<0x583820, int>(4, p.x, p.y, 0.0f, 0u, 2, "");
    if (!h) return false;
    game::Call<0x583D70>(h, (uint16_t)41);
    game::Ref<int32_t>(kTargetBlip) = h;
    return BlipAlive(h);
}

void MoveCar(int vehHandle, game::CVector to) {
    game::script::Cmd(game::script::OP_REQUEST_COLLISION).F(to.x).F(to.y).Run();
    game::script::Cmd(game::script::OP_LOAD_SCENE).F(to.x).F(to.y).F(to.z).Run();
    game::script::Cmd(game::script::OP_SET_CAR_COORDINATES).I(vehHandle).F(to.x).F(to.y).F(to.z).Run();
}

struct RouteAudit {
    size_t count = 0;
    size_t invalidNodes = 0;
    size_t waterNodes = 0;
    size_t parkingNodes = 0;
    size_t disabledNodes = 0;
    size_t brokenLinks = 0;
    uint8_t startFlood = 0;
    float progressMeters = 0.0f;
};

RouteAudit AuditLiveRoute(const std::vector<uint32_t>& addrs, game::CVector2D target) {
    using namespace gps::logic;
    RouteAudit a{};
    a.count = addrs.size();
    if (addrs.empty()) return a;

    auto getNodePtr = [](uint32_t addr) -> const uint8_t* {
        uint32_t area = addr & 0xFFFFu;
        uint32_t id = addr >> 16;
        if (area >= node_flags::kExteriorAreaCount) return nullptr;
        const uint8_t* nodes = game::Ref<uint8_t*>(kPaths + 0x804 + area * 4);
        uint32_t numVeh = game::Ref<uint32_t>(kPaths + 0x10C4 + area * 4);
        if (!nodes || id >= numVeh) return nullptr;
        return nodes + id * 0x1C;
    };

    game::CVector2D firstPos{}, lastPos{};
    for (size_t i = 0; i < addrs.size(); ++i) {
        uint32_t addr = addrs[i];
        uint32_t area = addr & 0xFFFFu;
        const uint8_t* n = getNodePtr(addr);
        if (!n) {
            ++a.invalidNodes;
            continue;
        }
        uint32_t flags = game::Field<uint32_t>(n, 0x18);
        uint8_t flood = n[0x17];
        if (i == 0) {
            a.startFlood = flood;
            firstPos = {game::Field<int16_t>(n, 0x08) / 8.0f, game::Field<int16_t>(n, 0x0A) / 8.0f};
        }
        lastPos = {game::Field<int16_t>(n, 0x08) / 8.0f, game::Field<int16_t>(n, 0x0A) / 8.0f};
        if (flags & node_flags::kWaterNode) ++a.waterNodes;
        if (IsParkingNode(flags)) ++a.parkingNodes;
        if (flags & (node_flags::kDisabled | node_flags::kRoadBlock)) ++a.disabledNodes;
        if (!IsValidRoadNode(area, flags) || flood != a.startFlood) ++a.invalidNodes;

        if (i + 1 < addrs.size()) {
            uint32_t nextAddr = addrs[i + 1];
            const uint32_t* links = game::Ref<uint32_t*>(kPaths + 0xA44 + area * 4);
            int16_t base = game::Field<int16_t>(n, 0x10);
            uint32_t nlinks = flags & node_flags::kNumLinksMask;
            bool linked = false;
            if (links && base >= 0) {
                for (uint32_t k = 0; k < nlinks; ++k) {
                    if (links[static_cast<uint32_t>(base) + k] == nextAddr) {
                        linked = true;
                        break;
                    }
                }
            }
            if (!linked) ++a.brokenLinks;
        }
    }
    a.progressMeters = Dist(firstPos, target) - Dist(lastPos, target);
    return a;
}

}  // namespace

// Verifies GPS pathfinding across long distances and challenging terrain in live GTA SA 1.0 US:
// 1) Long cross-map route (Grove Street -> San Fierro ~4.9 km) pushes past unloaded boundaries with valid linked roads.
// 2) Ocean target (Grove Street -> Pacific Ocean) stays strictly on valid land roads (0 water/parking/disabled nodes).
// 3) Ocean-crossing route (Santa Maria Beach -> Angel Pine) routes along valid coastal roads without midpoint water snaps.
// 4) Isolated airport runway start (LS Airport -> Grove Street) starts on main road floodFill == 1 instead of tarmac.
struct ValidRoadRouting final : Scenario {
    int vehHandle = -1;
    bool savedGps = false;
    bool oldGps = true;
    gps::State state{};
    RouteAudit lastAudit{};
    size_t phasesPassed = 0;
    size_t totalInvalid = 0;
    size_t totalBrokenLinks = 0;

    bool AllowInVehicle() const override { return true; }

    bool CheckAudit(const RouteAudit& a, float minProgress, bool requireMainFlood) {
        lastAudit = a;
        totalInvalid += a.invalidNodes + a.waterNodes + a.parkingNodes + a.disabledNodes;
        totalBrokenLinks += a.brokenLinks;
        if (!Expect(a.invalidNodes == 0, "GPS route included invalid CPathNode")) return false;
        if (!Expect(a.waterNodes == 0, "GPS route included water node")) return false;
        if (!Expect(a.parkingNodes == 0, "GPS route included parking spot node")) return false;
        if (!Expect(a.disabledNodes == 0, "GPS route included disabled/roadblock node")) return false;
        if (!Expect(a.brokenLinks == 0, "GPS route had non-adjacent disconnected nodes")) return false;
        if (requireMainFlood && !Expect(a.startFlood == 1, "GPS route trapped on non-main road flood fill"))
            return false;
        return a.progressMeters >= minProgress;
    }

    void Plan() override {
        oldGps = Cfg().gps;
        savedGps = true;
        Cfg().gps = true;
        ClearMapWaypoint();
        fixture.QuietStreet();
        fixture.Teleport(kGrove);

        Setup("vehicle", "spawn car on Grove Street and set cross-map San Fierro waypoint", 10000, [this] {
            game::CVector spot = kGrove;
            if (!fixture.Stream({445}) || !fixture.Ground(spot)) return false;
            vehHandle = fixture.Vehicle(445, spot);
            if (!Expect(vehHandle >= 0, "car spawn failed")) return false;
            game::script::Cmd(game::script::OP_WARP_CHAR_INTO_CAR).I(fixture.player).I(vehHandle).Run();
            auto* me = game::FindPlayerPed(0);
            if (!Expect(me && me->InVehicle() && me->Vehicle() == game::GetVehicle(vehHandle),
                        "warp into car failed"))
                return false;
            return Expect(SetMapWaypoint(kSanFierro), "San Fierro map waypoint creation failed");
        });

        Wait("long-cross-map", "Grove -> San Fierro resolves valid linked road route with strong forward progress",
             10000, [this] {
                 state = gps::DebugState();
                 if (!state.waypoint.active || state.waypoint.nodes < 30) return false;
                 auto addrs = gps::DebugRouteAddrs(false);
                 if (addrs.size() < 30) return false;
                 RouteAudit a = AuditLiveRoute(addrs, kSanFierro);
                 if (a.progressMeters < 1000.0f) return false;  // wait for requested path areas to finish streaming
                 if (!CheckAudit(a, 1000.0f, true)) return false;
                 ++phasesPassed;
                 if (!Expect(SetMapWaypoint(kOceanTarget), "ocean map waypoint creation failed")) return false;
                 Record("long cross-map verified; set ocean waypoint");
                 return true;
             });

        Wait("ocean-target", "Grove -> Pacific Ocean stays strictly on valid land road nodes", 8000, [this] {
            state = gps::DebugState();
            if (!state.waypoint.active || state.waypoint.nodes < 10 ||
                gps::logic::Dist(state.waypoint.target, kOceanTarget) > 5.0f)
                return false;
            auto addrs = gps::DebugRouteAddrs(false);
            if (addrs.size() < 10) return false;
            RouteAudit a = AuditLiveRoute(addrs, kOceanTarget);
            if (a.progressMeters < 500.0f) return false;
            if (!CheckAudit(a, 500.0f, true)) return false;
            ++phasesPassed;
            MoveCar(vehHandle, kSantaMaria);
            if (!Expect(SetMapWaypoint(kAngelPine), "Angel Pine map waypoint creation failed")) return false;
            Record("ocean target verified; moved to Santa Maria Beach -> Angel Pine");
            return true;
        });

        Wait("ocean-crossing-bay", "Santa Maria Beach -> Angel Pine follows valid coastal roads without water snaps",
             10000, [this] {
                 state = gps::DebugState();
                 if (!state.waypoint.active || state.waypoint.nodes < 15 ||
                     gps::logic::Dist(state.waypoint.target, kAngelPine) > 5.0f)
                     return false;
                 auto addrs = gps::DebugRouteAddrs(false);
                 if (addrs.size() < 15) return false;
                 RouteAudit a = AuditLiveRoute(addrs, kAngelPine);
                 if (a.progressMeters < 400.0f) return false;
                 if (!CheckAudit(a, 400.0f, true)) return false;
                 ++phasesPassed;
                 MoveCar(vehHandle, kLsAirport);
                 if (!Expect(SetMapWaypoint(kGroveTarget), "Grove Street waypoint creation failed")) return false;
                 Record("coastal bay route verified; moved to LS Airport runway -> Grove");
                 return true;
             });

        Wait("airport-runway-escape", "LS Airport runway -> Grove starts on main road network (floodFill == 1)",
             10000, [this] {
                 state = gps::DebugState();
                 if (!state.waypoint.active || state.waypoint.nodes < 5 ||
                     gps::logic::Dist(state.waypoint.target, kGroveTarget) > 5.0f)
                     return false;
                 auto addrs = gps::DebugRouteAddrs(false);
                 if (addrs.size() < 5) return false;
                 RouteAudit a = AuditLiveRoute(addrs, kGroveTarget);
                 if (a.progressMeters < 50.0f) return false;
                 if (!CheckAudit(a, 50.0f, true)) return false;
                 ++phasesPassed;
                 return true;
             });
    }

    void Observe() override { state = gps::DebugState(); }

    void Reset() override {
        ClearMapWaypoint();
        if (savedGps) {
            Cfg().gps = oldGps;
            savedGps = false;
        }
    }

    void Details(std::ostream& out) const override {
        out << ",\"phases\":" << phasesPassed << ",\"start_flood\":" << int(lastAudit.startFlood)
            << ",\"progress_m\":" << int(lastAudit.progressMeters);
    }

    void Metrics(std::ostream& out) const override {
        out << ",\"nodes\":" << lastAudit.count << ",\"invalid\":" << totalInvalid
            << ",\"broken_links\":" << totalBrokenLinks;
    }
};

static Registration<ValidRoadRouting> validRoadRouting(__FILE__);

}  // namespace coop::test
