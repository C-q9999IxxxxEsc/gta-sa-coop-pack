#include "shared/api/AmbientPedApi.h"

#include <algorithm>
#include <map>
#include <utility>
#include "entities/mission/Mission.h"
#include "entities/ped/Peds.h"
#include "entities/ped/PedTasks.h"
#include "entities/player/Players.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/api/net-session/Session.h"
#include "shared/game/Script.h"

namespace coop {
namespace {
using namespace game;
using namespace ambient;
using pedtasks::FindTask;
using script::Cmd;
static_assert(MaxPlayers == proto::kMaxPlayers);

constexpr int kIntervene = 0x05E2;
struct Issued {
    Identity cop, suspect;
    pedtasks::Record* record;
    void* event;
    void* queued;
    void* instance;
    void* patrolDefault;
    bool cancelAfterExit = false;
};
struct Hit {
    int source;
    uint32_t time;
};

struct AmbientPeds final : Module {
    uint32_t world = 1, nextToken = 0;
    std::map<int, uint64_t> excluded;
    std::map<uint32_t, Issued> issued;
    bool sampling = false;
    std::map<int, Hit> before;

    AmbientPeds() { core::RegisterModule(this); }
    const char* Name() const override { return "AmbientPeds"; }
    void Reset() {
        ++world;
        excluded.clear();
        issued.clear();
        before.clear();
        sampling = false;
    }
    void OnGameStarted() override { Reset(); }
    void OnGameShutdown() override { Reset(); }
    void OnSessionStart() override { Reset(); }
    void OnSessionEnd() override { Reset(); }
    void OnPeerLeave(uint8_t) override { Reset(); }
    void OnPeerResync(uint8_t) override { Reset(); }
    void OnPreProcess() override;
    void OnPostProcess() override;
} g_ambient;

uint8_t Local() { return Net().Online() ? Net().MyId() : 0; }
bool Ready() {
    if (core::IsRestarting() || !core::IsPlayerReady() || Net().GetState() == Session::State::Connecting) return false;
    auto* pool = PedPool();
    return pool && pool->objects && pool->byteMap && pool->size > 0 && IsPedValid(FindPlayerPed(0));
}
CPed* Checked(int handle) {
    if (handle < 0 || !Ready() || (handle >> 8) >= PedPool()->size || (handle & 0x80)) return nullptr;
    CPed* ped = GetPed(handle);
    return IsPedValid(ped) && ped->IsPed() ? ped : nullptr;
}
int DamageSource(CPed* p) {
    auto* source = Field<CPed*>(p, 0x764);
    return IsPedValid(source) && source->IsPed() ? GetPedRef(source) : -1;
}

// A relayed hit arrives in Session::Update. CJ's event can already be 72 instead
// of 9 after CGame::Process. Preserve only evidence for that exact damage tuple.
void AmbientPeds::OnPreProcess() {
    before.clear();
    if (!sampling) return;
    sampling = false;
    if (!Ready()) return;
    auto* pool = PedPool();
    for (int i = 0; i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* p = (CPed*)(pool->objects + (size_t)i * kPedPoolElemSize);
        if (!p->IsPed() || !p->Intelligence() || Field<uint8_t>(p->Intelligence(), 0xD1) != 9) continue;
        auto time = Field<uint32_t>(p, 0x768);
        if (TimeMs() - time > 250 || Players::Instance().FindByPed(p)) continue;
        auto* np = Peds::Instance().Find(p);
        if (np && np->owner != Local()) continue;
        int source = DamageSource(p);
        if (source >= 0) before[GetPedRef(p)] = {source, time};
    }
}
bool Alive(CPed* p) { return p->Health() > 0 && p->PedState() != 54 && p->PedState() != 55; }
Position Pos(const CVector& v) { return {v.x, v.y, v.z}; }
uint32_t Age(uint64_t then) { return (uint32_t)std::min<uint64_t>(NowMs() - then, UINT32_MAX); }

void ReadFrame(Frame* f) {
    *f = {};
    f->world = g_ambient.world;
    f->now = (uint32_t)NowMs();
    f->local = Local();
    f->online = Net().Online();
    f->restarting = core::IsRestarting();
    if (!Ready() || f->local >= MaxPlayers) return;
    f->ready = 1;
    f->slots = PedPool()->size;
    f->gameTime = TimeMs();
    f->saving = core::SavingSnapshot() || MenuActive();
    f->prologue = core::InPrologue();
    f->mission = core::IsOnMission() || RunningMission() || HostMissionRecent(0) || HostReplicating() ||
                 SideLeading() || SideLeader() != 0xFF;
    f->scene = cam::WideScreenOn() || Ref<uint8_t>(0xB5F851) || HostCutsceneHere() || SceneWatched() ||
               Ref<uint8_t>(addr::UserPause) || Ref<uint8_t>(addr::CodePause);
    auto* me = FindPlayerPed(0);
    auto& local = f->players[f->local];
    local.present = true;
    local.alive = Alive(me);
    local.area = AreaOf(me);
    local.pos = Pos(me->GetPosition());
    if (void* wanted = Call<0x56E230, void*>(-1)) {
        local.known = true;
        local.wanted = (uint8_t)Field<int32_t>(wanted, 0x2C);
    }
    if (!f->online) return;
    for (auto& [id, info] : Net().Peers()) {
        if (id == f->local || id >= MaxPlayers) continue;
        auto& p = f->players[id];
        p.present = true;
        auto* rp = Players::Instance().Get(id);
        if (!rp || !rp->hasState) continue;
        p.known = true;
        p.age = Age(rp->stateRecvMs);
        p.pos = Pos(rp->state.pos);
        p.area = rp->state.area;
        p.wanted = rp->state.wanted;
        p.alive = rp->state.health && !(rp->state.flags & OnFootState::F_DEAD);
    }
}

int8_t FireType(int item) {
    if (!WeaponInTable(item)) return -1;
    auto* info = Call<0x743C60, int*>(item, 1);
    return info && *info >= 0 && *info <= 5 ? (int8_t)*info : -1;
}

bool ChangingSeat(CPed* p) {
    for (int type : {700, 701, 704, 705, 706, 707, 712, 713, 714, 718, 720, 730})
        if (FindTask(p, type)) return true;
    return false;
}

bool PatrolSeat(CPed* p, const PedSyncState* mirror = nullptr) {
    auto* v = p->VehicleIfIn();
    if (!IsVehicleValid(v) || !v->IsVehicle() || (v->VehicleClass() != VEHICLE_TYPE_AUTOMOBILE && !v->IsBike()))
        return false;
    int seat = PassengerSeatOf(v, p);
    // Only the driver can stop a moving patrol. A passenger's leave task
    // otherwise waits for the car to slow down while it drives away.
    if (seat < -1 || (seat >= 0 && v->MoveSpeed().Length() > 0.01f)) return false;
    auto* nv = Vehicles::Instance().Find(v);
    if (nv && (nv->script || nv->apart || nv->handedUntil)) return false;
    // A mirror is locally mission-created. Check the owner's seat and vehicle instead.
    if (mirror)
        return nv && nv->netId == mirror->vehNetId && seat == mirror->seat &&
               (mirror->flags & PedSyncState::F_IN_VEHICLE) &&
               !(mirror->flags & (PedSyncState::F_ENTERING | PedSyncState::F_LEAVING));
    return v->CreatedBy() == 1 && (!nv || nv->owner == Local());
}

int Snapshot(CPed* p, Ped* out) {
    if (!p || !p->IsPed() || !p->Intelligence()) return 0;
    Ped& s = *out;
    s = {};
    s.id = {GetPedRef(p), 0, Local(), 0};
    s.type = (uint8_t)p->PedType();
    s.pos = Pos(p->GetPosition());
    s.area = AreaOf(p);
    s.alive = Alive(p);
    s.onFoot = !p->InVehicle();
    s.fireType = -1;
    s.source = -1;
    if (p == FindPlayerPed(0)) {
        s.id.player = true;
    } else if (auto* rp = Players::Instance().FindByPed(p)) {
        if (!rp->hasState || rp->pedHandle != s.id.handle) return 0;
        s.id.player = true;
        s.id.owner = rp->id;
        s.age = Age(rp->stateRecvMs);
        s.alive &= rp->state.health && !(rp->state.flags & OnFootState::F_DEAD);
        s.area = rp->state.area;
        return 1;
    } else {
        auto& peds = Peds::Instance();
        if (auto* np = peds.Find(p)) {
            s.id.owner = np->owner;
            s.id.netId = np->netId;
            if (np->owner != Local()) {
                if (!np->hasState || np->apart || np->handedUntil || !Net().Peer(np->owner)) return 0;
                const auto& st = np->state;
                s.age = Age(np->recvMs);
                s.stateTime = st.time;
                s.area = st.area;
                s.type = np->pedType;  // SpawnMirror creates remote officers as civilians
                s.eligible = (st.extra & PedSyncState::X_AMBIENT) && !(st.extra & PedSyncState::X_WAVE) &&
                             s.type >= PED_TYPE_CIVMALE && s.type < PED_TYPE_SPECIAL;
                s.alive &= st.health && !(st.flags & PedSyncState::F_DEAD);
                s.onFoot &= !(st.flags & (PedSyncState::F_ENTERING | PedSyncState::F_LEAVING | PedSyncState::F_IN_VEHICLE));
                if (s.type == Cop && s.eligible) s.patrolSeat = PatrolSeat(p, &st);
                s.fireType = FireType(st.weapon);
                return 1;
            }
        }
        s.eligible = peds.Ambient(p);
        if (s.type == Cop && s.eligible) {
            if (ChangingSeat(p)) s.onFoot = false;
            else if (!s.onFoot) s.patrolSeat = PatrolSeat(p);
        }
        if (p->ActiveWeaponSlot() < 13) s.fireType = FireType(p->ActiveWeapon().type);
    }
    // 080E reads the highest priority script event; +764 is the registered *base* entity pointer.
    s.event = Field<uint8_t>(p->Intelligence(), 0xD1);
    s.damageTime = Field<uint32_t>(p, 0x768);
    s.source = DamageSource(p);
    if (auto it = g_ambient.before.find(s.id.handle); it != g_ambient.before.end() &&
        it->second.source == s.source && it->second.time == s.damageTime) s.event = 9;
    return 1;
}

uint32_t Enumerate(Ped* out, uint32_t capacity) {
    if (!Ready()) return 0;
    g_ambient.sampling = true;
    auto* pool = PedPool();
    uint32_t n = 0;
    for (int i = 0; i < pool->size && n < capacity; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* ped = (CPed*)(pool->objects + (size_t)i * kPedPoolElemSize);
        n += Snapshot(ped, out + n);
    }
    return n;
}
int Resolve(int handle, Ped* out) { return Snapshot(Checked(handle), out); }
int Network(uint8_t owner, uint16_t id, Ped* out) {
    if (!Ready() || owner >= MaxPlayers) return 0;
    auto& peds = Peds::Instance();
    if (!id) {
        auto* rp = Players::Instance().Get(owner);
        auto* p = owner == Local() ? FindPlayerPed(0) : (rp ? rp->ped : nullptr);
        return IsPedValid(p) && Snapshot(p, out) && out->id.player && out->id.owner == owner;
    }
    if (peds.OwnerOf(id) != owner) return 0;
    auto* p = Checked(peds.HandleOf(id));
    if (!p || (owner == Local() && peds.FindOwned(id) != p)) return 0;
    return Snapshot(p, out) && !out->id.player && out->id.owner == owner && out->id.netId == id;
}
int Spotted(int cop, int suspect) {
    return Checked(cop) && Checked(suspect) && Cmd(0x09ED).I(cop).I(suspect).Run();
}
void Exclude(int handle) {
    auto* p = Checked(handle);
    if (p && p->PedType() == Cop) g_ambient.excluded[handle] = NowMs();
}

CPed* Exact(const Identity& id) {
    auto* p = Checked(id.handle);
    if (!p || id.player || p == FindPlayerPed(0) || Players::Instance().FindByPed(p)) return nullptr;
    auto& peds = Peds::Instance();
    auto* np = peds.Find(p);
    if (!np) return !id.netId && id.owner == Local() ? p : nullptr;
    if (np->owner != id.owner || (id.netId && id.netId != np->netId)) return nullptr;
    if (id.owner == Local() && peds.FindOwned(np->netId) != p) return nullptr;
    return p;
}

// Check membership before reading the event: a script record can outlive its event.
void* QueuedTask(CPed* p, void* event) {
    auto* group = (uint8_t*)p->Intelligence() + 0x68;
    if (!event || !CallMethod<0x4AB6A0, bool>(group, event) || CallVirtual<1, int>(event) != 32) return nullptr;
    return Field<void*>(event, 0x10);  // CEventScriptCommand::m_task
}

bool Matches(const Issued& issued, void* task) {
    if (!task || CallVirtual<4, int>(task) != 1000) return false;
    auto* target = Exact(issued.suspect);
    return target && Field<CPed*>(task, 0x10) == target;
}

// Match the exact script record and root task, never just a task type. Don't dereference a saved task pointer.
int MatchingSlot(Issued& issued, CPed* p) {
    auto& r = *issued.record;
    if (r.ped != p || r.opcode != kIntervene || r.event || !r.task || !p->Intelligence()) return -1;
    if (issued.instance && issued.instance != r.task) return -1;
    for (int i = 0; i < 5; ++i) {
        void* task = Field<void*>(p->Intelligence(), 4 + 4 * i);
        if (task != r.task || !Matches(issued, task)) continue;
        // The script event's task is cloned when GTA promotes it to a primary slot.
        issued.instance = task;
        if (i != 3) issued.patrolDefault = nullptr;  // no displaced patrol
        return i;
    }
    return -1;
}

bool Busy(CPed* p, int primary) {
    if (pedtasks::TaskPending(p) || g_ambient.excluded.count(GetPedRef(p))) return true;
    bool space = false;
    for (auto& r : pedtasks::records) {
        if (r.ped == p) return true;
        if (!r.ped && !r.event && !r.task) space = true;
    }
    // Drivers and riders wander (711) above simple drive (709); passengers can
    // have just 709. Cop-in-car (1106) is a targeted pursuit, not a patrol.
    bool driving = p->InVehicle() && (primary == 709 || primary == 711 || primary == 725);
    if (!space || (!driving && primary != -1 && primary != 203 && primary != 912 && primary != 1104)) return true;
    // Leave all three higher priority response slots alone, including temporary events.
    for (int i = 0; i < 3; ++i)
        if (Field<void*>(p->Intelligence(), 4 + 4 * i)) return true;
    for (int t : {103, 104, 724, 729, 1000, 1001, 1002, 1016, 1017, 1019, 1022, 1100, 1101, 1103, 1105, 1106})
        if (FindTask(p, t)) return true;
    return false;
}

int Inspect(const Identity* cop, uint32_t token, Task* out) {
    auto* p = Exact(*cop);
    if (!p || cop->owner != Local() || p->PedType() != Cop || !p->Intelligence()) return 0;
    *out = {};
    out->status = out->target = -1;
    Cmd(0x062E).I(cop->handle).I(kIntervene).Out(&out->status).Run();
    out->primary = ActivePrimaryTaskType(p);
    if (!token) out->busy = Busy(p, out->primary);
    else if (auto it = g_ambient.issued.find(token); it != g_ambient.issued.end() &&
             Exact(it->second.cop) == p && MatchingSlot(it->second, p) >= 0) {
        out->matching = true;
        out->target = it->second.suspect.handle;
    }
    return 1;
}

int Model(uint8_t far) { return far ? 346 : 334; }
int Loaded(uint8_t far) { return IsModelLoaded(Model(far)); }
void Request(uint8_t far) {
    // Same transient streaming request as mirrors. No GAME_REQUIRED/MISSION_REQUIRED
    // claim to clear on cancellation (clearing either would release other scripts' models).
    if (IsValidModel(Model(far))) RequestCopyModel(Model(far), false);
}
uint32_t Assign(uint32_t world, const Identity* cop, const Identity* suspect, uint8_t far) {
    Frame f;
    ReadFrame(&f);
    if (world != f.world || !f.ready || f.saving || f.scene || f.prologue || f.mission ||
        !f.players[f.local].known || f.players[f.local].wanted || !Loaded(far)) return 0;
    Ped c, s;
    Task task;
    auto* officer = Exact(*cop);
    if (!Snapshot(officer, &c) || !Snapshot(Exact(*suspect), &s) || !c.eligible || !s.eligible ||
        !c.alive || !s.alive || (!c.onFoot && !c.patrolSeat) || c.area != s.area || s.type == Cop || s.age > 1000 ||
        s.fireType < 0 || (s.fireType == 1 || s.fireType == 2) != far ||
        !Inspect(cop, 0, &task) || task.busy || task.status != 7) return 0;
    // 05E2 deletes slot 3. Remember the fallback beneath a foot patrol. For a
    // seated cop the native exit itself changes default drive (709) to wander (912).
    auto* patrolDefault = task.primary == 912 || task.primary == 1104
        ? Field<void*>(officer->Intelligence(), 0x14) : nullptr;
    Cmd(script::OP_GIVE_WEAPON_TO_CHAR).I(cop->handle).I(far ? 22 : 3).I(far ? 100 : 1).Run();
    Cmd(kIntervene).I(cop->handle).I(suspect->handle).Run();
    for (auto& r : pedtasks::records) {
        if (r.ped != officer || r.opcode != kIntervene) continue;
        uint32_t token = ++g_ambient.nextToken;
        g_ambient.issued[token] = {c.id, s.id, &r, r.event, QueuedTask(officer, r.event), r.task, patrolDefault};
        return token;  // asynchronous: the caller still needs to confirm the task
    }
    return 0;
}
bool CanResumePatrol(const Issued& issued, CPed* p, int slot) {
    if (!issued.instance || !issued.patrolDefault || p->InVehicle() || ChangingSeat(p) ||
        g_ambient.excluded.count(issued.cop.handle)) return false;
    auto* intel = p->Intelligence();
    auto* fallback = Field<void*>(intel, 0x14);
    if (fallback != issued.patrolDefault || CallVirtual<4, int>(fallback) != 203) return false;
    // Event responses in slots 0..2 (e.g. avoiding a pedestrian) keep priority.
    // Restore the patrol underneath them, never over a successor in slot 3.
    if (slot != 3 && Field<void*>(intel, 0x10)) return false;
    for (auto& r : pedtasks::records)
        if (r.ped == p && (&r != issued.record || slot != 3)) return false;
    return true;
}

void Retire(uint32_t token, int mode) {
    auto entry = g_ambient.issued.extract(token);
    if (entry.empty()) return;
    auto& issued = entry.mapped();
    if (mode == Forget || issued.cop.owner != Local()) return;
    auto* p = Exact(issued.cop);
    if (!p || !p->Intelligence() || !Alive(p) || p->PedType() != Cop || !Peds::Instance().Ambient(p)) return;
    auto& r = *issued.record;
    if (r.event) {
        if (issued.instance || r.ped != p || r.opcode != kIntervene || r.event != issued.event) return;
        auto* queued = QueuedTask(p, r.event);
        if (queued != issued.queued || !Matches(issued, queued)) return;
        auto* group = (uint8_t*)p->Intelligence() + 0x68;
        CallMethod<0x4AB5A0>(group, r.event);  // CEventGroup::Remove: deletes just this event
        CallMethod<0x4AB700>(group);           // Reorganise: compact the resulting gap
        CallMethod<0x608350>(&r);              // flush its scripted task record
        return;
    }
    int slot = MatchingSlot(issued, p);
    // SetTask deletes the old chain immediately. Let GTA finish an uninterruptible
    // exit rather than dropping the officer's door or dismount animation midway.
    if (slot >= 0) {
        auto* sub = Field<void*>(issued.instance, 8);
        if (sub && CallVirtual<4, int>(sub) == 704 &&
            (issued.cancelAfterExit || !CallVirtual<6, bool>(issued.instance, p, 1, nullptr))) {
            if (mode == Cancel) {
                issued.cancelAfterExit = true;
                g_ambient.issued.insert(std::move(entry));
            }
            return;
        }
    }
    void* replacement = nullptr;
    if (mode == ResumePatrol && CanResumePatrol(issued, p, slot)) {
        replacement = Call<0x673D00, void*>(p);  // GetWanderTaskByPedType: fresh WanderCop
        if (replacement) slot = 3;
    }
    if (slot < 0) return;
    // CTaskManager::SetTask leaves every other primary and secondary task intact.
    CallMethod<0x681AF0>((uint8_t*)p->Intelligence() + 4, replacement, slot, false);
}

void AmbientPeds::OnPostProcess() {
    if (!excluded.empty()) {
        auto now = NowMs();
        std::erase_if(excluded, [now](auto& e) { return now - e.second >= 500; });
    }
    // A wanted/mission takeover or mod unload can happen mid-exit. Revalidate
    // the exact task on the owner even when the mod has stopped ticking.
    for (auto it = issued.begin(); it != issued.end();) {
        auto current = it++;
        if (current->second.cancelAfterExit) Retire(current->first, Cancel);
    }
}

}  // namespace

// Linked-in test modules can decorate the bridge before the first tick. Mods get a read-only view.
ambient::Api ambientBridge{sizeof(ambient::Api), ambient::Version, ReadFrame, Enumerate, Resolve, Network,
                           Spotted, Exclude, Inspect, Loaded, Request, Assign, Retire};
}  // namespace coop

extern "C" __declspec(dllexport) const ambient::Api* __cdecl CoopGetAmbientPedApiV1(uint32_t size, uint32_t version) {
    return size == sizeof(ambient::Api) && version == ambient::Version ? &coop::ambientBridge : nullptr;
}
