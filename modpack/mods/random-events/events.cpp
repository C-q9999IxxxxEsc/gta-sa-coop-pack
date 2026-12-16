#include "events.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>

#include "AmbientPedApi.h"
#include "game_sa.h"
#include "texts.h"
#include "world.h"

namespace revents {

namespace w = world;
using sa::CPed;
using sa::CVehicle;

struct Frame {
    uint32_t now = 0;
    CPed* me = nullptr;
    int meH = -1;
    Point mePos;
    CVehicle* car = nullptr;  // the player's car, null on foot
    int carH = -1;
    float carSpeed = 0.0f;    // m/s
    bool onFoot = true;
    bool accept = false, decline = false, honk = false;  // pressed this frame
};

namespace {

constexpr uint32_t kNpcRgb = 0xD8BE86;
constexpr uint32_t kGood = 0x8ED498, kBad = 0xE0574A, kNeutral = 0xC8C8C8;

constexpr int kCivMale = 4, kCivFemale = 5, kBallas = 7, kVagos = 9, kCriminal = 20;
constexpr int kWeaponBat = 5, kWeaponColt = 22;
constexpr int kSpeechGreet = 37, kSpeechAntagonize = 36, kSpeechPanic = 319, kSpeechThanks = 39;

const int kMen[] = {7, 14, 15, 20, 22, 44, 46, 48, 59, 60, 94, 95, 98, 101};
const int kWomen[] = {9, 10, 12, 13, 38, 40, 41, 55, 56, 88, 89, 91, 93};
const int kTramps[] = {78, 79};
const int kThieves[] = {21, 28, 30, 47, 100};
const int kBallasModels[] = {102, 103, 104};
const int kVagosModels[] = {108, 109, 110};
const int kOldCars[] = {404, 410, 418, 466, 467, 542, 549};
const int kFastCars[] = {477, 559, 560, 562, 565, 589, 602};
const int kKeyCars[] = {475, 491, 496, 516, 517, 526, 527};

template <size_t N>
int Pick(const int (&list)[N], Rng& rng) { return list[rng.Range(0, static_cast<int>(N) - 1)]; }

float D(const Point& a, const Point& b) { return Distance2D(a, b); }

Point Offset(const Point& p, float headingDeg, float forward, float right) {
    float h = headingDeg * 0.01745329252f;
    float fx = -std::sin(h), fy = std::cos(h);  // GTA heading 0 = north (+y)
    float rx = fy, ry = -fx;
    return {p.x + fx * forward + rx * right, p.y + fy * forward + ry * right, p.z};
}

Point Grounded(Point p) {
    Point q = p;
    return w::Ground(q) ? q : p;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------

class Event {
public:
    Event(Director& d, EventType type, const Point& at, float heading, int variant)
        : d(d), type(type), at(at), heading(heading), variant(variant) {}
    virtual ~Event() = default;

    virtual std::vector<int> Models() const = 0;
    virtual bool Spawn() = 0;
    virtual void Activate(const Frame&) {}
    virtual void Tick(const Frame& f) = 0;
    virtual void OnEnd() {}
    virtual float ActivationRadius() const { return 40.0f; }
    virtual bool FollowsPlayer() const { return false; }  // a ride or a race goes with the player
    // where the event is now (its first person), for the distance the player keeps from it
    virtual Point Anchor() const {
        for (int p : peds)
            if (w::Ped(p)) return w::PedPos(p);
        return at;
    }

    void End(Outcome o, int explicitReward = -1) {
        if (done) return;
        done = true;
        outcome = o;
        reward = explicitReward;
    }
    void SetPhase(int p, uint32_t now) {
        phase = p;
        phaseAt = now;
    }
    uint32_t InPhase(uint32_t now) const { return now - phaseAt; }
    int Keep(int ped) {
        if (ped >= 0) peds.push_back(ped);
        return ped;
    }
    int KeepCar(int car) {
        if (car >= 0) cars.push_back(car);
        return car;
    }
    int KeepBlip(int blip) {
        if (blip) blips.push_back(blip);
        return blip;
    }
    void DropBlip(int& blip) {
        std::erase(blips, blip);
        w::RemoveBlip(blip);
    }
    Language L() const { return d.Cfg().language; }
    // the prompt on the right, with the accept and decline keys
    void Prompt(const char* accept, const char* decline) {
        HudModel& hud = d.HudRef();
        hud.promptTitle = EventName(type, L());
        hud.actions.clear();
        if (accept) hud.actions.push_back({d.KeyLabelAccept(), accept});
        if (decline) hud.actions.push_back({d.KeyLabelDecline(), decline});
    }
    void Line(int ped, Txt t) { d.Speak(ped, "", T(t, L()), kNpcRgb); }

    Director& d;
    EventType type;
    uint16_t id = 0;
    Point at;
    float heading;
    int variant;
    int phase = 0;
    uint32_t phaseAt = 0;
    bool spawned = false, active = false, done = false;
    uint32_t createdAt = 0, spawnedAt = 0, activatedAt = 0;
    Outcome outcome = Outcome::None;
    int reward = -1;
    std::vector<int> peds, cars, blips;
    int questionBlip = 0;
    Point dest;
    bool hasDest = false;
    std::vector<int> models;  // chosen at construction, released at the end
};

namespace {

// A passenger taken somewhere: the destination blip, snapping it to a road once its nodes are loaded, and what ends the
// ride (the passenger gone, the player out of the car too long, the arrival).
class Ride {
public:
    enum State { Riding, Arrived, Abandoned, Gone };

    bool Begin(Event& e, const Frame& f) {
        car = f.carH;
        if (!w::RideDestination(f.mePos, e.d.Random(), e.dest)) return false;
        e.hasDest = true;
        blip = e.KeepBlip(w::BlipForCoord(e.dest, w::colour::Yellow));
        return true;
    }

    State Update(Event& e, int passenger, const Frame& f) {
        CPed* p = w::Ped(passenger);
        if (!p || !p->IsAlive()) return Gone;
        if (p->VehicleIfIn() != w::Car(car)) return Gone;
        if (f.carH != car) {
            if (!outSince) outSince = f.now;
            if (f.now - outSince > 15000) return Abandoned;
        } else {
            outSince = 0;
        }
        if (!snapped && D(f.mePos, e.dest) < 280.0f) {
            Point road;
            if (w::NearestCarNode(e.dest, 150.0f, road)) {
                e.dest = Grounded(road);
                e.DropBlip(blip);
                blip = e.KeepBlip(w::BlipForCoord(e.dest, w::colour::Yellow));
            }
            snapped = true;
        }
        if (f.carH == car && D(f.mePos, e.dest) < 12.0f && f.carSpeed < 3.0f) return Arrived;
        return Riding;
    }

    int car = -1;
    int blip = 0;
    bool snapped = false;
    uint32_t outSince = 0;
};

// Whether a car seat holds this ped now
bool InCar(int ped, int car) {
    CPed* p = w::Ped(ped);
    return p && w::Car(car) && p->VehicleIfIn() == w::Car(car);
}

// --- Hitchhiker ------------------------------------------------------------------------------------------------------
// A pedestrian thumbs a ride at the kerb. Honk (or accept) when stopped beside them. Most pay at the destination; some
// rob the driver there, some lead them into an ambush.
class Hitchhiker final : public Event {
public:
    enum { Waiting, Entering, Riding, Leaving, Ambush };
    enum { Pay, Rob, Trap };

    Hitchhiker(Director& d, const Point& at, float heading, int v) : Event(d, EventType::Hitchhiker, at, heading, v) {
        if (variant < 0) {
            int r = d.Random().Range(0, 99);
            variant = r < 70 ? Pay : (r < 85 ? Rob : Trap);
        }
        female = d.Random().Chance(35);
        models = {female ? Pick(kWomen, d.Random()) : Pick(kMen, d.Random())};
        if (variant == Rob) models.push_back(sa::model::Colt);
        if (variant == Trap) {
            gang = Pick(kBallasModels, d.Random());
            models.push_back(gang);
            models.push_back(sa::model::Bat);
        }
    }
    std::vector<int> Models() const override { return models; }
    bool Spawn() override {
        ped = Keep(w::CreatePed(female ? kCivFemale : kCivMale, models[0], at, heading));
        if (ped < 0) return false;
        w::PlayLoop(ped, "hiker_pose", "PED");
        return true;
    }
    bool FollowsPlayer() const override { return phase >= Entering; }
    void Tick(const Frame& f) override {
        float dist = D(f.mePos, w::PedPos(ped));
        switch (phase) {
            case Waiting:
                if (!w::Alive(ped)) return End(Outcome::Ignored);
                if (!called && dist < 25.0f) {
                    Line(ped, Txt::HCall);
                    w::Say(ped, kSpeechGreet);
                    called = true;
                }
                if (f.car && dist < 14.0f && f.carSpeed < 6.0f) {
                    d.HudRef().promptTitle = EventName(type, L());
                    d.HudRef().actions = {{L() == Language::Polish ? "KLAKSON" : "HORN", T(Txt::HonkOffer, L())}};
                    if (f.honk || f.accept) {
                        if (!w::HasFreeSeat(f.carH)) {
                            Line(ped, Txt::HNoSeat);
                            return End(Outcome::Ignored);
                        }
                        w::ClearTasks(ped);
                        w::EnterAsPassenger(ped, f.carH, 15000);
                        ride.car = f.carH;
                        SetPhase(Entering, f.now);
                    }
                }
                return;
            case Entering:
                if (!w::Alive(ped)) return End(Outcome::Failed, 0);
                if (InCar(ped, ride.car)) {
                    if (!ride.Begin(*this, f)) return End(Outcome::Ignored);
                    Line(ped, Txt::HDest);
                    SetPhase(Riding, f.now);
                } else if (InPhase(f.now) > 20000 || dist > 40.0f) {
                    Line(ped, Txt::HLeft);
                    return End(Outcome::Ignored);
                }
                return;
            case Riding:
                switch (ride.Update(*this, ped, f)) {
                    case Ride::Riding: return;
                    case Ride::Gone: return End(w::Alive(ped) ? Outcome::Ignored : Outcome::Failed, 0);
                    case Ride::Abandoned:
                        w::LeaveCar(ped, ride.car);
                        Line(ped, Txt::HLeft);
                        return End(Outcome::Ignored);
                    case Ride::Arrived:
                        w::LeaveCar(ped, ride.car);
                        SetPhase(Leaving, f.now);
                        return;
                }
                return;
            case Leaving: {
                CPed* p = w::Ped(ped);
                if (!p || !p->IsAlive()) return End(Outcome::Failed, 0);
                if (p->InVehicle() && InPhase(f.now) < 6000) return;
                if (variant == Pay) {
                    Line(ped, Txt::HThanks);
                    w::Say(ped, kSpeechThanks);
                    return End(Outcome::Helped);
                }
                if (variant == Rob) {
                    Line(ped, Txt::HRob);
                    w::Arm(ped, kWeaponColt, 30);
                    w::FaceChar(ped, f.meH);
                    int loss = std::min(w::Money(), d.Random().Range(80, 250));
                    w::AddMoney(-loss);
                    if (loss > 0) {
                        char buf[48];
                        std::snprintf(buf, sizeof(buf), T(Txt::Lost, L()), loss);
                        d.HudRef().Toast(buf, kBad, f.now);
                    }
                    w::Flee(ped, f.meH, 80.0f, 20000);
                    return End(Outcome::Failed, 0);
                }
                Line(ped, Txt::HAmbush);
                w::Flee(ped, f.meH, 60.0f, 20000);
                for (int i = 0; i < 2; ++i) {
                    Point spot = Grounded(Offset(dest, heading + 90.0f * i, 7.0f, i ? 3.0f : -3.0f));
                    int g = Keep(w::CreatePed(kBallas, gang, spot, 0.0f));
                    w::Calm(g);
                    w::Arm(g, kWeaponBat, 1);
                    w::Attack(g, f.meH);
                    thugs[i] = g;
                }
                SetPhase(Ambush, f.now);
                return;
            }
            case Ambush:
                if (!w::Alive(thugs[0]) && !w::Alive(thugs[1])) return End(Outcome::Failed, 0);
                if (D(f.mePos, dest) > 120.0f || InPhase(f.now) > 120000) return End(Outcome::Failed, 0);
                return;
        }
    }

    int ped = -1, gang = 0;
    int thugs[2] = {-1, -1};
    bool female = false, called = false;
    Ride ride;
};

// --- Broken-down car -------------------------------------------------------------------------------------------------
class BrokenCar final : public Event {
public:
    enum { Waiting, Leaving };

    BrokenCar(Director& d, const Point& at, float heading, int v) : Event(d, EventType::BrokenCar, at, heading, v) {
        models = {Pick(kOldCars, d.Random()), Pick(kMen, d.Random())};
    }
    std::vector<int> Models() const override { return models; }
    bool Spawn() override {
        car = KeepCar(w::CreateCar(models[0], at, heading));
        if (car < 0) return false;
        w::SetCarHealth(car, 300);  // below 390 the engine smokes black
        Point side = Grounded(Offset(at, heading, 0.5f, 2.6f));
        driver = Keep(w::CreatePed(kCivMale, models[1], side, heading + 90.0f));
        if (driver < 0) return false;
        w::Calm(driver);
        return true;
    }
    Point Anchor() const override { return w::Car(car) ? w::CarPos(car) : at; }
    void Tick(const Frame& f) override {
        if (!w::Car(car)) return End(Outcome::Failed, 0);
        if (!w::Alive(driver)) return End(Outcome::Failed, 0);
        float dist = D(f.mePos, w::PedPos(driver));
        if (phase == Waiting) {
            if (f.carH == car) {  // the player took it
                Line(driver, Txt::BStolen);
                w::Say(driver, kSpeechAntagonize);
                if (d.Random().Chance(50)) w::Attack(driver, f.meH);
                else w::Flee(driver, f.meH, 50.0f, 15000);
                if (d.Random().Chance(40)) w::AddWanted(1);
                return End(Outcome::Exploited, 0);
            }
            if (!called && dist < 20.0f) {
                Line(driver, Txt::BCall);
                called = true;
            }
            if (f.onFoot && dist < 5.0f) {
                Prompt(T(Txt::Help50, L()), T(Txt::Leave, L()));
                if (f.accept) {
                    if (w::Money() < 50) {
                        d.HudRef().Toast(T(Txt::NotEnoughMoney, L()), kBad, f.now, 2500);
                        return;
                    }
                    w::AddMoney(-50);
                    w::SetCarHealth(car, 1000);
                    Line(driver, Txt::BThanks);
                    w::Say(driver, kSpeechThanks);
                    w::EnterAsDriver(driver, car, 12000);
                    SetPhase(Leaving, f.now);
                } else if (f.decline) {
                    return End(Outcome::Ignored);
                }
            }
            return;
        }
        if (InCar(driver, car) || InPhase(f.now) > 15000) return End(Outcome::Helped);
    }
    void OnEnd() override {
        if (InCar(driver, car)) w::Wander(car, 14.0f);
    }

    int car = -1, driver = -1;
    bool called = false;
};

// --- Street fight ----------------------------------------------------------------------------------------------------
class StreetFight final : public Event {
public:
    enum { Arguing, Fighting, Sided };

    StreetFight(Director& d, const Point& at, float heading, int v) : Event(d, EventType::StreetFight, at, heading, v) {
        models = {Pick(kMen, d.Random()), Pick(kMen, d.Random())};
    }
    std::vector<int> Models() const override { return models; }
    float ActivationRadius() const override { return 35.0f; }
    bool Spawn() override {
        a = Keep(w::CreatePed(kCivMale, models[0], at, heading));
        b = Keep(w::CreatePed(kCivMale, models[1], Grounded(Offset(at, heading, 1.6f, 0.0f)), heading + 180.0f));
        if (a < 0 || b < 0) return false;
        w::Calm(a);
        w::Calm(b);
        w::FaceChar(a, b);
        w::FaceChar(b, a);
        return true;
    }
    void Activate(const Frame& f) override {
        Line(a, Txt::FStart);
        w::Say(a, kSpeechAntagonize);
        SetPhase(Arguing, f.now);
    }
    void Tick(const Frame& f) override {
        float dist = D(f.mePos, w::PedPos(a));
        if (phase == Arguing && InPhase(f.now) > 2500) {
            Line(b, Txt::FReply);
            w::Say(b, kSpeechAntagonize);
            w::Attack(a, b);
            w::Attack(b, a);
            SetPhase(Fighting, f.now);
        }
        if (phase <= Fighting) {
            if (!w::Alive(a) || !w::Alive(b)) return End(Outcome::Ignored);
            if (dist > 80.0f) return End(Outcome::Ignored);
            if (phase == Fighting && InPhase(f.now) > 60000) {
                w::Flee(a, b, 40.0f, 15000);
                w::Flee(b, a, 40.0f, 15000);
                return End(Outcome::Ignored);
            }
            if (f.onFoot && dist < 9.0f) {
                Prompt(T(Txt::BreakUp, L()), T(Txt::TakeSide, L()));
                if (f.accept) {
                    w::ClearTasks(a);
                    w::ClearTasks(b);
                    w::Flee(a, b, 40.0f, 15000);
                    w::Flee(b, a, 40.0f, 15000);
                    Line(a, Txt::FThanks);
                    w::Say(a, kSpeechThanks);
                    return End(Outcome::Helped);
                }
                if (f.decline) {
                    Line(a, Txt::FSide);
                    w::ClearTasks(a);
                    w::LookAt(a, b, 60000);
                    w::Attack(b, f.meH);
                    SetPhase(Sided, f.now);
                }
            }
            return;
        }
        // Sided: the player against b
        if (!w::Alive(b)) {
            Line(a, Txt::FPaid);
            return End(Outcome::Exploited);
        }
        if (!w::Alive(a)) return End(Outcome::Failed, 0);
        if (dist > 80.0f || InPhase(f.now) > 90000) return End(Outcome::Ignored);
    }

    int a = -1, b = -1;
};

// --- Running thief ---------------------------------------------------------------------------------------------------
class Thief final : public Event {
public:
    enum { Waiting, Chase, Recovered };

    Thief(Director& d, const Point& at, float heading, int v) : Event(d, EventType::Thief, at, heading, v) {
        models = {Pick(kWomen, d.Random()), Pick(kThieves, d.Random())};
    }
    std::vector<int> Models() const override { return models; }
    float ActivationRadius() const override { return 35.0f; }
    bool FollowsPlayer() const override { return phase >= Chase; }
    bool Spawn() override {
        victim = Keep(w::CreatePed(kCivFemale, models[0], at, heading));
        thief = Keep(w::CreatePed(kCriminal, models[1], Grounded(Offset(at, heading, 1.2f, 0.0f)), heading + 180.0f));
        if (victim < 0 || thief < 0) return false;
        w::Calm(victim);
        w::Calm(thief);
        return true;
    }
    void Activate(const Frame& f) override {
        Line(victim, Txt::THelp);
        w::Say(victim, kSpeechPanic);
        w::LookAt(victim, thief, 8000);
        w::Flee(thief, f.meH, 300.0f, 120000);
        thiefBlip = KeepBlip(w::BlipForPed(thief, w::colour::Red));
        SetPhase(Chase, f.now);
    }
    void Tick(const Frame& f) override {
        if (phase == Chase) {
            CPed* t = w::Ped(thief);
            bool caught = !t || !t->IsAlive() || (f.onFoot && D(f.mePos, w::PedPos(thief)) < 2.5f);
            if (caught) {
                DropBlip(thiefBlip);
                if (w::Alive(thief)) w::Flee(thief, f.meH, 100.0f, 30000);
                d.HudRef().Toast(T(Txt::TGot, L()), kNeutral, f.now, 3000);
                victimBlip = KeepBlip(w::BlipForPed(victim, w::colour::Green));
                SetPhase(Recovered, f.now);
                return;
            }
            if (D(f.mePos, w::PedPos(thief)) > 200.0f || InPhase(f.now) > 120000) {
                d.HudRef().Toast(T(Txt::TEscaped, L()), kBad, f.now, 3000);
                return End(Outcome::Failed, 0);
            }
            return;
        }
        if (phase != Recovered) return;
        if (!w::Alive(victim)) return End(Outcome::Exploited);
        float dist = D(f.mePos, w::PedPos(victim));
        if (dist > 250.0f) return End(Outcome::Exploited);  // kept quietly
        bool close = f.onFoot ? dist < 5.0f : (dist < 8.0f && f.carSpeed < 3.0f);
        if (!close) return;
        Prompt(T(Txt::ReturnBag, L()), T(Txt::KeepBag, L()));
        if (f.accept) {
            Line(victim, Txt::TThanks);
            w::Say(victim, kSpeechThanks);
            return End(Outcome::Helped);
        }
        if (f.decline) {
            Line(victim, Txt::TKept);
            w::Say(victim, kSpeechPanic);
            w::Flee(victim, f.meH, 60.0f, 15000);
            w::AddWanted(1);
            return End(Outcome::Exploited);
        }
    }

    int victim = -1, thief = -1, thiefBlip = 0, victimBlip = 0;
};

// --- Gang tax --------------------------------------------------------------------------------------------------------
class GangTax final : public Event {
public:
    enum { Waiting, Shakedown, Fight };

    GangTax(Director& d, const Point& at, float heading, int v) : Event(d, EventType::GangTax, at, heading, v) {
        vagos = d.Random().Chance(50);
        models = {Pick(kMen, d.Random()), vagos ? Pick(kVagosModels, d.Random()) : Pick(kBallasModels, d.Random()),
                  sa::model::Bat};
    }
    std::vector<int> Models() const override { return models; }
    float ActivationRadius() const override { return 35.0f; }
    bool Spawn() override {
        victim = Keep(w::CreatePed(kCivMale, models[0], at, heading));
        if (victim < 0) return false;
        for (int i = 0; i < 2; ++i) {
            Point p = Grounded(Offset(at, heading, 1.5f, i ? 0.9f : -0.9f));
            gang[i] = Keep(w::CreatePed(vagos ? kVagos : kBallas, models[1], p, heading + 180.0f));
            if (gang[i] < 0) return false;
            w::Calm(gang[i]);
            w::Arm(gang[i], kWeaponBat, 1);
            w::FaceChar(gang[i], victim);
            health[i] = w::Ped(gang[i])->Health();
        }
        w::Calm(victim);
        return true;
    }
    void Activate(const Frame& f) override {
        w::HandsUp(victim, 90000);
        Line(gang[0], Txt::GDemand);
        w::Say(gang[0], kSpeechAntagonize);
        SetPhase(Shakedown, f.now);
    }
    bool Hurt() const {
        for (int i = 0; i < 2; ++i) {
            CPed* g = w::Ped(gang[i]);
            if (!g || !g->IsAlive() || g->Health() < health[i] - 1.0f) return true;
        }
        return false;
    }
    void StartFight(const Frame& f) {
        Line(gang[0], Txt::GFight);
        for (int g : gang) {
            w::ClearTasks(g);
            w::Attack(g, f.meH);
        }
        w::ClearTasks(victim);
        w::Flee(victim, gang[0], 40.0f, 15000);
        SetPhase(Fight, f.now);
    }
    void Tick(const Frame& f) override {
        float dist = D(f.mePos, w::PedPos(victim));
        if (phase == Shakedown) {
            if (!pleaded && InPhase(f.now) > 2500) {
                Line(victim, Txt::GPlead);
                pleaded = true;
            }
            if (Hurt()) return StartFight(f);
            if (dist > 80.0f || InPhase(f.now) > 90000) return End(Outcome::Ignored);
            if (f.onFoot && dist < 12.0f) {
                Prompt(T(Txt::RunOff, L()), T(Txt::TakeCut, L()));
                if (f.accept) return StartFight(f);
                if (f.decline) {
                    Line(gang[0], Txt::GCut);
                    w::ClearTasks(victim);
                    w::Flee(victim, gang[0], 50.0f, 15000);
                    if (d.Random().Chance(35)) w::AddWanted(1);
                    return End(Outcome::Exploited);
                }
            }
            return;
        }
        if (phase == Fight) {
            bool beaten = true;
            for (int g : gang)
                if (w::Alive(g) && D(f.mePos, w::PedPos(g)) < 70.0f) beaten = false;
            if (beaten) {
                d.HudRef().Say("", T(Txt::GThanks, L()), kNpcRgb, f.now);
                return End(Outcome::Helped);
            }
            if (InPhase(f.now) > 120000) return End(Outcome::Ignored);
        }
    }

    int victim = -1;
    int gang[2] = {-1, -1};
    float health[2] = {};
    bool vagos = false, pleaded = false;
};

// --- Street race -----------------------------------------------------------------------------------------------------
class StreetRace final : public Event {
public:
    enum { Waiting, Countdown, Racing };

    StreetRace(Director& d, const Point& at, float heading, int v) : Event(d, EventType::StreetRace, at, heading, v) {
        models = {Pick(kFastCars, d.Random()), Pick(kMen, d.Random())};
    }
    std::vector<int> Models() const override { return models; }
    bool FollowsPlayer() const override { return phase >= Countdown; }
    bool Spawn() override {
        car = KeepCar(w::CreateCar(models[0], at, heading));
        if (car < 0) return false;
        driver = Keep(w::CreatePed(kCivMale, models[1], Grounded(Offset(at, heading, 0.0f, 2.5f)), heading));
        if (driver < 0) return false;
        w::WarpIntoCar(driver, car);
        w::Calm(driver);
        return true;
    }
    Point Anchor() const override { return w::Car(car) ? w::CarPos(car) : at; }
    void Tick(const Frame& f) override {
        if (!w::Car(car) || !w::Alive(driver)) return End(phase == Racing ? Outcome::Helped : Outcome::Ignored);
        float dist = D(f.mePos, w::CarPos(car));
        switch (phase) {
            case Waiting:
                if (!f.car || dist > 80.0f) {
                    if (dist > 80.0f) End(Outcome::Ignored);
                    return;
                }
                if (!called && dist < 25.0f) {
                    Line(driver, Txt::RCall);
                    called = true;
                }
                if (dist < 18.0f) {
                    Prompt(T(Txt::Race, L()), T(Txt::Pass, L()));
                    if (f.accept) {
                        if (!w::FindSpot(f.mePos, 260.0f, 340.0f, true, false, d.Random(), dest)) return End(Outcome::Ignored);
                        hasDest = true;
                        finishBlip = KeepBlip(w::BlipForCoord(dest, w::colour::Yellow));
                        SetPhase(Countdown, f.now);
                    } else if (f.decline) {
                        return End(Outcome::Ignored);
                    }
                }
                return;
            case Countdown: {
                int left = 3 - static_cast<int>(InPhase(f.now) / 1000);
                if (left > 0 && left != shown) {
                    d.HudRef().Toast(std::to_string(left), 0xF5F1E6, f.now, 900);
                    shown = left;
                }
                if (left <= 0) {
                    d.HudRef().Toast(T(Txt::RGo, L()), kGood, f.now, 1200);
                    w::DriveTo(car, dest, 42.0f, 2);  // style 2: steer around other cars
                    SetPhase(Racing, f.now);
                }
                return;
            }
            case Racing:
                if (D(f.mePos, dest) < 14.0f && f.car) {
                    d.HudRef().Toast(T(Txt::RWin, L()), kGood, f.now, 2500);
                    return End(Outcome::Helped);
                }
                if (D(w::CarPos(car), dest) < 14.0f) {
                    Line(driver, Txt::RLose);
                    return End(Outcome::Failed, 0);
                }
                if (!f.car) {
                    if (!outSince) outSince = f.now;
                    if (f.now - outSince > 10000) return End(Outcome::Failed, 0);
                } else {
                    outSince = 0;
                }
                if (D(f.mePos, dest) > 600.0f || InPhase(f.now) > 180000) return End(Outcome::Failed, 0);
                return;
        }
    }
    void OnEnd() override {
        if (InCar(driver, car)) w::Wander(car, 20.0f);
    }

    int car = -1, driver = -1, finishBlip = 0, shown = 0;
    bool called = false;
    uint32_t outSince = 0;
};

// --- Drunk -----------------------------------------------------------------------------------------------------------
class Drunk final : public Event {
public:
    enum { Waiting, Asking, Entering, Riding, Leaving, Angry };

    Drunk(Director& d, const Point& at, float heading, int v) : Event(d, EventType::Drunk, at, heading, v) {
        if (variant < 0) variant = d.Random().Chance(25) ? 1 : 0;  // 1: sick on the way
        models = {Pick(kTramps, d.Random()), sa::model::Bat};
    }
    std::vector<int> Models() const override { return models; }
    float ActivationRadius() const override { return 30.0f; }
    bool FollowsPlayer() const override { return phase >= Entering && phase != Angry; }
    bool Spawn() override {
        ped = Keep(w::CreatePed(kCivMale, models[0], at, heading));
        if (ped < 0) return false;
        w::Drunk(ped);
        if (CPed* p = w::Ped(ped)) d.Log("drunk walk set: CPed::m_nAnimGroup=%d", p->AnimGroup());
        sa::ResumeWander(w::Ped(ped));
        return true;
    }
    void Tick(const Frame& f) override {
        if (!w::Alive(ped)) return End(phase >= Riding ? Outcome::Failed : Outcome::Ignored, 0);
        float dist = D(f.mePos, w::PedPos(ped));
        switch (phase) {
            case Waiting:
                if (f.car && dist < 25.0f && f.carSpeed < 4.0f) {
                    Line(ped, Txt::DCall);
                    w::Say(ped, kSpeechGreet);
                    w::ClearTasks(ped);
                    w::GoTo(ped, w::CarPos(f.carH), 4, 15000);
                    SetPhase(Asking, f.now);
                }
                return;
            case Asking:
                if (dist > 60.0f || InPhase(f.now) > 45000) {
                    Line(ped, Txt::DBye);
                    return End(Outcome::Ignored);
                }
                if (f.car && dist < 10.0f) {
                    Prompt(T(Txt::TakeHome, L()), T(Txt::Refuse, L()));
                    if (f.accept) {
                        if (!w::HasFreeSeat(f.carH)) {
                            Line(ped, Txt::DBye);
                            return End(Outcome::Ignored);
                        }
                        w::EnterAsPassenger(ped, f.carH, 15000);
                        ride.car = f.carH;
                        SetPhase(Entering, f.now);
                    } else if (f.decline) {
                        if (d.Random().Chance(40)) {
                            Line(ped, Txt::DAngry);
                            w::Say(ped, kSpeechAntagonize);
                            w::Arm(ped, kWeaponBat, 1);
                            w::Attack(ped, f.meH);
                            SetPhase(Angry, f.now);
                        } else {
                            Line(ped, Txt::DBye);
                            return End(Outcome::Ignored);
                        }
                    }
                }
                return;
            case Entering:
                if (InCar(ped, ride.car)) {
                    if (!ride.Begin(*this, f)) return End(Outcome::Ignored);
                    SetPhase(Riding, f.now);
                } else if (InPhase(f.now) > 20000 || dist > 40.0f) {
                    Line(ped, Txt::DBye);
                    return End(Outcome::Ignored);
                }
                return;
            case Riding:
                if (variant == 1 && !sick && InPhase(f.now) > 20000) {
                    Line(ped, Txt::DSick);
                    sick = true;
                }
                switch (ride.Update(*this, ped, f)) {
                    case Ride::Riding: return;
                    case Ride::Gone: return End(Outcome::Ignored);
                    case Ride::Abandoned:
                        w::LeaveCar(ped, ride.car);
                        Line(ped, Txt::DBye);
                        return End(Outcome::Ignored);
                    case Ride::Arrived:
                        w::LeaveCar(ped, ride.car);
                        Line(ped, Txt::DThanks);
                        SetPhase(Leaving, f.now);
                        return;
                }
                return;
            case Leaving:
                if (!w::Ped(ped)->InVehicle() || InPhase(f.now) > 6000) return End(Outcome::Helped);
                return;
            case Angry:
                if (dist > 60.0f || InPhase(f.now) > 60000) return End(Outcome::Ignored);
                return;
        }
    }

    int ped = -1;
    bool sick = false;
    Ride ride;
};

// --- Thrown keys -----------------------------------------------------------------------------------------------------
class Keys final : public Event {
public:
    enum { Waiting, Running, Thrown };
    enum { Clean, Broken, Goods, Hot };

    Keys(Director& d, const Point& at, float heading, int v) : Event(d, EventType::Keys, at, heading, v) {
        if (variant < 0) {
            int r = d.Random().Range(0, 99);
            variant = r < 40 ? Clean : (r < 60 ? Broken : (r < 85 ? Goods : Hot));
        }
        models = {Pick(kKeyCars, d.Random()), Pick(kMen, d.Random())};
    }
    std::vector<int> Models() const override { return models; }
    float ActivationRadius() const override { return 75.0f; }
    bool Spawn() override {
        car = KeepCar(w::CreateCar(models[0], at, heading));
        if (car < 0) return false;
        w::UnlockCar(car);
        if (variant == Broken) w::SetCarHealth(car, 380);
        owner = Keep(w::CreatePed(kCivMale, models[1], Grounded(Offset(at, heading, 0.0f, 2.5f)), heading));
        if (owner < 0) return false;
        w::Calm(owner);
        return true;
    }
    Point Anchor() const override { return w::Car(car) ? w::CarPos(car) : at; }
    void Activate(const Frame& f) override {
        w::GoTo(owner, f.mePos, 6, 20000);
        SetPhase(Running, f.now);
        lastGoTo = f.now;
    }
    void Tick(const Frame& f) override {
        if (!w::Car(car)) return End(Outcome::Ignored);
        if (phase == Running) {
            if (!w::Alive(owner)) return End(Outcome::Ignored);
            float dist = D(f.mePos, w::PedPos(owner));
            if (dist < 3.0f || InPhase(f.now) > 25000) {
                Line(owner, Txt::KThrow);
                w::Say(owner, kSpeechAntagonize);
                w::Flee(owner, f.meH, 60.0f, 20000);
                carBlip = KeepBlip(w::BlipForCar(car, w::colour::Green));
                SetPhase(Thrown, f.now);
            } else if (f.now - lastGoTo > 1500) {
                w::GoTo(owner, f.mePos, 6, 20000);
                lastGoTo = f.now;
            }
            return;
        }
        if (phase != Thrown) return;
        if (f.carH == car && w::Car(car)->Driver() == f.me) {
            switch (variant) {
                case Clean:
                    d.HudRef().Toast(T(Txt::KClean, L()), kGood, f.now, 3000);
                    return End(Outcome::Helped, 0);
                case Broken:
                    d.HudRef().Say("", T(Txt::KBroken, L()), 0xF2EEE4, f.now);
                    return End(Outcome::Helped, 0);
                case Goods: {
                    d.HudRef().Say("", T(Txt::KGoods, L()), 0xF2EEE4, f.now);
                    int cash = static_cast<int>(std::lround(d.Random().Range(250, 700) * d.Cfg().rewardMultiplier));
                    return End(Outcome::Helped, cash);
                }
                default:
                    d.HudRef().Say("", T(Txt::KHot, L()), 0xF2EEE4, f.now);
                    w::AddWanted(2);
                    return End(Outcome::Exploited, 0);
            }
        }
        if (InPhase(f.now) > 120000 || D(f.mePos, w::CarPos(car)) > 150.0f) return End(Outcome::Ignored);
    }

    int car = -1, owner = -1, carBlip = 0;
    uint32_t lastGoTo = 0;
};

std::unique_ptr<Event> Make(Director& d, EventType type, const Point& at, float heading, int variant) {
    switch (type) {
        case EventType::Hitchhiker: return std::make_unique<Hitchhiker>(d, at, heading, variant);
        case EventType::BrokenCar: return std::make_unique<BrokenCar>(d, at, heading, variant);
        case EventType::StreetFight: return std::make_unique<StreetFight>(d, at, heading, variant);
        case EventType::Thief: return std::make_unique<Thief>(d, at, heading, variant);
        case EventType::GangTax: return std::make_unique<GangTax>(d, at, heading, variant);
        case EventType::StreetRace: return std::make_unique<StreetRace>(d, at, heading, variant);
        case EventType::Drunk: return std::make_unique<Drunk>(d, at, heading, variant);
        case EventType::Keys: return std::make_unique<Keys>(d, at, heading, variant);
        default: return nullptr;
    }
}

struct SpotRange {
    float minR, maxR;
    bool hidden;
};
SpotRange RangeFor(EventType t) {
    if (t == EventType::Keys) return {25.0f, 60.0f, false};  // the owner runs up to the player
    return {75.0f, 150.0f, true};                            // out of sight, so nothing pops up in view
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------

Director::Director() : m_rng(GetTickCount() ^ 0xA5A5F00Du) {}
Director::~Director() = default;

void Director::Configure(const Config& cfg) {
    bool was = m_cfg.enabled;
    m_cfg = cfg;
    if (was && !cfg.enabled) Shutdown();
}

void Director::Log(const char* fmt, ...) const {
    if (!m_log || !m_cfg.debug) return;
    char buf[512];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    m_log(buf);
}

void Director::Speak(int ped, const std::string& who, const char* text, uint32_t rgb) {
    (void)ped;
    m_hud.Say(who, text ? text : "", rgb, sa::TimeMs());
}

void Director::Banner(EventType type) {
    m_hud.bannerTitle = T(Txt::RandomEvent, m_cfg.language);
    m_hud.bannerName = EventName(type, m_cfg.language);
    m_hud.bannerUntil = sa::TimeMs() + 3500;
}

std::string Director::KeyLabelAccept() const { return KeyLabel(m_cfg.acceptKey); }
std::string Director::KeyLabelDecline() const { return KeyLabel(m_cfg.declineKey); }

bool Director::BindAmbient() {
    if (m_ambient) return true;
    w::BindCoop();
    HMODULE coop = GetModuleHandleW(L"coop.asi");
    if (!coop) coop = GetModuleHandleW(L"coop.dll");
    if (!coop) return false;
    m_ambient = ambient::Bind(reinterpret_cast<ambient::GetApi>(GetProcAddress(coop, "CoopGetAmbientPedApiV1")));
    if (m_ambient) Log("Connected to co-op ambient ped API v%u (shared entities: %s).", ambient::Version,
                       w::CoopBound() ? "yes" : "no");
    return m_ambient != nullptr;
}

bool Director::CanRun(bool& abort, bool& forget) {
    abort = forget = false;
    uint32_t now = sa::TimeMs();
    if (m_started && now + 1000 < m_lastTime) forget = true;  // the clock went back: a save was loaded
    m_lastTime = now;
    if (!m_cfg.enabled || sa::GameState() != 9) return false;
    if (BindAmbient()) {
        ambient::Frame fr{};
        static_cast<const ambient::Api*>(m_ambient)->frame(&fr);
        if (m_worldKnown && fr.world != m_world) forget = true;  // coop's world generation: a load or a new game
        m_world = fr.world;
        m_worldKnown = true;
        m_localPeer = fr.local;
        if (!fr.ready) return false;
        if (fr.restarting || fr.saving || fr.prologue || fr.mission) {
            abort = true;
            return false;
        }
    }
    if (!m_started) {
        m_started = true;
        m_scheduler.Reset(now, m_cfg.firstDelaySec * 1000);
    }
    if (sa::IsPaused() || sa::MenuActive()) return false;
    CPed* me = sa::FindPlayerPed(0);
    if (!me || !me->IsAlive() || sa::PlayerInfo(0)->playerState != 0 || me->AreaCode() != 0 || sa::IsOnMission()) {
        abort = true;
        return false;
    }
    return !sa::cam::WideScreenOn();
}

void Director::ReadInput(Frame& f) {
    bool fg = sa::IsForeground() && !sa::MenuActive();
    bool acceptDown = fg && !w::Aiming() && (GetAsyncKeyState(m_cfg.acceptKey) & 0x8000) != 0;
    bool declineDown = fg && !w::Aiming() && (GetAsyncKeyState(m_cfg.declineKey) & 0x8000) != 0;
    bool honkDown = fg && w::Honking();
    f.accept = (acceptDown && !m_prevAccept) || m_injectAccept;
    f.decline = (declineDown && !m_prevDecline) || m_injectDecline;
    f.honk = (honkDown && !m_prevHonk) || m_injectHonk;
    m_prevAccept = acceptDown;
    m_prevDecline = declineDown;
    m_prevHonk = honkDown;
    m_injectAccept = m_injectDecline = m_injectHonk = false;
}

void Director::Tick() {
    bool abort = false, forget = false;
    bool ok = CanRun(abort, forget);
    m_hud.ClearPrompt();
    if (forget) Forget();
    if (!ok) {
        if (abort && m_event) {
            Log("%s aborted (mission, death, arrest, interior or save)", IniName(m_event->type));
            Finish(Outcome::Aborted);
        }
        if (abort) m_scheduler.Reset(sa::TimeMs(), m_cfg.firstDelaySec * 1000);
        return;
    }
    Frame f;
    f.now = sa::TimeMs();
    f.me = sa::FindPlayerPed(0);
    f.meH = sa::GetPedRef(f.me);
    f.mePos = w::ToPoint(f.me->GetPosition());
    f.car = f.me->VehicleIfIn();
    f.carH = f.car ? sa::GetVehicleRef(f.car) : -1;
    f.carSpeed = w::MyCarSpeed();
    f.onFoot = !f.car;
    ReadInput(f);
    m_remote.Expire(f.now, 15 * 60 * 1000);
    if (m_event) TickEvent(f);
    else TrySchedule(f);
}

bool Director::OthersCloser(const Point& at) const {
    if (!m_ambient) return false;
    ambient::Frame fr{};
    static_cast<const ambient::Api*>(m_ambient)->frame(&fr);
    if (!fr.online) return false;
    std::vector<PeerDistance> others;
    float mine = 0.0f;
    for (int i = 0; i < ambient::MaxPlayers; ++i) {
        const ambient::Player& p = fr.players[i];
        if (!p.present || !p.known) continue;
        float dist = Distance2D({p.pos.x, p.pos.y, p.pos.z}, at);
        if (i == fr.local) mine = dist;
        else others.push_back({dist, static_cast<uint8_t>(i)});
    }
    return !OwnsSpot(mine, fr.local, others);
}

void Director::TrySchedule(const Frame& f) {
    if (!m_scheduler.Due(f.now)) return;
    if (sa::WantedLevel() > 0) return m_scheduler.Postpone(f.now, 20000);
    EventType type = m_scheduler.Pick(f.now, m_cfg.enabledMask, m_cfg.typeCooldownSec * 1000, !f.onFoot, m_rng);
    if (type == EventType::None) return m_scheduler.Postpone(f.now, 30000);
    SpotRange r = RangeFor(type);
    Point spot;
    float heading = 0.0f;
    if (!w::FindSpot(f.mePos, r.minR, r.maxR, Info(type).carNode, r.hidden, m_rng, spot, &heading)) {
        Log("no spot for %s near %.0f, %.0f", IniName(type), f.mePos.x, f.mePos.y);
        return m_scheduler.Postpone(f.now, 15000);
    }
    if (m_remote.AnyWithin(spot, 250.0f) || OthersCloser(spot)) {
        Log("%s at %.0f, %.0f left to another player's game", IniName(type), spot.x, spot.y);
        return m_scheduler.Postpone(f.now, 20000);
    }
    if (!Start(type, -1, spot, heading)) m_scheduler.Postpone(f.now, 15000);
}

bool Director::Start(EventType type, int variant, const Point& at, float heading) {
    m_event = Make(*this, type, at, heading, variant);
    if (!m_event) return false;
    m_event->id = m_nextId++;
    if (m_nextId == 0) m_nextId = 1;
    m_event->createdAt = sa::TimeMs();
    w::Request(m_event->Models());
    Log("%s #%u chosen at %.1f, %.1f, %.1f (variant %d)", IniName(type), m_event->id, at.x, at.y, at.z,
        m_event->variant);
    return true;
}

void Director::TickEvent(const Frame& f) {
    Event& e = *m_event;
    if (!e.spawned) {
        if (!w::Request(e.Models())) {
            if (f.now - e.createdAt > 10000) {
                Log("%s: models did not load in 10 s", IniName(e.type));
                w::ReleaseModels(e.models);
                m_event.reset();
                m_scheduler.Postpone(f.now, 20000);
            }
            return;
        }
        if (!e.Spawn()) {
            Log("%s: spawn failed (pool full?)", IniName(e.type));
            e.spawned = true;  // whatever it made before failing is removed by Finish
            e.End(Outcome::Aborted);
            Finish(Outcome::Aborted);
            return;
        }
        e.spawned = true;
        e.spawnedAt = f.now;
        if (m_cfg.questionBlip) {
            e.questionBlip = w::QuestionBlip(e.at);
            sa::TraceInfo t = w::BlipInfo(e.questionBlip);
            Log("%s #%u spawned: %zu peds, %zu cars; \"?\" blip %d sprite %u type %u", IniName(e.type), e.id,
                e.peds.size(), e.cars.size(), e.questionBlip, t.sprite, t.type);
        }
        SendStart();
        return;
    }
    if (!e.active) {
        float dist = D(f.mePos, e.at);
        if (dist < e.ActivationRadius()) {
            e.active = true;
            e.activatedAt = f.now;
            w::RemoveBlip(e.questionBlip);
            Banner(e.type);
            e.Activate(f);
            Log("%s #%u activated at %.0f m", IniName(e.type), e.id, dist);
        } else if (dist > 320.0f || f.now - e.spawnedAt > 240000) {
            e.End(Outcome::Ignored);
        }
    }
    if (e.active && !e.done) {
        e.Tick(f);
        if (!e.done && !e.FollowsPlayer() && D(f.mePos, e.Anchor()) > 220.0f) e.End(Outcome::Ignored);
        if (!e.done && f.now - e.activatedAt > 10 * 60 * 1000) e.End(Outcome::Ignored);
    }
    if (e.done) Finish(e.outcome);
}

void Director::Finish(Outcome outcome) {
    if (!m_event) return;
    Event& e = *m_event;
    uint32_t now = sa::TimeMs();
    int reward = 0;
    if (e.spawned) {
        reward = e.reward >= 0 ? e.reward : RollReward(e.type, outcome, m_cfg.rewardMultiplier, m_rng);
        char buf[64];
        if (reward > 0) {
            w::AddMoney(reward);
            std::snprintf(buf, sizeof(buf), T(Txt::Reward, m_cfg.language), reward);
            m_hud.Toast(buf, kGood, now);
        } else if (e.active && outcome == Outcome::Failed && m_hud.toastUntil <= now) {
            m_hud.Toast(T(Txt::Failed, m_cfg.language), kBad, now);
        } else if (e.active && outcome == Outcome::Ignored && m_hud.toastUntil <= now) {
            m_hud.Toast(T(Txt::Over, m_cfg.language), kNeutral, now, 2500);
        }
        e.OnEnd();
        // never seen: removed; otherwise they walk and drive on as the game's own
        for (int p : e.peds) w::ReleasePed(p, !e.active && !w::OnScreen(w::PedPos(p), 200.0f));
        for (int c : e.cars) w::ReleaseCar(c, !e.active && !w::OnScreen(w::CarPos(c), 200.0f));
        for (int& b : e.blips) w::RemoveBlip(b);
        w::RemoveBlip(e.questionBlip);
        SendEnd(outcome, reward);
    }
    w::ReleaseModels(e.models);
    Log("%s #%u ended: outcome %d, reward %d, active %d", IniName(e.type), e.id, static_cast<int>(outcome), reward,
        e.active ? 1 : 0);
    m_last.lastType = static_cast<int32_t>(e.type);
    m_last.lastOutcome = static_cast<int32_t>(outcome);
    m_last.lastReward = reward;
    ++m_finished;
    m_scheduler.Finished(e.type, now, m_cfg.minIntervalSec * 1000, m_cfg.maxIntervalSec * 1000, m_rng);
    m_event.reset();
    m_hud.ClearPrompt();
}

void Director::Forget() {
    if (m_event) Log("%s #%u forgotten: the world was reloaded", IniName(m_event->type), m_event->id);
    m_event.reset();  // its people and cars went with the old world: no commands on stale handles
    m_remote = RemoteEvents{};
    m_scheduler.Reset(sa::TimeMs(), m_cfg.firstDelaySec * 1000);
    m_hud.ClearPrompt();
}

void Director::Shutdown() {
    if (m_event && sa::GameState() == 9) Finish(Outcome::Aborted);
    m_event.reset();
    m_hud = HudModel{};
}

void Director::SendStart() {
    if (!m_send || !m_event) return;
    uint8_t buf[kStartSize];
    EncodeStart({m_event->id, m_event->type, m_event->at}, buf);
    m_send(0, kModTag, buf, sizeof(buf));
}

void Director::SendEnd(Outcome outcome, int reward) {
    if (!m_send || !m_event) return;
    uint8_t buf[kEndSize];
    EncodeEnd({m_event->id, outcome, reward, m_event->Anchor()}, buf);
    m_send(0, kModTag, buf, sizeof(buf));
}

void Director::Receive(uint8_t sender, const void* data, uint32_t len) {
    DecodedPacket p;
    if (!DecodePacket(data, len, p)) return;
    uint32_t now = sa::TimeMs();
    if (p.kind == PKT_START) {
        m_remote.Started(sender, p.start.id, p.start.type, p.start.at, now);
        // both games chose spots close together in the same moment: the lower peer keeps its event
        if (m_event && !m_event->active && Distance2D(m_event->at, p.start.at) < 250.0f && sender < m_localPeer) {
            Log("%s #%u yields to peer %u's event", IniName(m_event->type), m_event->id, sender);
            m_event->End(Outcome::Aborted);
            Finish(Outcome::Aborted);
        }
        return;
    }
    m_remote.Ended(sender, p.end.id);
    if (!m_cfg.shareRewards || p.end.reward <= 0) return;
    CPed* me = sa::FindPlayerPed(0);
    if (!me) return;
    int share = PartnerShare(p.end.reward, Distance2D(w::ToPoint(me->GetPosition()), p.end.at));
    if (share <= 0) return;
    w::AddMoney(share);
    char buf[64];
    std::snprintf(buf, sizeof(buf), T(Txt::PartnerReward, m_cfg.language), share);
    m_hud.Toast(buf, kGood, now);
    Log("partner %u's event paid %d, our share %d", sender, p.end.reward, share);
}

int Director::Force(EventType type, int variant, const Point* at) {
    if (sa::GameState() != 9 || !sa::FindPlayerPed(0)) return 0;
    if (m_event) Finish(Outcome::Aborted);
    Point spot;
    float heading = 0.0f;
    if (at) {
        spot = *at;
        heading = static_cast<float>(m_rng.Range(0, 359));
    } else {
        Point me = w::ToPoint(sa::FindPlayerPed(0)->GetPosition());
        SpotRange r = RangeFor(type);
        if (!w::FindSpot(me, r.minR, r.maxR, Info(type).carNode, false, m_rng, spot, &heading)) return 0;
    }
    return Start(type, variant, spot, heading) ? 1 : 0;
}

void Director::Inject(bool accept, bool decline, bool honk) {
    m_injectAccept |= accept;
    m_injectDecline |= decline;
    m_injectHonk |= honk;
}

void Director::Read(RandomEventsStatus& out) const {
    out = m_last;
    out.finished = m_finished;
    if (!m_event) return;
    const Event& e = *m_event;
    out.type = static_cast<int32_t>(e.type);
    out.active = e.active ? 1 : 0;
    out.phase = e.phase;
    out.variant = e.variant;
    for (size_t i = 0; i < 4; ++i) out.peds[i] = i < e.peds.size() ? e.peds[i] : -1;
    for (size_t i = 0; i < 2; ++i) out.cars[i] = i < e.cars.size() ? e.cars[i] : -1;
    out.spotX = e.at.x;
    out.spotY = e.at.y;
    out.spotZ = e.at.z;
    out.hasDest = e.hasDest ? 1 : 0;
    out.destX = e.dest.x;
    out.destY = e.dest.y;
    out.destZ = e.dest.z;
    if (e.questionBlip) {
        sa::TraceInfo t = sa::Trace(e.questionBlip);
        out.questionBlipSprite = t.inUse ? t.sprite : -1;
        out.questionBlipType = t.inUse ? t.type : -1;
    }
}

}  // namespace revents
