#include "Fixtures.h"

#include "entities/player/Players.h"
#include "shared/game/Script.h"

namespace coop::test {
using namespace game;
using namespace game::script;

// 1.0 US population multipliers, read at 0x6148B3 and 0x614846 respectively.
static float& PedDensity() { return Ref<float>(0x8D2530); }
static float& CarDensity() { return Ref<float>(0x8A5B20); }

void Fixtures::SetTraffic(float cars, float peds) {
    if (!savedDensity) {
        oldPeds = PedDensity();
        oldCars = CarDensity();
        savedDensity = true;
    }
    PedDensity() = peds;
    CarDensity() = cars;
}

void Fixtures::Begin(uint32_t generation) {
    world = generation;
    auto* me = FindPlayerPed(0);
    player = GetPedRef(me);
    oldPos = me->GetPosition();
    oldArea = me->AreaCode();
    if (auto* info = PlayerInfo(0)) oldMoney = info->money;
}

void Fixtures::Teleport(CVector to, int area) {
    moved = true;
    Cmd(OP_SET_AREA_VISIBLE).I(area).Run();
    Cmd(OP_SET_CHAR_AREA_VISIBLE).I(player).I(area).Run();
    Cmd(OP_REQUEST_COLLISION).F(to.x).F(to.y).Run();
    Cmd(OP_LOAD_SCENE).F(to.x).F(to.y).F(to.z).Run();
    Cmd(OP_SET_CHAR_COORDINATES).I(player).F(to.x).F(to.y).F(to.z - 1.f).Run();
}

bool Fixtures::Stream(std::initializer_list<int> models) {
    bool loaded = true;
    for (int model : models) {
        if (IsModelLoaded(model)) continue;
        RequestCopyModel(model, true);
        loaded = false;
    }
    return loaded;
}

bool Fixtures::Ground(CVector& point) {
    bool found = false;
    float z = Call<0x5696C0, float>(point.x, point.y, point.z + 3.5f, &found, (CEntity**)nullptr);
    if (!found || std::abs(z - point.z) >= 1.5f) return false;
    point.z = z;
    return true;
}

int Fixtures::Civilian(int model, CVector p) {
    if (!IsModelLoaded(model) || !HasRoom(PedPool(), 1, "ped")) return -1;
    int h = -1;
    Cmd(OP_CREATE_CHAR).I(PED_TYPE_CIVMALE).I(model).F(p.x).F(p.y).F(p.z).Out(&h).Run();
    if (!GetPed(h)) return -1;
    peds.push_back(h);
    if (GetPed(h)->ModelIndex() != model) return -1;
    Cmd(OP_MARK_CHAR_AS_NO_LONGER_NEEDED).I(h).Run();
    return h;
}

int Fixtures::Vehicle(int model, CVector p, bool keepUntilReset) {
    if (!IsModelLoaded(model) || !HasRoom(VehiclePool(), 1, "vehicle")) return -1;
    int h = -1;
    Cmd(OP_CREATE_CAR).I(model).F(p.x).F(p.y).F(p.z + .1f).Out(&h).Run();
    if (!GetVehicle(h)) return -1;
    vehicles.push_back(h);
    if (GetVehicle(h)->ModelIndex() != model) return -1;
    if (!keepUntilReset) Cmd(OP_MARK_CAR_AS_NO_LONGER_NEEDED).I(h).Run();
    return h;
}

int Fixtures::PoliceDriver(int vehicle) {
    auto* v = GetVehicle(vehicle);
    if (!v || v->Driver() || v->NumPassengers() || !HasRoom(PedPool(), 2, "police")) return -1;
    // 1.0 US AddPoliceCarOccupants: 523 -> 41C3BC, 596 -> 41C0C8. At zero
    // stars 41C23B can randomly add a passenger. Isolate the native driver.
    Call<0x41C070>(v, false);
    int driver = GetPedRef(v->Driver());
    if (driver >= 0) peds.push_back(driver);
    for (int i = 0; i < 8; ++i) {
        int passenger = GetPedRef(v->Passengers()[i]);
        if (passenger < 0) continue;
        peds.push_back(passenger);
        Cmd(OP_DELETE_CHAR).I(passenger).Run();
    }
    return v->NumPassengers() ? -1 : driver;
}

bool Fixtures::Restore(const ambient::Frame& frame) {
    if (frame.restarting || world != frame.world) return false;
    if (savedDensity) {
        PedDensity() = oldPeds;
        CarDensity() = oldCars;
    }
    if (player < 0 || !frame.ready) return false;
    auto* me = FindPlayerPed(0);
    if (!me || GetPed(player) != me) return false;
    if (me->InVehicle()) {
        CVector p = me->GetPosition();
        Cmd(OP_WARP_CHAR_FROM_CAR_TO_COORD).I(player).F(p.x).F(p.y).F(p.z + 1.5f).Run();
    }
    auto* info = PlayerInfo(0);
    if (info) info->money = oldMoney;
    bool clean = true;
    for (int h : peds) {
        if (GetPed(h)) Cmd(OP_DELETE_CHAR).I(h).Run();
        clean &= !GetPed(h);
    }
    for (int h : vehicles) {
        if (auto* v = GetVehicle(h); v && !v->Driver() && !v->NumPassengers()) Cmd(OP_DELETE_CAR).I(h).Run();
        clean &= !GetVehicle(h);
    }
    if (!moved) return clean && info && info->money == oldMoney;
    if (me->InVehicle()) return false;
    Teleport(oldPos, oldArea);
    return clean && info && info->money == oldMoney && me->AreaCode() == oldArea &&
           (me->GetPosition() - oldPos).Length() < 1.f;
}

bool PedState::Read(int handle, int vehicle) {
    auto* ped = GetPed(handle);
    if (!ped || !ped->Intelligence()) return false;
    *this = {};
    seat = PassengerSeatOf(GetVehicle(vehicle), ped);
    move = ped->MoveState();
    for (int i = 0; i < 5; ++i) {
        auto* root = Field<void*>(ped->Intelligence(), 4 + 4 * i);
        if (!root) continue;
        slots[i] = CallVirtual<4, int>(root);
        if (slots[i] == 1000) {
            if (auto* sub = Field<void*>(root, 8)) child = CallVirtual<4, int>(sub);
        }
    }
    return true;
}

bool Walk::Update(int handle, bool continuous, uint32_t now, float metres, uint32_t duration) {
    auto* ped = GetPed(handle);
    if (!continuous || !ped || ped->MoveState() != PEDMOVE_WALK) {
        *this = {};
        return false;
    }
    if (!since) {
        origin = ped->GetPosition();
        since = now;
    }
    distance = (ped->GetPosition() - origin).Length2D();
    return distance >= metres && now - since >= duration;
}

}  // namespace coop::test
