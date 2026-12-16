#pragma once
// The game operations the events use. Handles, never pointers, are kept between frames.
#include <cstdint>
#include <initializer_list>
#include <vector>

#include "catalog.h"
#include "game_sa.h"

namespace revents::world {

using sa::CPed;
using sa::CVector;
using sa::CVehicle;

inline Point ToPoint(const CVector& v) { return {v.x, v.y, v.z}; }
inline CVector ToVector(const Point& p) { return {p.x, p.y, p.z}; }

// co-op (all optional: offline the mod runs alone)
void BindCoop();
bool CoopBound();
int SessionMode();  // 0 offline, 1 client, 2 host

// The models an event needs: asked for once, true when all are in memory. Release lets the game drop them again.
bool Request(std::initializer_list<int> models);
bool Request(const std::vector<int>& models);
void ReleaseModels(const std::vector<int>& models);

// People and cars made for an event. Inside CoopShareScriptEntities so coop shows them in the other games.
int CreatePed(int pedType, int model, const Point& at, float headingDeg);
int CreateCar(int model, const Point& at, float headingDeg);
void WarpIntoCar(int ped, int car);
void SetCarHealth(int car, int health);
void UnlockCar(int car);
bool HasFreeSeat(int car);  // a passenger seat nobody sits in
// The end of an event: a ped walks on (a fresh wander task) and becomes the game's to remove; one never seen is deleted.
void ReleasePed(int handle, bool remove);
void ReleaseCar(int handle, bool remove);

CPed* Ped(int handle);           // null when gone
CVehicle* Car(int handle);       // null when gone
bool Alive(int handle);
Point PedPos(int handle);
Point CarPos(int handle);

int BlipForPed(int ped, int colour);
int BlipForCar(int car, int colour);
int BlipForCoord(const Point& at, int colour);
int QuestionBlip(const Point& at);  // RADAR_SPRITE_QMARK on a coordinate blip
void RemoveBlip(int& blip);

namespace colour {
constexpr int Red = 0, Green = 1, Blue = 2, White = 3, Yellow = 4;
}

// tasks
void ClearTasks(int ped);
void Calm(int ped);  // the "Empty" decision maker: it reacts to nothing on its own
void LookAt(int ped, int target, int ms);
void FaceChar(int ped, int target);
void HandsUp(int ped, int ms);
void PlayLoop(int ped, const char* anim, const char* block);
void GoTo(int ped, const Point& to, int moveState, int ms);  // 4 walk, 6 run, 7 sprint
void Flee(int ped, int threat, float radius, int ms);
void Attack(int ped, int target);
void EnterAsPassenger(int ped, int car, int ms);
void EnterAsDriver(int ped, int car, int ms);
void LeaveCar(int ped, int car);
void Arm(int ped, int weapon, int ammo);
void Drunk(int ped);
void DriveTo(int car, const Point& to, float speed, int style);
void Wander(int car, float speed);
void Say(int ped, int context);

// the player
CPed* Me();
int MeHandle();
CVehicle* MyCar();  // the car the player drives or rides, null on foot
float MyCarSpeed();
bool Honking();
bool Aiming();
int Money();
void AddMoney(int delta);
void AddWanted(int level);

// A spot for an event: a pedestrian (or car) path node minR..maxR metres from the player, on the player's level, not
// in water and out of the camera's view when hidden is set. False when the loaded nodes have none.
bool FindSpot(const Point& from, float minR, float maxR, bool carNode, bool hidden, Rng& rng, Point& out,
              float* headingDeg = nullptr);
// The car node nearest to p within radius (loaded areas only).
bool NearestCarNode(const Point& p, float radius, Point& out);
// A destination for a ride: a known street 400..1600 m away, else a road 250..340 m away.
bool RideDestination(const Point& from, Rng& rng, Point& out);
bool Ground(Point& p);  // drops p to the ground under it (within 6 m)
bool OnScreen(const Point& p, float maxDistance);

// Diagnostics for Debug=1: what a blip handle points at in CRadar::ms_RadarTrace.
sa::TraceInfo BlipInfo(int blip);

}  // namespace revents::world
