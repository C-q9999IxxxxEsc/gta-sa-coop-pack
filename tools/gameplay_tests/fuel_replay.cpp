// Replay the solo Gasoline fixtures against a fresh FuelSim, without GTA or the ASI.
#include "FuelFlight.h"
#include "fuel_sim.h"
#include <cmath>
#include <iostream>
#include <string>

namespace {
using namespace fueltrace;
using Trace = std::vector<const Tick*>;
using std::runtime_error;
using std::to_string;

void Validate(const Header& header, const Trace& ticks) {
    if (header.scenario < Drain || header.scenario > Canister || header.handle < 0 ||
        header.prefix > 1 || header.recorded > trace::MaxTicks || header.recorded < header.count ||
        (!header.prefix && header.count != header.recorded)) throw runtime_error("invalid fuel header");
    const auto& start = ticks.front()->frame;
    if (!start.isHost || (header.scenario != Drain && start.playerMoney < 1000))
        throw runtime_error("expected a solo host with fixture funds");
    bool driving = false, bought = false, seeded = false;
    uint16_t net = 0;
    uint32_t index = 0, now = 0;
    for (auto t : ticks) {
        const auto& f = t->frame;
        const auto& v = t->car;
        if (t->index != ++index || !f.now || f.now < now || !f.ready || f.restarting ||
            f.world != start.world || f.local != start.local || !f.isHost || f.paused || f.menuActive || f.saving ||
            f.scene || f.prologue || f.mission || f.playerArea || f.playerMoney < 0 ||
            t->pump < -1 || t->pump > 1 || t->nearby < -1 || t->nearby > 1 || t->buy > 1)
            throw runtime_error("invalid frame or clock at tick " + to_string(index));
        now = f.now;
        if (t->buy) {
            if (header.scenario != Canister || driving || bought || v.valid || !f.playerOnFoot ||
                !f.playerAlive || !f.playerControllable || !f.playerStopped || t->pump != 1)
                throw runtime_error("invalid purchase input");
            bought = true;
        }
        if (v.valid) {
            if (v.handle != header.handle || v.model != 445 || v.subclass || v.isDriver != 1 || v.isMirror ||
                v.valid != 1 || v.isPassenger || f.playerOnFoot || v.engineOn > 1 || v.owner != f.local ||
                v.wrecked || (net && net != v.netId) || !std::isfinite(v.speed) || !std::isfinite(v.gasPedal))
                throw runtime_error("invalid vehicle identity or state");
            net = v.netId;
        } else if (driving) throw runtime_error("lost vehicle");
        if (t->seed != -1) {
            if (!driving || seeded || t->seedHandle != v.handle || t->seed != (header.scenario == Drain ? 57 : 30) ||
                v.engineOn != (header.scenario == Drain) || bought != (header.scenario == Canister))
                throw runtime_error("invalid fuel seed or baseline");
            seeded = true;
        } else if (t->seedHandle != -1) throw runtime_error("missing seed quantity");
        if (t->held != (seeded && header.scenario == Canister)) throw runtime_error("invalid hold input");
        if (seeded && (!v.stopped || t->pump != (header.scenario == Station)))
            throw runtime_error("invalid refuel location or motion");
        if (seeded && header.scenario == Drain &&
            (v.speed > 1.f || v.gasPedal >= 0.98f || !std::isfinite(v.health) || v.health < 500.f))
            throw runtime_error("expected an undamaged idling car");
        driving = v.valid;
    }
    if (!seeded) throw runtime_error("missing fuel seed");
}

// Keep effects from this run. Replaying a bad build's later balances or engine
// flags as authoritative would contaminate a comparison with the corrected build.
struct Trial {
    const Tick* tick = nullptr;
    int money = 0, payments = 0, commands = 0, engine = -1;
    std::string failure;

