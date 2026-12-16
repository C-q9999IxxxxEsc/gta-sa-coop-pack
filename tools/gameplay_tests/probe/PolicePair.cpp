#include "PoliceResponse.h"
#include <windows.h>

namespace coop::test {
using namespace game;

// The coordinator only relays fixture barriers and network IDs. FPOL, player
// state and NPC state must traverse the normal client/server path.
void PoliceResponse::Signal(const char* name) {
    std::ofstream("barrier.tmp") << RunId() << ' ' << officerNet << ' ' << suspectNet;
    Expect(MoveFileA("barrier.tmp", (std::string(name) + ".out").c_str()), "cannot publish barrier");
}

bool PoliceResponse::Signalled(const char* name) {
    std::ifstream input(std::string(name) + ".in");
    if (!input) return false;
    std::string run;
    uint16_t c = 0, s = 0;
    input >> run >> c >> s;
    if (!Expect(input && run == RunId() && c && s && c != s &&
                (!officerNet || (c == officerNet && s == suspectNet)), "wrong fixture barrier")) return false;
    officerNet = c;
    suspectNet = s;
    return true;
}

bool PoliceResponse::ResolvePair(int model) {
    if (!fixture.Stream({model, 284, 280, 7}) || !Signalled("roster")) return false;
    ambient::Ped c{}, s{};
    if (!real.network(peer, officerNet, &c) || !real.network(peer, suspectNet, &s) || !c.patrolSeat) return false;
    auto* driver = GetPed(c.id.handle);
    auto* v = driver ? driver->VehicleIfIn() : nullptr;
    if (!v || v->ModelIndex() != model || v->Driver() != driver) return false;
    vehicle = GetVehicleRef(v);
    officer = c.id.handle;
    suspect = s.id.handle;
    Record("pair resolved");
    return true;
}

bool PoliceResponse::MirrorWalk() {
    if (expired) {
        if (!Expect(last.seat == -1 && last.stable && !last.foot, "mirror left after stale nomination")) return false;
        if (frame.now - rejectedAt < 1500) return false;
        Record("mirror still seated");
        Signal("converged");
        return true;
    }
    if (!Signalled("patrol")) return false;
    auto* ped = GetPed(officer);
    if (!Expect(ped && !ped->InVehicle() && last.foot && last.seat == -2, "mirror returned to vehicle")) return false;
    if (!walk.since) {
        walk.since = frame.gameTime;
        walk.origin = ped->GetPosition();
        Record("mirror walk start");
    }
    walk.distance = (ped->GetPosition() - walk.origin).Length2D();
    if (frame.gameTime - walk.since < 600 || walk.distance < 1.f) return false;
    Record("mirror converged");
    Signal("converged");
    return true;
}

void PoliceResponse::PlanPair(int model) {
    ArrangeDriver(model);
    if (Observer()) {
        Wait("mirror-exit", "remote driver visibly leaves the vehicle", 10000, [this] {
            if (Signalled("expired")) {
                expired = true;
                rejectedAt = frame.now;
                Record("expired notification");
                return true;
            }
            if (!last.foot || last.seat != -2 || GetPed(officer)->InVehicle()) return false;
            Record("mirror exited");
            Signal("exited");
            return true;
        });
        Wait("convergence", "mirror moves 1m on foot after owner patrol", 20000, [this] { return MirrorWalk(); });
        return;
    }
    Wait("selection", "one assignment if fresh, none if expired", 6000, [this] { return expired || Assigned(); });
    Wait("exit", "owner exits under matching response", 8000, [this] { return expired || Exited(); });
    Wait("mirror-exit", "observer confirms exit", 5000, [this] { return expired || (Signalled("exited") && EndIncident()); });
    Wait("release", "response retired and script record cleared", 3000, [this] { return expired || Released(); });
    Wait("patrol", "owner walks 1.5m on patrol", 12000, [this] {
        if (expired) return true;
        if (!Walking(1.5f, 800)) return false;
        Record("patrol confirmed");
        Signal("patrol");
        return true;
    });
    Wait("convergence", "observer confirms recovery", 6000, [this] {
        if (expired && !Expect(last.seat == -1 && last.stable && !last.foot, "owner left after stale nomination"))
            return false;
        return Signalled("converged");
    });
}
}  // namespace coop::test
