#pragma once
#include <iomanip>
#include <set>
#include "TrafficRide.h"
#include "RideRecorder.h"

namespace coop::test {

template<bool junction>
struct DowntownRide final : TrafficRide {
    static constexpr game::CVector2D goal = junction ? game::CVector2D{1640.625f, -1440.875f}
                                                    : game::CVector2D{1342.5f, -1280.75f};
    static constexpr uint32_t limit = junction ? 35000 : 120000;
    bool entered = false, cleared = false;
    askride::probe::GetPlanFn getPlan = nullptr;
    askride::probe::GetPlannerStateFn getPlanner = nullptr;
    askride::probe::PlannerState planner{};
    askride::probe::Plan plan{};
    RideRecorder recorder;
    uint32_t started = 0, travel = 0, idle = 0, progressAt = 0, sampleAt = 0, lastHit = 0;
    uint32_t reverses = 0, repositions = 0, nextRecord = 250, stoppedAt = 0;
    uint8_t lastRecovery = 0;
    float best = 1e6f, remaining = 0, speed = 0, health = 1000;
    int hits = 0;
    game::CVector pos{};
    std::set<int> traffic, crossing, ahead, passed;

    void SampleTraffic(game::CVehicle* car) {
        auto* pool = game::VehiclePool();
        if (!pool || !car->Matrix()) return;
        auto fwd = car->Matrix()->forward;
        for (int i = 0; i < pool->size; ++i) {
            if (pool->byteMap[i] < 0) continue;
            auto* v = reinterpret_cast<game::CVehicle*>(pool->objects + i * game::kVehiclePoolElemSize);
            if (v == car || v->CreatedBy() != 1 || !v->Driver() || v->IsTrain()) continue;
            auto d = v->GetPosition() - pos;
            if (std::fabs(d.z) > 3.5f || d.Length2D() > 35.f) continue;
            int id = game::GetVehicleRef(v);
            auto vel = v->MoveSpeed();
            float along = d.x * fwd.x + d.y * fwd.y;
            float side = d.y * fwd.x - d.x * fwd.y;
            float parallel = vel.x * fwd.x + vel.y * fwd.y;
            float lateral = vel.y * fwd.x - vel.x * fwd.y;
            if (vel.Length2D() > .04f) { // >2 m/s, exclude parked traffic
                traffic.insert(id);
                if (along > 0 && std::fabs(lateral) > 2 * std::fabs(parallel) && side * lateral < 0)
                    crossing.insert(id);
            }
            if (std::fabs(side) > 7 || !v->Matrix()) continue;
            auto other = v->Matrix()->forward;
            if (other.x * fwd.x + other.y * fwd.y < .8f) continue;
            if (along > 5) ahead.insert(id);
            if (along < -5 && ahead.count(id)) passed.insert(id);
        }
    }

    void Observe() override {
        TrafficRide::Observe();
        // Include acceleration and any wait for a gap in the elapsed time.
        if (rideState.phase == 3) {
            if (!started) getPlan = pedride::FindModExport<askride::probe::GetPlanFn>(
                L"AskForRide", L"AskForRide.asi", "AskForRideGetProbePlanV1");
            if (!started) getPlanner = pedride::FindModExport<askride::probe::GetPlannerStateFn>(
                L"AskForRide", L"AskForRide.asi", "AskForRideGetPlannerStateV1");
            planner.size = sizeof(planner);
            if (getPlanner) getPlanner(&planner);
            plan.size = sizeof(plan);
            bool validPlan = getPlan && getPlan(&plan);
            if (!started) started = frame.gameTime;
            recorder.Sample(frame.gameTime, frame.gameTime - started, game::GetVehicle(carHandle),
                            rideState, validPlan ? &plan : nullptr);
            reverses = rideState.reverseCount;
            repositions = rideState.repositionCount;
        } else if (started) {
            recorder.Sample(frame.gameTime, frame.gameTime - started, game::GetVehicle(carHandle), rideState, nullptr);
        }
    }