    void Check(const char* rule, int expected, int actual) {
        if (expected != actual && failure.empty())
            failure = std::string(rule) + " at tick " + to_string(tick->index) + ": expected " +
                      to_string(expected) + ", observed " + to_string(actual);
    }
};
Trial trial;

fuel::Api MakeApi() {
    fuel::Api api{};
    api.size = sizeof(api);
    api.version = fuel::Version;
    api.frame = [](fuel::Frame* out) {
        *out = trial.tick->frame;
        out->playerMoney = trial.money;
    };
    api.playerVehicle = [](fuel::Vehicle* out) {
        *out = trial.tick->car;
        if (out->valid) out->engineOn = uint8_t(trial.engine);
        return int(out->valid);
    };
    api.resolveHandle = [](int handle, fuel::Vehicle* out) {
        if (!trial.tick->car.valid || trial.tick->car.handle != handle) throw runtime_error("missing handle input");
        *out = trial.tick->car;
        out->engineOn = uint8_t(trial.engine);
        return 1;
    };
    api.nearPump = [](fuel::Position pos, float radius, fuel::Position* out) {
        const auto& t = *trial.tick;
        auto expected = t.car.valid ? t.car.pos : t.frame.playerPos;
        if (t.pump < 0 || out || radius != (t.car.valid ? 5.f : 3.f) || std::memcmp(&pos, &expected, sizeof(pos)))
            throw runtime_error("missing pump input");
        return int(t.pump);
    };
    api.nearestVehicle = [](fuel::Position pos, float radius, fuel::Vehicle* out) {
        const auto& t = *trial.tick;
        if (t.nearby < 0 || radius != 3.5f || std::memcmp(&pos, &t.frame.playerPos, sizeof(pos)))
            throw runtime_error("missing nearby vehicle input");
        *out = t.nearest;
        return int(t.nearby);
    };
    api.testOverride = [](uint8_t* buy, uint8_t* held, int* handle, int* seed) {
        const auto& t = *trial.tick;
        *buy = t.buy;
        *held = t.held;
        *handle = t.seedHandle;
        *seed = t.seed;
        return int(t.buy || t.held || t.seed >= 0);
    };
    api.setEngine = [](uint32_t world, int handle, uint8_t on, float) {
        trial.Check("engine-world", trial.tick->frame.world, world);
        trial.Check("engine-target", trial.tick->car.handle, handle);
        ++trial.commands;
        trial.engine = on;
        return 1;
    };
    api.chargeMoney = [](uint32_t world, int delta) {
        trial.Check("payment-world", trial.tick->frame.world, world);
        trial.Check("valid-debit", 1, delta < 0 && delta >= -trial.money);
        if (!trial.failure.empty()) return 0;
        ++trial.payments;
        trial.money += delta;
        return 1;
    };
    return api;
}

std::string Replay(const Header& header, const Trace& ticks) {
    trial = {};
    gasoline::FuelSim sim;
    const auto api = MakeApi();
    int initial = trial.money = ticks.front()->frame.playerMoney;
    uint32_t previous = 0, elapsed = 0;
    bool seeded = false, bought = false;
    for (auto t : ticks) {
        trial.tick = t;
        if (t->car.valid && trial.engine < 0) trial.engine = t->car.engineOn;
        bought |= t->buy;
        seeded |= t->seed >= 0;
        if (seeded) elapsed += std::min(250u, t->frame.now - previous);
        previous = t->frame.now;
        sim.Tick(api, {}, nullptr);

        int cost = bought ? 150 : 0, count = bought ? 1 : 0;
        trial.Check("canister-inventory", bought && elapsed < 2000, sim.HasCanister());
        if (seeded) {
            const auto& v = t->car;
            auto rec = v.netId ? sim.FindByNetId(v.netId) : sim.FindByHandle(v.handle);
            if (!rec) return "missing fuel record at tick " + to_string(t->index);
            int fuel = rec->fuel;
            if (header.scenario == Drain) {
                trial.Check("idle-drain", std::max(54, 57 - int(elapsed / 2000)), fuel);
            } else if (header.scenario == Station) {
                int expected = std::min(1000, 30 + int(60 * elapsed / 1000));
                if (!(elapsed && elapsed % 50 == 0 && expected < 1000 && fuel == expected - 1))
                    trial.Check("station-fill-rate", expected, fuel);
                count = elapsed / 1000;
                cost = count * 20;
                int extra = elapsed % 1000;
                if (fuel == 1000 && extra >= 250) {
                    cost += (20 * extra + 500) / 1000;
                    ++count;
                }
            } else {
                trial.Check("canister-refill", elapsed < 2000 ? 30 : 1000, fuel);
            }
            trial.Check("refueling", header.scenario == Station && fuel < 1000, rec->refueling);
            trial.Check("stall-threshold", fuel < 55, rec->stalledByFuel);
            trial.Check("engine-threshold", fuel >= 55, trial.engine);
            trial.Check("engine-commands", header.scenario == Drain ? fuel < 55 : fuel >= 55, trial.commands);
        }
        trial.Check(header.scenario == Station ? "station-price" : "balance", -cost, trial.money - initial);
        trial.Check("charge-count", count, trial.payments);
        if (!trial.failure.empty()) return trial.failure;
    }
    if (!header.prefix && sim.LastFuel() != (header.scenario == Drain ? 54 : 1000))
        throw runtime_error("capture ended before completion");
    return {};
}
}  // namespace

