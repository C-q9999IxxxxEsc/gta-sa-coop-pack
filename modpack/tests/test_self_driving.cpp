// The C++ side of the driver: settings, routes and handing over the controls. The planner is tested in tests/driving.
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "config.h"
#include "drive/VehicleDriveApi.h"
#include "driving/planner_driver.h"
#include "game/PlayerInput.h"
#include "game/PlayerSteering.h"
#include "game/game_sa.h"
#include "gps/waypoint.h"
#include "ini_text.h"
#include "NativeCases.h"

namespace {

using namespace selfdrive;
using drive::RoadPoint;

void TestPlayerDriveVehicles() {
    struct VehicleFixture : sa::CVehicle { unsigned char fields[0x594]; } v{};
    for (int type = 0; type <= 11; ++type) {
        v.VehicleSubClass() = type;
        assert(drive::SupportsPlayerDrive(&v) == (type == 0 || type == 1 || type == 9 || type == 10));
        assert(v.IsBike() == (type == 9 || type == 10));
    }
    v.VehicleSubClass() = sa::VEHICLE_TYPE_BMX;
    assert(drive::HasDrivePower(&v));
    v.VehicleSubClass() = sa::VEHICLE_TYPE_BIKE;
    assert(!drive::HasDrivePower(&v));
    v.VehicleFlagsLo() = 0x10;
    assert(drive::HasDrivePower(&v));
    sa::Field<uint8_t>(&v, 0x42D) = 2;
    assert(!drive::HasDrivePower(&v));
}

void TestPlayerDriveHandoff() {
    // Holding the car reads its forward speed via the 1.0 US vehicle view.
    struct CarFixture : sa::CVehicle { unsigned char fields[0xA18]; } car{};
    PlannerDriverState state;
    drive::Api api{};
    api.setControlOverride = [](int32_t handle, const drive::ControlOverride* cmd) {
        assert(handle == 42 && cmd->brakePedal == 1.f && cmd->gasPedal == 0.f && cmd->handbrake);
        return 1;
    };
    auto hold = [&] {
        return TickLivePlannerDriver(&car, 42, api::Mode::Hold, {}, {}, state, &api, 5000, true);
    };
    const auto held = hold();
    assert(held.inControl && held.handbrake && held.brakePedal == 1.f && !held.onGpsRoute);
    api.setControlOverride = [](int32_t, const drive::ControlOverride*) { return 0; };
    assert(!hold().inControl);
    api.setControlOverride = nullptr;
    assert(!hold().inControl);
    const auto result = TickLivePlannerDriver(&car, 42, api::Mode::Normal,
                                              {0, 100, true}, {}, state, nullptr, 5000, true);
    planner::State planned;
    planner::sd_state(state.planner.get(), &planned);
    assert(!result.inControl && !planned.active);
}

void TestStopsAtClosedRoad() {
    PlannerDriverState state;
    state.hasRoute = true;
    state.route = {{0, 0, 10}, {0, 100, 10}, {0, 110, 10}};
    state.routeReach = drive::kRoadClosed;
    assert(!AtClosedRoad(state, {2, 50, 10}, 0));    // a long way to go
    assert(!AtClosedRoad(state, {2, 98, 10}, 8));    // still rolling
    assert(AtClosedRoad(state, {2, 98, 10}, .2f));   // held up 12 m before it
    assert(AtClosedRoad(state, {2, 108, 10}, 3));
    assert(AtClosedRoad(state, {2, 114, 10}, 3));    // past its end
    assert(!AtClosedRoad(state, {60, 110, 10}, 0));  // on another road
    state.routeReach = 1.f;
    assert(!AtClosedRoad(state, {2, 110, 10}, 0));
}

// Runs the code that replaces GTA's multiplication, with esi and st0 as at 0x6B2A2E.
float SteerThroughStub(void* car, float factor) {
    float out{};
    __asm__ volatile("flds %1\n\tcalll *%2\n\tfstps %0"
                     : "=m"(out) : "m"(factor), "r"(&CoopPlayerSteerStub), "S"(car)
                     : "cc", "memory", "st", "st(1)", "st(2)", "st(3)", "st(4)", "st(5)", "st(6)", "st(7)");
    return out;
}

void TestPlayerSteeringStub() {
    assert(coop::kPlayerSteerFactorCode[0] == 0xD8 && coop::kPlayerSteerFactorCode[2] == 0x94);
    alignas(4) unsigned char ours[0x500]{}, other[0x500]{};
    const float steer = .2f;
    std::memcpy(ours + 0x494, &steer, sizeof steer);
    std::memcpy(other + 0x494, &steer, sizeof steer);
    // Manual driving: nothing named, GTA's factor stands.
    CoopFullSteerCar = nullptr;
    assert(SteerThroughStub(ours, .5f) == .1f);
    // Another car neither gains the full angle nor uses up our turn.
    CoopFullSteerCar = ours;
    assert(SteerThroughStub(other, .5f) == .1f && CoopFullSteerCar == ours);
    assert(SteerThroughStub(ours, .5f) == steer);
    // One tick only.
    assert(!CoopFullSteerCar && SteerThroughStub(ours, .5f) == .1f);
}

void TestConfig() {
    assert(ini::ParseKey(" off ", 'G', "OFF") == 0);
    assert(ini::ParseKey("g", 0, "OFF") == 'G');
    assert(ini::ParseKey("0x47", 0, "OFF") == 0x47);
    assert(ini::ParseKey("SPACE", 0, "OFF") == 0x20);
    assert(ini::ParseKey("F6", 0, "OFF") == 0x75);
    assert(ini::ParseKey("not-a-key", 'K', "OFF") == 'K');

    assert(ini::KeyLabel('G') == "G");
    assert(ini::KeyLabel(0x20) == "SPC");
    assert(ini::KeyLabel(0x75) == "F6");

    const std::string ini =
        "; SelfDriving config test\n"
        "[General]\n"
        "Enabled=1\n"
        "ArrivalRadius=22.0\n"
        "WaypointAutoClearGraceRadius=10.0 ; clamped up to ArrivalRadius\n"
        "[Planner]\n"
        "Enabled=0 ; ignored: planner enablement is not configurable\n"
        "ReplanIntervalMs=90\n"
        "HorizonSeconds=3.8\n"
        "PredictionRangeMeters=75\n"
        "NormalSpeedMps=29 ; clamped to 28\n"
        "HurrySpeedMps=20 ; clamped up to normal speed\n"
        "CorneringGrip=0.55\n"
        "RoadsideSearchMeters=1.5\n"
        "HardVehicleMarginMeters=0.7\n"
        "HardPedMarginMeters=1.0\n"
        "FollowCrossTrackGain=0.8\n"
        "FollowHeadingGain=0.9\n"
        "FollowSpeedKp=3.1\n"
        "[Keys]\n"
        "AutoDriveKey=P\n"
        "OverlayKey=F8\n"
        "HurryKey=SPACE\n";
    Config cfg = ParseConfigText(ini);
    assert(cfg.enabled == true);
    assert(std::fabs(cfg.arrivalRadius - 22.0f) < 0.01f);
    assert(std::fabs(cfg.waypointAutoClearGraceRadius - 22.0f) < 0.01f);
    assert(cfg.planner.replanIntervalMs == 90);
    assert(std::fabs(cfg.planner.horizonSec - 3.8f) < 0.01f);
    assert(std::fabs(cfg.planner.predictionRangeM - 75.f) < 0.01f);
    assert(std::fabs(cfg.planner.normalSpeedMps - 28.f) < 0.01f);
    assert(std::fabs(cfg.planner.hurrySpeedMps - 28.f) < 0.01f);
    assert(std::fabs(cfg.planner.corneringGrip - 0.55f) < 0.01f);
    assert(std::fabs(cfg.planner.roadsideSearchM - 1.5f) < 0.01f);
    assert(std::fabs(cfg.planner.hardVehicleMarginM - 0.7f) < 0.01f);
    assert(std::fabs(cfg.planner.hardPedMarginM - 1.0f) < 0.01f);
    assert(std::fabs(cfg.planner.followCrossTrackGain - 0.8f) < 0.01f);
    assert(std::fabs(cfg.planner.followHeadingGain - 0.9f) < 0.01f);
    assert(std::fabs(cfg.planner.followSpeedKp - 3.1f) < 0.01f);
    assert(cfg.autoDriveKey == 'P' && cfg.overlayKey == 0x77 && cfg.overlay == 1);
    assert(ParseConfigText("[General]\nOverlay=7\n").overlay == 3);
    assert(Config{}.autoDriveKey == 'I');
    assert(ParseConfigText("[Keys]\nAutoDriveKey=OFF\n").autoDriveKey == 0);
    assert(cfg.hurryKey == 0x20);
}

void TestConfigUpgrade() {
    // A default nobody edited moves to the current value, an edited one stays, comments and line endings survive.
    const std::string old = "; my notes\r\n[Planner]\r\nLaneCenteringWeight=0.04\r\nComfortWeight=0.04\r\n";
    const std::string upgraded = UpgradeConfigText(old);
    assert(upgraded.find("; my notes\r\n[Planner]\r\nLaneCenteringWeight=0.25\r\nComfortWeight=0.025\r\n") != std::string::npos);
    assert(UpgradeConfigText(upgraded) == upgraded);
    const std::string edited = "ConfigVersion=0\n[Planner]\nLaneCenteringWeight=0.3\n";
    assert(UpgradeConfigText(edited) == "ConfigVersion=3\n[Planner]\nLaneCenteringWeight=0.3\n");
    const std::string prior = "ConfigVersion=2\n[Planner]\nNormalSpeedMps=18 ; pace\n";
    assert(UpgradeConfigText(prior) == "ConfigVersion=3\n[Planner]\nNormalSpeedMps=25.0 ; pace\n");
    const std::string custom = "ConfigVersion=2\n[Planner]\nNormalSpeedMps=21.5\n";
    assert(ParseConfigText(UpgradeConfigText(custom)).planner.normalSpeedMps == 21.5f);
    // Choosing the old value on a current file is an edit too.
    const std::string chosen = "ConfigVersion=3\n[Planner]\nLaneCenteringWeight=0.04\nNormalSpeedMps=18\n";
    assert(UpgradeConfigText(chosen) == chosen);
}

void TestLegacySettings() {
    std::string ride =
        "; Rides\n[General]\nEnabled=0\n; Metres\nArrivalRadius=25\nAllowCops=1\n"
        "\n[Planner]\n; Old default\nLaneCenteringWeight=0.04\nClearanceRecoveryMeters=2.5\n"
        "HurrySpeedMps=30\nNormalSpeedMps=18\n"
        "\n[Keys]\nAskRideKey=HOST\nHurryKey=H\nAutoDriveKey=P\n";
    std::string drive =
        "ConfigVersion=1\n[General]\nEnabled=1\nArrivalRadius=18.0\n[Planner]\nLaneCenteringWeight=1.10\n"
        "NormalSpeedMps=18.0\nHurrySpeedMps=45.0\n[Keys]\nAutoDriveKey=I\nHurryKey=Y\n";
    assert(MoveLegacySettings(ride, drive));
    assert(ride == "; Rides\n[General]\nEnabled=0\nAllowCops=1\n\n[Keys]\nAskRideKey=HOST\nHurryKey=H\n");
    assert(drive ==
           "ConfigVersion=1\n[General]\nEnabled=1\nArrivalRadius=25\n[Planner]\nLaneCenteringWeight=1.10\n"
           "NormalSpeedMps=18.0\nHurrySpeedMps=30\n[Keys]\nAutoDriveKey=P\nHurryKey=H\n");
    // Later loads leave both files alone.
    const std::string settled = drive;
    assert(!MoveLegacySettings(ride, drive) && drive == settled);
}

void TestWaypoint() {
    assert(std::fabs(WaypointDistance(0.0f, 0.0f, 3.0f, 4.0f) - 5.0f) < 0.001f);
    assert(HasArrivedAtWaypoint(12.0f, 18.0f) == true);
    assert(HasArrivedAtWaypoint(18.0f, 18.0f) == true);
    assert(HasArrivedAtWaypoint(18.5f, 18.0f) == false);
    assert(HasArrivedAtWaypoint(-1.0f, 18.0f) == false);

    assert(ClassifyWaypointState(true, true, 120.0f, 18.0f, 45.0f) == WaypointState::Present);
    assert(ClassifyWaypointState(false, true, 30.0f, 18.0f, 45.0f) == WaypointState::MissingAutoClearedAtArrival);
    assert(ClassifyWaypointState(false, true, 150.0f, 18.0f, 45.0f) == WaypointState::MissingManualClear);
    assert(ClassifyWaypointState(false, false, 10.0f, 18.0f, 45.0f) == WaypointState::MissingManualClear);
}

void TestRoutes() {
    // The GPS drops passed points and may reveal more of a long route. Neither restarts the planner.
    const std::vector<RoadPoint> route = {{0, 0}, {0, 200}, {0, 500}, {80, 500}};
    assert(ContinuesRoute(route, route));
    assert(ContinuesRoute(route, {{0, 200}, {0, 500}, {80, 500}}));
    assert(ContinuesRoute(route, {{0, 200}, {0, 500}, {80, 500}, {160, 500}}));
    // Knocked back along its road, the car gets the points it had passed again.
    assert(ContinuesRoute({{0, 200}, {0, 500}, {80, 500}}, route));
    assert(!ContinuesRoute(route, {{0, 0}, {80, 100}, {80, 500}}));
    assert(!ContinuesRoute(route, {{0, 200}, {0, 500}, {-80, 500}}));
    assert(!ContinuesRoute(route, {{0, 200}, {0, 0}}));             // turned round
    assert(!ContinuesRoute(route, {{0, 200, 8}, {0, 500, 8}}));     // the deck above
    assert(!ContinuesRoute({}, route) && !ContinuesRoute(route, {}));
    // Out and back on one road: past the tip only the way back is left.
    const std::vector<RoadPoint> turnaround = {{0, 0}, {0, 100}, {0, 200}, {0, 100}, {0, 0}, {90, 0}};
    assert(ContinuesRoute(turnaround, {{0, 200}, {0, 100}, {0, 0}, {90, 0}}));
}

}  // namespace

int main(int argc, char** argv) {
    NativeCases cases(argc, argv);
    if (cases("player-drive-vehicles")) TestPlayerDriveVehicles();
    if (cases("player-drive-handoff")) TestPlayerDriveHandoff();
    if (cases("stops-at-closed-road")) TestStopsAtClosedRoad();
    if (cases("player-steering-stub")) TestPlayerSteeringStub();
    if (cases("config")) TestConfig();
    if (cases("config-upgrade")) TestConfigUpgrade();
    if (cases("legacy-settings")) TestLegacySettings();
    if (cases("waypoint")) TestWaypoint();
    if (cases("routes")) TestRoutes();
    return cases.Result();
}