    void Plan() override {
        recorder.Start(RunId());
        if (junction) {
            StartRide(true, goal, 1.75f, {1890.f, -1498.f, 3.2f}, 90.f);
            Setup("approach", "GPS follows the westbound ramp", 1500, [this] {
                drive::RoadPoint points[2];
                if (gps::CopyWaypointRoute(points, 2, nullptr) != 2) return false;
                return Expect(points[1].x < points[0].x && points[0].y > -1505 && points[0].z < 6,
                              "wrong approach road or deck");
            });
        } else {
            // Board on the through road at the west end of Grove.
            StartRide(true, goal, 1.75f, {2344.625f, -1643.5f, 14.3f}, 0.f);
        }
        Wait("downtown", junction ? "clear both turns and arrive within 35 seconds" :
             "arrive at the Downtown waypoint in traffic within 120 seconds", limit + 15000, [this] {
            auto* v = game::GetVehicle(carHandle);
            bool arrived = rideState.phase == 5;
            if (!Expect(v && started, "ride vehicle lost")) return false;
            auto prev = travel;
            travel = frame.gameTime - started;
            pos = v->GetPosition();
            speed = v->MoveSpeed().Length2D() * 50.f;
            remaining = std::hypot(pos.x - goal.x, pos.y - goal.y);
            if (!Expect(v->Driver() && v->Driver() == game::GetPed(driverHandle), "driver left the ride") ||
                !Expect(game::GetPed(fixture.player)->VehicleIfIn() == v, "passenger left the ride") ||
                !Expect(rideState.vehHandle == carHandle && (arrived || rideState.phase == 3),
                        "lost ride before arrival")) return false;
            if (speed < 1.f) {
                idle += travel - prev;
                if (!stoppedAt) stoppedAt = travel;
                else if (prev - stoppedAt < 1000 && travel - stoppedAt >= 1000) Record("stalled");
            } else stoppedAt = 0;
            if (rideState.recoveryStage != lastRecovery) {
                lastRecovery = rideState.recoveryStage;
                Record("recovery change");
            }
            if (v->Health() < health) {
                if (!hits || travel - lastHit > 500) ++hits;
                lastHit = travel;
            }
            health = v->Health();
            if (remaining < best - 8.f) {
                best = remaining;
                progressAt = travel;
            }
            if (travel >= sampleAt) {
                if (!sampleAt) Record("GPS driving");
                SampleTraffic(v);
                CheckGpsStability();
                if (travel >= nextRecord) {
                    Record("progress");
                    nextRecord += 250;
                }
                sampleAt = travel + 100;
            }
            if (!entered && std::hypot(pos.x - 1769.f, pos.y + 1470.f) < 12 && pos.z > 10) {
                entered = true;
                Record("junction entry");
            }
            if (entered && !cleared && std::hypot(pos.x - 1749.f, pos.y + 1440.f) < 12 && pos.z > 10) {
                cleared = true;
                Record("junction exit");
            }
            if (!Expect(travel <= limit, "driving deadline") ||
                !Expect(!repositions, "emergency reposition") ||
                !Expect(health >= 700.f, "serious damage") ||
                !Expect(travel - progressAt < (junction ? 12000u : 20000u), "no progress toward waypoint")) return false;
            if (!arrived) {
                Expect(rideState.hurry, "lost Hurry mode");
                return false;
            }
            if (!Expect(remaining <= 31 && std::fabs(pos.z - 13.5f) < 3.5f, "arrival away from waypoint") ||
                !Expect(!junction || cleared, "missed the junction") ||
                !Expect(traffic.size() >= (junction ? 4u : 10u) && !crossing.empty(),
                        "insufficient moving or crossing traffic")) return false;
            Record("arrived downtown");
            return true;
        });
    }

    void Reset() override {
        recorder.Close();
        TrafficRide::Reset();
    }

    void Metrics(std::ostream& out) const override {
        out << ",\"reverse_count\":" << reverses << ",\"reposition_count\":" << repositions
            << ",\"planner_enabled\":" << int(planner.enabled) << ",\"planner_active\":" << int(planner.active)
            << ",\"planner_candidates\":" << planner.candidateCount
            << ",\"gps_route_switches\":" << gpsRouteSwitches
            << ",\"travel_ms\":" << travel << ",\"stationary_ms\":" << idle << ",\"health\":" << health
            << ",\"damage_events\":" << hits << ",\"moving_cars\":" << traffic.size()
            << ",\"crossing_cars\":" << crossing.size() << ",\"passed\":" << passed.size()
            << ",\"remaining_m\":" << remaining << ",\"speed_mps\":" << speed
            // Preserve the float coordinates used by the 12 m junction checks.
            << std::setprecision(9) << ",\"x\":" << pos.x << ",\"y\":" << pos.y << ",\"z\":" << pos.z
            << ",\"threat\":" << int(rideState.primaryThreat) << ",\"steer\":" << rideState.steerAngle
            << ",\"target_mps\":" << rideState.targetSpeedMps << ",\"route_nodes\":" << rideState.routeNodes
            << ",\"phase\":" << int(rideState.phase) << ",\"hurry\":" << int(rideState.hurry);
    }