int main(int argc, char** argv) try {
    if (argc == 3 && std::string(argv[1]) == "--validate") {
        Header header;
        auto inputs = trace::Read<Tick>(argv[2], header);
        Trace ticks;
        for (auto& t : inputs) ticks.push_back(&t);
        Validate(header, ticks);
        const auto& start = ticks.front()->frame;
        std::cout << "{\"world\":" << start.world << ",\"local\":" << int(start.local)
                  << ",\"scenario\":" << header.scenario << ",\"handle\":" << header.handle
                  << ",\"prefix\":" << int(header.prefix) << ",\"recorded\":" << header.recorded
                  << ",\"ticks\":" << ticks.size()
                  << ",\"truncated\":" << (header.truncated ? "true" : "false") << "}\n";
        return 0;
    }
    if (argc != 2 && argc != 3) throw runtime_error("expected capture [reduced-output] or --validate capture");
    Header header;
    auto inputs = trace::Read<Tick>(argv[1], header);
    Trace ticks;
    for (auto& t : inputs) ticks.push_back(&t);
    Validate(header, ticks);
    auto failure = Replay(header, ticks);
    std::cout << (failure.empty() ? "PASS" : "FAIL") << " gasoline/"
              << (header.scenario == Drain ? "drain" : header.scenario == Station ? "station" : "canister")
              << (header.prefix ? " (prefix)" : "") << " / " << ticks.size() << " ticks / "
              << trial.payments << " payment(s), $" << ticks.front()->frame.playerMoney - trial.money << '\n';
    if (failure.empty()) return 0;
    std::cout << failure << '\n';
    if (argc == 3) {
        // A missing intermediate frame can change the clamped clock. Keep
        // the contiguous prefix through the first failing decision.
        auto failed = trial.tick->index;
        // A purchase can fail before the seed; keep the scenario's identity
        // and seed in that case, too, so the saved file remains valid.
        for (auto t : ticks) if (t->seed >= 0) failed = std::max(failed, t->index);
        header.prefix = 1;
        trace::Shrink(ticks, [failed](auto t) { return t->index > failed; },
                      [&](const Trace& candidate) {
                          Validate(header, candidate);
                          return Replay(header, candidate) == failure;
                      });
        if (!trace::Save(argv[2], header, ticks)) throw runtime_error("cannot save reduced trace");
        std::cout << "Reduced to " << ticks.size() << " ticks: " << argv[2] << '\n';
    }
    return 1;
} catch (const std::exception& e) {
    std::cerr << "SETUP_ERROR: " << e.what() << '\n';
    return 2;
}
