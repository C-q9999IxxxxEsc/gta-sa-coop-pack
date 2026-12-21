#include "../../TrafficRide.h"

namespace coop::test {

// Two parked cars across the lane, a metre off the bumper: no forward arc clears them, so the ride has to back
// up first. The left of the street is open, and so is everything behind.
struct ReverseOut final : TrafficRide {
    static constexpr float laneY = -1656.875f, startX = 2465.f, wallX = startX - 4.9f;
    std::vector<int> wall;
    float health = 0, x = 0, y = 0, speed = 0, backed = 0, farthest = 1e6f;
    uint32_t started = 0, travelMs = 0, sampledAt = 0;

    void Plan() override {
        // Any traffic density lets boarding finish at walking pace. The street itself stays empty.
        StartRide(true, kWaypoint, .001f, {startX, laneY, 13.5f}, 90.f);
        fixture.QuietStreet();
        Wait("reverse-out", "back away from the parked cars, then drive round them", 25000, [this] {
            auto* v = game::GetVehicle(carHandle);
            if (!Expect(v && rideState.phase == 3 && rideState.usingDirectPhysics, "lost the ride")) return false;
            if (!Expect(wall.size() == 2, "the parked cars were not there")) return false;
            auto pos = v->GetPosition();
            auto fwd = v->Matrix()->forward;
            if (!started) {
                started = frame.gameTime;
                health = v->Health();
            }
            x = pos.x, y = pos.y;
            speed = (v->MoveSpeed().x * fwd.x + v->MoveSpeed().y * fwd.y) * 50.f;
            travelMs = frame.gameTime - started;
            // Westbound: backing up is east of the westernmost point so far.
            farthest = std::min(farthest, x);
            backed = std::max(backed, x - farthest);
            if (travelMs >= sampledAt) {
                Record("driving");
                sampledAt = travelMs + 100;
            }
            if (!Expect(v->Health() >= health, "hit something")) return false;
            return x < wallX - 8.f && Expect(backed >= 1.5f, "got out without reversing");
        });
    }

    void Observe() override {
        TrafficRide::Observe();
        if (!wall.empty() || !game::GetVehicle(carHandle) || !fixture.Stream({560})) return;
        for (float side : {0.f, 4.9f}) {
            game::CVector p{wallX, laneY + side, 13.5f};
            int h = fixture.Ground(p) ? fixture.Vehicle(560, p, true) : -1;
            if (h < 0) return;
            game::script::Cmd(game::script::OP_SET_CAR_HEADING).I(h).F(0.f).Run();
            wall.push_back(h);
        }
    }

    void Metrics(std::ostream& out) const override {
        TrafficRide::Metrics(out);
        out << ",\"travel_ms\":" << travelMs << ",\"x\":" << x << ",\"y\":" << y << ",\"signed_mps\":" << speed
            << ",\"backed_m\":" << backed << ",\"gas\":" << rideState.gasPedal << ",\"brake\":" << rideState.brakePedal
            << ",\"handbrake\":" << int(rideState.handbrake) << ",\"steer\":" << rideState.steerAngle
            << ",\"target_mps\":" << rideState.targetSpeedMps;
    }
};

static Registration<ReverseOut> reverseOut(__FILE__);
}  // namespace coop::test
