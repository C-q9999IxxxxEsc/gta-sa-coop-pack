#include "world.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <cmath>

namespace revents::world {
namespace {
using namespace sa;

using ShareFn = void(__cdecl*)(int);
using SessionFn = int(__cdecl*)();
ShareFn g_share = nullptr;
SessionFn g_session = nullptr;
bool g_bound = false;

// CREATE_CHAR / CREATE_CAR inside the share scope: coop replicates them (CoopShareScriptEntities)
struct Shared {
    Shared() {
        if (g_share) g_share(1);
    }
    ~Shared() {
        if (g_share) g_share(0);
    }
};

constexpr float kRad = 0.01745329252f;

// Known streets of the three cities, for rides (snapped to the nearest road once its nodes are loaded).
constexpr Point kDestinations[] = {
    // Los Santos
    {2495.0f, -1665.0f, 13.3f},  // Grove Street
    {2228.0f, -1728.0f, 13.4f},  // Ganton gym
    {2105.0f, -1795.0f, 13.4f},  // Idlewood pizza
    {1760.0f, -1880.0f, 13.4f},  // Unity Station
    {1480.0f, -1735.0f, 13.4f},  // Pershing Square
    {1550.0f, -1440.0f, 13.4f},  // Downtown
    {1180.0f, -1325.0f, 13.6f},  // All Saints
    {815.0f, -1340.0f, 13.5f},   // Market Station
    {830.0f, -1790.0f, 13.6f},   // Verona Beach
    {500.0f, -1530.0f, 14.5f},   // Rodeo
    {2230.0f, -1150.0f, 25.8f},  // Jefferson
    {2420.0f, -1240.0f, 24.0f},  // East Los Santos
    {1685.0f, -2255.0f, 13.4f},  // the airport
    {2200.0f, -2220.0f, 13.5f},  // Ocean Docks
    {2450.0f, -1930.0f, 13.5f},  // Willowfield
    {1840.0f, -2020.0f, 13.4f},  // El Corona
    // San Fierro
    {-2030.0f, 165.0f, 28.8f},   // Doherty
    {-2160.0f, 650.0f, 52.0f},   // Chinatown
    {-1990.0f, 600.0f, 35.0f},   // Downtown
    {-1760.0f, 900.0f, 24.8f},   // Financial
    {-2400.0f, -120.0f, 35.0f},  // Garcia
    // Las Venturas
    {2040.0f, 1520.0f, 10.7f},   // the Strip
    {2180.0f, 1680.0f, 10.8f},   // Come-a-Lot
    {2030.0f, 1010.0f, 10.7f},   // Four Dragons
    {1700.0f, 1460.0f, 10.8f},   // the airport
    {2460.0f, 1260.0f, 10.7f},   // East Las Venturas
};

float HeadingTo(const CVector& from, const CVector& to) {
    return std::atan2(-(to.x - from.x), to.y - from.y) / kRad;  // GTA: 0 = north, counter-clockwise
}

}  // namespace

void BindCoop() {
    if (g_bound) return;
    HMODULE coop = GetModuleHandleW(L"coop.asi");
    if (!coop) coop = GetModuleHandleW(L"coop.dll");
    if (!coop) return;
    g_share = reinterpret_cast<ShareFn>(GetProcAddress(coop, "CoopShareScriptEntities"));
    g_session = reinterpret_cast<SessionFn>(GetProcAddress(coop, "CoopGetSessionMode"));
    g_bound = true;
}

bool CoopBound() { return g_share != nullptr; }
int SessionMode() { return g_session ? g_session() : 0; }

bool Request(std::initializer_list<int> models) { return Request(std::vector<int>(models)); }

bool Request(const std::vector<int>& models) {
    bool all = true;
    for (int m : models) {
        if (ScriptCmd(op::HAS_MODEL_LOADED).I(m).Run()) continue;
        ScriptCmd(op::REQUEST_MODEL).I(m).Run();
        all = false;
    }
    return all;
}

void ReleaseModels(const std::vector<int>& models) {
    for (int m : models) ScriptCmd(op::MARK_MODEL_AS_NO_LONGER_NEEDED).I(m).Run();
}

int CreatePed(int pedType, int model, const Point& at, float headingDeg) {
    int h = -1;
    {
        Shared share;
        ScriptCmd(op::CREATE_CHAR).I(pedType).I(model).F(at.x).F(at.y).F(at.z).Out(&h).Run();
    }
    if (!GetPed(h)) return -1;
    ScriptCmd(op::SET_CHAR_HEADING).I(h).F(headingDeg).Run();
    return h;
}

int CreateCar(int model, const Point& at, float headingDeg) {
    int h = -1;
    {
        Shared share;
        ScriptCmd(op::CREATE_CAR).I(model).F(at.x).F(at.y).F(at.z).Out(&h).Run();
    }
    if (!GetVehicle(h)) return -1;
    ScriptCmd(op::SET_CAR_HEADING).I(h).F(headingDeg).Run();
    return h;
}

void WarpIntoCar(int ped, int car) {
    if (Ped(ped) && Car(car)) ScriptCmd(op::WARP_CHAR_INTO_CAR).I(ped).I(car).Run();
}

void SetCarHealth(int car, int health) {
    if (Car(car)) ScriptCmd(op::SET_CAR_HEALTH).I(car).I(health).Run();
}

void UnlockCar(int car) {
    if (Car(car)) ScriptCmd(op::LOCK_CAR_DOORS).I(car).I(1).Run();
}

bool HasFreeSeat(int car) {
    CVehicle* v = Car(car);
    if (!v) return false;
    int seats = std::min<int>(v->MaxPassengers(), 8);
    for (int i = 0; i < seats; ++i)
        if (!v->Passengers()[i]) return true;
    return false;
}

void ReleasePed(int handle, bool remove) {
    CPed* p = Ped(handle);
    if (!p) return;
    if (remove && p->IsAlive() && !p->InVehicle()) {
        ScriptCmd(op::DELETE_CHAR).I(handle).Run();
        return;
    }
    if (p->IsAlive() && !p->InVehicle()) {
        ScriptCmd(op::CLEAR_CHAR_TASKS).I(handle).Run();
        ResumeWander(p);
    }
    ScriptCmd(op::MARK_CHAR_AS_NO_LONGER_NEEDED).I(handle).Run();
}

void ReleaseCar(int handle, bool remove) {
    CVehicle* v = Car(handle);
    if (!v) return;
    CPed* me = FindPlayerPed(0);
    bool mine = me && me->VehicleIfIn() == v;
    if (remove && !mine && !v->Driver()) {
        ScriptCmd(op::DELETE_CAR).I(handle).Run();
        return;
    }
    ScriptCmd(op::MARK_CAR_AS_NO_LONGER_NEEDED).I(handle).Run();
}

CPed* Ped(int handle) { return handle >= 0 ? GetPed(handle) : nullptr; }
CVehicle* Car(int handle) { return handle >= 0 ? GetVehicle(handle) : nullptr; }
bool Alive(int handle) {
    CPed* p = Ped(handle);
    return p && p->IsAlive();
}
Point PedPos(int handle) {
    CPed* p = Ped(handle);
    return p ? ToPoint(p->GetPosition()) : Point{};
}
Point CarPos(int handle) {
    CVehicle* v = Car(handle);
    return v ? ToPoint(v->GetPosition()) : Point{};
}

int BlipForPed(int ped, int colour) {
    int b = 0;
    if (!Ped(ped)) return 0;
    ScriptCmd(op::ADD_BLIP_FOR_CHAR).I(ped).Out(&b).Run();
    if (b) ScriptCmd(op::CHANGE_BLIP_COLOUR).I(b).I(colour).Run();
    return b;
}

int BlipForCar(int car, int colour) {
    int b = 0;
    if (!Car(car)) return 0;
    ScriptCmd(op::ADD_BLIP_FOR_CAR).I(car).Out(&b).Run();
    if (b) ScriptCmd(op::CHANGE_BLIP_COLOUR).I(b).I(colour).Run();
    return b;
}

int BlipForCoord(const Point& at, int colour) {
    int b = 0;
    ScriptCmd(op::ADD_BLIP_FOR_COORD).F(at.x).F(at.y).F(at.z).Out(&b).Run();
    if (b) ScriptCmd(op::CHANGE_BLIP_COLOUR).I(b).I(colour).Run();
    return b;
}

int QuestionBlip(const Point& at) {
    int b = 0;
    ScriptCmd(op::ADD_SPRITE_BLIP_FOR_COORD).F(at.x).F(at.y).F(at.z).I(37 /* RADAR_SPRITE_QMARK */).Out(&b).Run();
    return b;
}

void RemoveBlip(int& blip) {
    if (blip) ScriptCmd(op::REMOVE_BLIP).I(blip).Run();
    blip = 0;
}

void ClearTasks(int ped) {
    if (Alive(ped)) ScriptCmd(op::CLEAR_CHAR_TASKS).I(ped).Run();
}
void Calm(int ped) {
    if (Ped(ped)) ScriptCmd(op::SET_CHAR_DECISION_MAKER).I(ped).I(kEmptyDecisionMaker).Run();
}
void LookAt(int ped, int target, int ms) {
    if (Alive(ped) && Ped(target)) ScriptCmd(op::TASK_LOOK_AT_CHAR).I(ped).I(target).I(ms).Run();
}
void FaceChar(int ped, int target) {
    if (Alive(ped) && Ped(target)) ScriptCmd(op::TASK_TURN_CHAR_TO_FACE_CHAR).I(ped).I(target).Run();
}
void HandsUp(int ped, int ms) {
    if (Alive(ped)) ScriptCmd(op::TASK_HANDS_UP).I(ped).I(ms).Run();
}
void PlayLoop(int ped, const char* anim, const char* block) {
    if (Alive(ped)) ScriptCmd(op::TASK_PLAY_ANIM).I(ped).S(anim).S(block).F(4.0f).I(1).I(0).I(0).I(0).I(-1).Run();
}
void GoTo(int ped, const Point& to, int moveState, int ms) {
    if (Alive(ped)) ScriptCmd(op::TASK_GO_STRAIGHT_TO_COORD).I(ped).F(to.x).F(to.y).F(to.z).I(moveState).I(ms).Run();
}
void Flee(int ped, int threat, float radius, int ms) {
    if (Alive(ped) && Ped(threat)) ScriptCmd(op::TASK_SMART_FLEE_CHAR).I(ped).I(threat).F(radius).I(ms).Run();
}
void Attack(int ped, int target) {
    if (Alive(ped) && Ped(target)) ScriptCmd(op::TASK_KILL_CHAR_ON_FOOT).I(ped).I(target).Run();
}
void EnterAsPassenger(int ped, int car, int ms) {
    if (Alive(ped) && Car(car)) ScriptCmd(op::TASK_ENTER_CAR_AS_PASSENGER).I(ped).I(car).I(ms).I(-1).Run();
}
void EnterAsDriver(int ped, int car, int ms) {
    if (Alive(ped) && Car(car)) ScriptCmd(op::TASK_ENTER_CAR_AS_DRIVER).I(ped).I(car).I(ms).Run();
}
void LeaveCar(int ped, int car) {
    if (Alive(ped) && Car(car)) ScriptCmd(op::TASK_LEAVE_CAR).I(ped).I(car).Run();
}
void Arm(int ped, int weapon, int ammo) {
    if (!Alive(ped)) return;
    ScriptCmd(op::GIVE_WEAPON_TO_CHAR).I(ped).I(weapon).I(ammo).Run();
    ScriptCmd(op::SET_CURRENT_CHAR_WEAPON).I(ped).I(weapon).Run();
}
void Drunk(int ped) {
    if (Alive(ped)) ScriptCmd(op::SET_ANIM_GROUP_FOR_CHAR).I(ped).S("drunkman").Run();
}
void DriveTo(int car, const Point& to, float speed, int style) {
    if (!Car(car)) return;
    ScriptCmd(op::SET_CAR_CRUISE_SPEED).I(car).F(speed).Run();
    ScriptCmd(op::SET_CAR_DRIVING_STYLE).I(car).I(style).Run();
    ScriptCmd(op::CAR_GOTO_COORDINATES).I(car).F(to.x).F(to.y).F(to.z).Run();
}
void Wander(int car, float speed) {
    if (!Car(car)) return;
    ScriptCmd(op::SET_CAR_CRUISE_SPEED).I(car).F(speed).Run();
    ScriptCmd(op::SET_CAR_DRIVING_STYLE).I(car).I(0).Run();
    ScriptCmd(op::CAR_WANDER_RANDOMLY).I(car).Run();
}
void Say(int ped, int context) { PedSay(Ped(ped), static_cast<uint16_t>(context)); }

CPed* Me() { return FindPlayerPed(0); }
int MeHandle() { return GetPedRef(Me()); }
CVehicle* MyCar() {
    CPed* me = Me();
    return me ? me->VehicleIfIn() : nullptr;
}
float MyCarSpeed() {
    CVehicle* v = MyCar();
    return v ? v->MoveSpeed().Length() * 50.0f : 0.0f;  // units per frame at 50 fps: metres per second
}
bool Honking() {
    CPad* pad = GetPad(0);
    return MyCar() && pad->DisablePlayerControls == 0 && pad->NewState.ShockButtonL != 0;
}
bool Aiming() { return GetPad(0)->NewState.RightShoulder1 != 0; }
int Money() { return PlayerInfo(0)->money; }
void AddMoney(int delta) {
    CPlayerInfo* info = PlayerInfo(0);
    long long v = static_cast<long long>(info->money) + delta;
    info->money = static_cast<int32_t>(std::clamp<long long>(v, 0, 999999999));
}
void AddWanted(int level) {
    if (level > 0) ScriptCmd(op::ALTER_WANTED_LEVEL_NO_DROP).I(0).I(level).Run();
}

bool Ground(Point& p) {
    bool found = false;
    float z = FindGroundZFor3DCoord(p.x, p.y, p.z + 3.0f, found);
    if (!found || std::fabs(z - p.z) > 6.0f) return false;
    p.z = z + 1.0f;  // CREATE_CHAR/CREATE_CAR take the centre: a metre up, as the game's own scripts give
    return true;
}

bool OnScreen(const Point& p, float maxDistance) {
    CVector src = cam::Source(), front = cam::Front();
    CVector d = ToVector(p) - src;
    float len = d.Length();
    if (len > maxDistance || len < 0.1f) return len <= maxDistance;
    float dot = (d.x * front.x + d.y * front.y + d.z * front.z) / len;
    return dot > 0.55f;  // inside a ~110 degree cone ahead of the camera
}

bool FindSpot(const Point& from, float minR, float maxR, bool carNode, bool hidden, Rng& rng, Point& out,
              float* headingDeg) {
    if (!paths::InPlace()) return false;
    struct Candidate {
        CVector pos;
        uint32_t area, index;
    };
    Candidate picks[64];
    int n = 0, seen = 0;
    for (uint32_t area = 0; area < 64; ++area) {
        const uint8_t* nodes = paths::AreaNodes(area);
        if (!nodes) continue;
        uint32_t total = paths::NodeCount(area), cars = paths::CarNodeCount(area);
        if (cars > total) continue;
        uint32_t first = carNode ? 0 : cars, last = carNode ? cars : total;
        for (uint32_t i = first; i < last; ++i) {
            const uint8_t* node = nodes + i * 0x1C;
            if (paths::IsWater(node)) continue;
            CVector p = paths::NodePos(node);
            float d = std::hypot(p.x - from.x, p.y - from.y);
            if (d < minR || d > maxR || std::fabs(p.z - from.z) > 20.0f) continue;
            // reservoir sampling over every match: uniform without storing them all
            ++seen;
            if (n < 64) picks[n++] = {p, area, i};
            else if (int j = rng.Range(0, seen - 1); j < 64) picks[j] = {p, area, i};
        }
    }
    for (int tries = 0; tries < n; ++tries) {
        int k = rng.Range(0, n - 1);
        Point p = ToPoint(picks[k].pos);
        if (hidden && OnScreen(p, 140.0f)) continue;
        if (!Ground(p)) continue;
        out = p;
        if (headingDeg) {
            // along the road: towards the nearest other node of the same area
            const uint8_t* nodes = paths::AreaNodes(picks[k].area);
            uint32_t cars = paths::CarNodeCount(picks[k].area), total = paths::NodeCount(picks[k].area);
            uint32_t first = carNode ? 0 : cars, last = carNode ? cars : total;
            float best = 1e9f;
            CVector next = picks[k].pos;
            for (uint32_t i = first; i < last; ++i) {
                if (i == picks[k].index) continue;
                CVector q = paths::NodePos(nodes + i * 0x1C);
                float d = (q - picks[k].pos).Length();
                if (d > 2.0f && d < best) best = d, next = q;
            }
            *headingDeg = best < 1e8f ? HeadingTo(picks[k].pos, next) : static_cast<float>(rng.Range(0, 359));
        }
        return true;
    }
    return false;
}

bool NearestCarNode(const Point& p, float radius, Point& out) {
    if (!paths::InPlace()) return false;
    float best = radius;
    bool found = false;
    for (uint32_t area = 0; area < 64; ++area) {
        const uint8_t* nodes = paths::AreaNodes(area);
        if (!nodes) continue;
        uint32_t cars = std::min(paths::CarNodeCount(area), paths::NodeCount(area));
        for (uint32_t i = 0; i < cars; ++i) {
            const uint8_t* node = nodes + i * 0x1C;
            if (paths::IsWater(node)) continue;
            CVector q = paths::NodePos(node);
            float d = std::hypot(q.x - p.x, q.y - p.y);
            if (d < best) best = d, out = ToPoint(q), found = true;
        }
    }
    return found;
}

bool RideDestination(const Point& from, Rng& rng, Point& out) {
    Point options[sizeof(kDestinations) / sizeof(kDestinations[0])];
    int n = 0;
    for (const Point& d : kDestinations) {
        float dist = Distance2D(d, from);
        if (dist >= 400.0f && dist <= 1600.0f) options[n++] = d;
    }
    if (n > 0) {
        out = options[rng.Range(0, n - 1)];
        return true;
    }
    return FindSpot(from, 250.0f, 340.0f, true, false, rng, out);
}

TraceInfo BlipInfo(int blip) { return Trace(blip); }

}  // namespace revents::world