    void Details(std::ostream& out) const override {
        auto* car = game::GetVehicle(carHandle);
        if (!car || !car->Matrix() || !started) return;
        auto fwd = car->Matrix()->forward;
        auto right = car->Matrix()->right;
        auto here = car->GetPosition();
        auto* driver = game::GetPed(driverHandle);
        out << ",\"driver_id\":" << driverHandle << ",\"driver_seated\":" << int(driver && car->Driver() == driver)
            << ",\"driver_state\":" << (driver ? int(driver->PedState()) : -1)
            << ",\"driver_health\":" << (driver ? driver->Health() : 0.f)
            << ",\"forward\":[" << fwd.x << ',' << fwd.y << "],\"recovery\":" << int(rideState.recoveryStage)
            << ",\"gas\":" << rideState.gasPedal << ",\"brake\":" << rideState.brakePedal
            << ",\"handbrake\":" << int(rideState.handbrake) << ",\"nearby\":[";
        bool first = true;
        auto nearby = [&](game::CPhysical* entity, bool ped) {
            auto d = entity->GetPosition() - here;
            if (d.Length2D() > 38.f || std::fabs(d.z) > 6.f) return;
            auto vel = entity->MoveSpeed() - car->MoveSpeed();
            auto* v = ped ? nullptr : static_cast<game::CVehicle*>(entity);
            int id = ped ? game::GetPedRef(static_cast<game::CPed*>(entity)) : game::GetVehicleRef(v);
            if (!first) out << ',';
            first = false;
            out << "{\"kind\":\"" << (ped ? "ped" : "vehicle") << "\",\"id\":" << id
                << ",\"model\":" << entity->ModelIndex() << ",\"ahead\":" << d.x*fwd.x + d.y*fwd.y
                << ",\"right\":" << d.x*right.x + d.y*right.y << ",\"dz\":" << d.z
                << ",\"rel_fwd\":" << (vel.x*fwd.x + vel.y*fwd.y)*50.f
                << ",\"rel_right\":" << (vel.x*right.x + vel.y*right.y)*50.f
                << ",\"heading\":" << entity->GetHeading();
            if (v) out << ",\"driver\":" << int(v->Driver() != nullptr) << ",\"brake\":" << v->BrakePedal();
            out << '}';
        };
        if (auto* pool = game::VehiclePool()) {
            for (int i = 0; i < pool->size; ++i) {
                if (pool->byteMap[i] < 0) continue;
                auto* v = reinterpret_cast<game::CVehicle*>(pool->objects + i * game::kVehiclePoolElemSize);
                if (v != car) nearby(v, false);
            }
        }
        if (auto* pool = game::PedPool()) {
            for (int i = 0; i < pool->size; ++i) {
                if (pool->byteMap[i] < 0) continue;
                auto* p = reinterpret_cast<game::CPed*>(pool->objects + i * game::kPedPoolElemSize);
                if (!p->InVehicle() && p->Health() > 0) nearby(p, true);
            }
        }
        out << ']';
        if (getPlan) {
            out << ",\"rays\":[";
            for (int i = 0; i < 7; ++i) out << (i ? "," : "") << plan.rays[i];
            out << "],\"lane_shift\":" << plan.laneShift << ",\"pursuit\":[" << plan.lookX << ',' << plan.lookY << ']';
            out << ",\"decision\":" << plan.decision << ",\"turn_m\":" << plan.turnMeters
                << ",\"cap_mps\":" << plan.speedCap << ",\"shift\":" << plan.shift << ",\"candidates\":[";
            for (int i = 0; i < 3; ++i)
                out << (i ? "," : "") << '[' << plan.freeMeters[i] << ',' << plan.reason[i] << ']';
            out << ']';
        }
        drive::RoadPoint points[2];
        if (gps::CopyWaypointRoute(points, 2, nullptr) == 2)
            out << ",\"gps_start\":[" << points[0].x << ',' << points[0].y << ',' << points[0].z
                << "],\"gps_next\":[" << points[1].x << ',' << points[1].y << ',' << points[1].z << ']';
    }
};

}  // namespace coop::test
