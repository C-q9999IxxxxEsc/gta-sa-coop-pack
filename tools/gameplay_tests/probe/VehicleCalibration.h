#pragma once
#include "PedRideHelpers.h"
#include "Scenario.h"
#include "shared/api/VehicleDriveApi.h"
#include <iomanip>

namespace coop::test::calibration {
struct Start {
    game::CVector position;
    float heading;
};
constexpr Start runway{{1530.f, -2493.f, 13.5f}, 270.f};
enum class Sweep { Step, Ramp, Pulse, Alternate, BrakeLaunch };
struct Trial {
    const char* name;
    float gas;
    uint32_t accelerateMs, measureMs;
    float steer, brake;
    Sweep sweep = Sweep::Step;
    uint32_t interval = 0; // Pulse/Alternate: ticks per phase; BrakeLaunch: brake duration in ms
    float resumeGas = 0;
    Start start = runway;

    drive::ControlOverride Control(uint32_t t, uint32_t tick) const {
        drive::ControlOverride u{};
        if (t < accelerateMs) {
            u.gasPedal = gas;
            return u;
        }
        const auto ms = t - accelerateMs;
        u.steerAngle = steer;
        u.brakePedal = brake;
        switch (sweep) {
        case Sweep::Step: break;
        case Sweep::Ramp: u.steerAngle *= float(ms)/measureMs; break;
        case Sweep::Pulse:
            // Three release ticks between pulses. Use ticks so the 33/47 ms
            // alternation cannot turn an onset measurement into a held brake.
            if (tick % (interval+3) >= interval) {
                u.brakePedal = 0;
                u.gasPedal = resumeGas;
            }
            break;
        case Sweep::Alternate:
            // Even tick counts give each direction the same 33/47 ms pairs.
            if ((tick/interval)%2) u.steerAngle = -steer;
            u.gasPedal = resumeGas;
            break;
        case Sweep::BrakeLaunch:
            if (ms >= interval) {
                u.brakePedal = 0;
                u.gasPedal = resumeGas;
            }
            break;
        }
        return u;
    }
};
template<const auto& trials>
struct VehicleCalibration final : Scenario {
    game::CVector starts[std::size(trials)]{};
    int car = -1, driver = -1;
    const drive::Api* api = nullptr;
    std::ofstream log;
    size_t index = 0;
    uint32_t since = 0, last = 0, samples = 0, phaseTick = 0;
    float peak = 0;

    bool AllowInVehicle() const override { return true; }

    void Plan() override {
        fixture.QuietStreet();
        auto start = trials[0].start.position;
        fixture.Teleport({start.x, start.y-4, start.z});
        Setup("admiral", "spawn an isolated Admiral on the test road", 10000, [this] {
            if (!fixture.Stream({445, 21})) return false;
            for (size_t i=0; i<std::size(trials); i++) {
                starts[i] = trials[i].start.position;
                if (!fixture.Ground(starts[i])) return false;
            }
            api = drive::Bind(pedride::FindModExport<drive::GetApi>(L"coop", L"coop.asi", "CoopGetVehicleDriveApiV1"));
            if (!Expect(api && api->setControlOverride && api->clearControlOverride, "vehicle API unavailable") ||
                !Expect(pedride::SpawnDriverInCar(fixture,445,21,starts[0],trials[0].start.heading,car,driver),
                        "spawn failed")) return false;
            // Keep the car streamed and in the same passenger configuration as a ride.
            game::script::Cmd(game::script::OP_WARP_CHAR_INTO_CAR_AS_PASSENGER).I(fixture.player).I(car).I(0).Run();
            log.open("calibration.jsonl");
            log << std::setprecision(9);
            since = frame.gameTime;
            return Expect(log.good(), "cannot open calibration log");
        });
        Wait("measure", "complete all control sweeps without damage", 90000, [this] {
            auto* v = game::GetVehicle(car);
            if (!Expect(v && v->Matrix() && v->ModelIndex() == 445 && game::GetPed(fixture.player)->VehicleIfIn() == v,
                        "lost calibration vehicle") ||
                !Expect(v->Driver() && v->Driver() == game::GetPed(driver), "lost calibration driver") ||
                !Expect(v->Health() >= 999, "damage during calibration")) return false;
            auto now = frame.gameTime;
            if (now == last) return false;
            last = now;
            const auto& test = trials[index];
            uint32_t elapsed = now - since;
            constexpr uint32_t settle = 1000;
            drive::ControlOverride u{};
            if (elapsed < settle) u.brakePedal = 1;
            else {
                uint32_t t = elapsed - settle;
                u = test.Control(t, phaseTick);
                if (t >= test.accelerateMs) ++phaseTick;
                auto p = v->GetPosition(), vel = v->MoveSpeed()*50.f;
                peak = std::max(peak,vel.Length2D());
                log << "{\"run_id\":\"" << RunId() << "\",\"trial\":\"" << test.name << "\",\"ms\":" << t
                    << ",\"game_ms\":" << now << ",\"dt_s\":" << game::TimeStep()/50.f
                    << ",\"pos\":[" << p.x << ',' << p.y << ',' << p.z << "],\"heading_rad\":" << v->GetHeading()
                    << ",\"vel_mps\":[" << vel.x << ',' << vel.y << ',' << vel.z << "],\"yaw_rad_s\":" << v->TurnSpeed().z*50.f
                    << ",\"steer_rad\":" << v->SteerAngle() << ",\"gas\":" << v->GasPedal()
                    << ",\"brake\":" << v->BrakePedal() << ",\"health\":" << v->Health()
                    << ",\"forward_z\":" << v->Matrix()->forward.z
                    // 1.0 US: gear address passed to transmission at 6B27E3;
                    // wheel-pair reads/writes at 6A55E4/6A5737, 6A5AB2/6A5C05.
                    << ",\"gear\":" << int(game::Field<uint8_t>(v, 0x4B4))
                    << ",\"wheel_state\":[";
                for (int w=0; w<4; ++w)
                    log << (w ? "," : "") << game::Field<int32_t>(v, 0x968 + 4*w);
                log << "]}\n";
                ++samples;
                if (t >= test.accelerateMs + test.measureMs) {
                    log.flush();
                    Record(test.name);
                    if (!Expect(log.good() && peak > 3, "missing samples or no acceleration")) return false;
                    if (++index == std::size(trials)) return true;
                    using namespace game::script;
                    const auto& start = starts[index];
                    Cmd(OP_SET_CAR_COORDINATES).I(car).F(start.x).F(start.y).F(start.z+.1f).Run();
                    Cmd(OP_SET_CAR_HEADING).I(car).F(trials[index].start.heading).Run();
                    v->MoveSpeed() = {};
                    v->TurnSpeed() = {};
                    u = {};
                    u.brakePedal = 1;
                    since = now;
                    phaseTick = 0;
                    peak = 0;
                }
            }
            Expect(api->setControlOverride(car,&u) != 0, "drive override refused");
            return false;
        });
    }

    void Metrics(std::ostream& out) const override {
        out << ",\"trials\":" << index << ",\"samples\":" << samples << ",\"peak_mps\":" << peak
            << ",\"tick_steering\":true";
    }
    void Reset() override {
        if (api && car >= 0) api->clearControlOverride(car);
        log.close();
    }
};
} // namespace coop::test::calibration
