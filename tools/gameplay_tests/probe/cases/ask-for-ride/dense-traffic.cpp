#include "../../TrafficRide.h"

namespace coop::test {

struct DenseTraffic final : TrafficRide {
    // Westbound: a queue in the ride's lane and staggered cars on its right.
    // Left is open. Leave 32 m after the queue to merge and accelerate.
    static constexpr float laneY = -1656.875f;
    static constexpr float lastX = 2384.f;
    std::vector<int> blockers;
    float health = 0, speed = 0, x = 0, y = 0, clearance = 100;
    uint32_t started = 0, travelMs = 0;
    int passed = 0;

    void Plan() override {
        StartRide(true);
        Setup("queue", "stage two rows of stopped traffic", 2000, [this] {
            auto* v = game::GetVehicle(carHandle);
            if (!v) return false;
            health = v->Health();
            for (int i = 0; i < 8; ++i) {
                game::CVector p{lastX + 42.f - 6.f * i, laneY + (i % 2 ? 3.3f : 0.f), 13.5f};
                int h = SpawnBlocker(p);
                if (!Expect(h >= 0, "failed to create traffic queue")) return false;
                blockers.push_back(h);
            }
            started = frame.gameTime;
            Record("queue spawned");
            return true;
        });
        Wait("clear-queue", "pass all eight cars and regain cruising speed on the next open stretch", 12000, [this] {
            auto* v = game::GetVehicle(carHandle);
            if (!CheckPass(v)) return false;
            auto pos = v->GetPosition();
            x = pos.x;
            y = pos.y;
            speed = -v->MoveSpeed().x * 50.f;
            travelMs = frame.gameTime - started;
            if (!Expect(rideState.hurry && travelMs <= 8500, "too slow through traffic")) return false;
            if (!Expect(v->Health() >= health && std::fabs(y - laneY) < 6.f, "damage or left road")) return false;
            int count = 0;
            for (int h : blockers) {
                auto* car = game::GetVehicle(h);
                if (!Expect(car != nullptr, "traffic despawned")) return false;
                auto at = car->GetPosition();
                if (std::fabs(at.x - x) <= 4.f) clearance = std::min(clearance, std::fabs(at.y - y));
                if (x < at.x - 5.f) ++count;
            }
            if (!Expect(clearance >= 2.1f, "insufficient lateral clearance")) return false;
            if (count != passed) {
                passed = count;
                Record("passed traffic");
            }
            if (x > lastX - 32.f) return false;
            if (!Expect(passed == 8 && speed >= 14.f && std::fabs(y - laneY) <= 1.8f,
                        "failed to merge and accelerate into open road")) return false;
            Record("open road");
            return true;
        });
    }

    void Metrics(std::ostream& out) const override {
        TrafficRide::Metrics(out);
        out << ",\"blockers\":" << blockers.size() << ",\"passed\":" << passed << ",\"travel_ms\":" << travelMs
            << ",\"west_mps\":" << speed << ",\"clearance_m\":" << clearance << ",\"x\":" << x << ",\"y\":" << y;
    }
};

static Registration<DenseTraffic> denseTraffic(__FILE__);
}  // namespace coop::test
