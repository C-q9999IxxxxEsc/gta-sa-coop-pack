// The Verdant Meadows house (DESHOUS): entrance 186 stands in the room and leads outside, 190 stands at the door upstairs
// and leads in. Both carry CREATE_LINKED_PAIR, so the game never links them. Slot 2 of 29.12 had both open, CJ in the room
// in interior 10; a new game has the door shut until the house is bought. Upstream 0.3.6.1's OpenLockedHouse
// (features/entrances) linked them three seconds in, and CJ lost the exit's marker and could not leave. For both states the
// case checks that the entrances stay as they are for 7 s and that CJ then walks out through the unlinked way out.
#include <windows.h>

#include <cmath>
#include <cstring>

#include "../../Scenario.h"
#include "shared/game/Script.h"

namespace coop::test {
namespace {
using namespace game;

constexpr uintptr_t kEnexPool = 0x96A7D8;  // CEntryExitManager::mp_poolEntryExits, CEntryExit 0x3C bytes
constexpr uintptr_t kExitEnterState = 0x96A7CC;  // CEntryExitManager::ms_exitEnterState
constexpr uint16_t kEnableAccess = 0x4000;
constexpr CVector kInside{418.1f, 2536.8f, 10.0f};  // where the save left CJ

uintptr_t Entry(CPoolHeader* pool, int i) { return (uintptr_t)pool->objects + (uintptr_t)i * 0x3C; }
uint16_t& Flags(uintptr_t e) { return Ref<uint16_t>(e + 0x30); }
uintptr_t& Link(uintptr_t e) { return Ref<uintptr_t>(e + 0x38); }
int8_t Area(uintptr_t e) { return Ref<int8_t>(e + 0x32); }  // the interior its exit position lies in
CVector Middle(uintptr_t e) {  // of m_recEntrance, at m_fEntranceZ
    const float* r = &Ref<float>(e + 0x08);
    return {(r[0] + r[2]) * 0.5f, (r[1] + r[3]) * 0.5f, Ref<float>(e + 0x18)};
}

struct Saved {
    uintptr_t at = 0;
    uint16_t flags = 0;
    uintptr_t link = 0;
};

}  // namespace

struct VerdantMeadowsHouse final : Scenario {
    Saved out, in;  // the way out (exit position outdoors) and the door (exit position in interior 10)
    uint32_t insideSince = 0;
    bool walking = false;
    int areaSeen = -1;

    bool Find() {
        auto* pool = Ref<CPoolHeader*>(kEnexPool);
        if (!pool || !pool->objects || !pool->byteMap) return false;
        for (int i = 0; i < pool->size; ++i) {
            if (pool->byteMap[i] < 0) continue;
            uintptr_t e = Entry(pool, i);
            if (_strnicmp((const char*)e, "DESHOUS", 8)) continue;
            CVector m = Middle(e);
            if (std::fabs(m.x - kInside.x) > 10.0f || std::fabs(m.y - kInside.y) > 10.0f) continue;  // the other DESHOUS
            Saved& s = Area(e) == 0 ? out : in;
            s = {e, Flags(e), Link(e)};
        }
        return out.at && in.at;
    }

    uint16_t doorFlags = 0;  // the state the case gave the door
    bool Untouched() const {
        return !Link(out.at) && !Link(in.at) && (Flags(out.at) & kEnableAccess) && Flags(in.at) == doorFlags;
    }

    void Plan() override {
        fixture.QuietStreet();
        for (bool bought : {true, false}) {
            Setup(bought ? "bought" : "unbought",
                  bought ? "both entrances open and unlinked, as in the save" : "door shut until bought, way out open", 5000,
                  [this, bought] {
                      if (!out.at && !Expect(Find(), "the Verdant Meadows house's two DESHOUS entrances are not in the pool"))
                          return false;
                      for (const Saved* s : {&out, &in}) Link(s->at) = 0;
                      Flags(out.at) |= kEnableAccess;
                      if (bought) Flags(in.at) |= kEnableAccess;
                      else Flags(in.at) &= ~kEnableAccess;
                      doorFlags = Flags(in.at);
                      walking = false;
                      Record(bought ? "bought" : "unbought");
                      fixture.Teleport({kInside.x, kInside.y, kInside.z + 1.0f}, 10);
                      return true;
                  });
            Setup("inside", "CJ stands in interior 10 in free roam with his controls", 15000, [this] {
                auto* me = FindPlayerPed(0);
                if (!me || me->AreaCode() != 10 || !FreeRoam() || GetPad(0)->DisablePlayerControls ||
                    Ref<int32_t>(kExitEnterState) != 0)
                    return false;
                insideSince = GetTickCount();
                return true;
            });
            // OpenLockedHouse looks after three seconds of free roam inside, then every three
            Wait("left-alone", "the entrances stay as they are for 7 s", 9000, [this] {
                if (!Expect(Untouched(), "an entrance of the house was linked, opened or shut")) return false;
                return GetTickCount() - insideSince >= 7000;
            });
            Wait("walk-out", "CJ walks through the unlinked way out to Verdant Meadows", 20000, [this] {
                auto* me = FindPlayerPed(0);
                if (!me) return false;
                areaSeen = me->AreaCode();
                if (!walking) {
                    walking = true;
                    CVector to = Middle(out.at);
                    script::Cmd(script::OP_TASK_GO_STRAIGHT_TO_COORD).I(fixture.player).F(to.x).F(to.y).F(to.z).I(4).I(15000).Run();
                    Record("walking");
                }
                if (areaSeen != 0 || Ref<int32_t>(kExitEnterState) != 0) return false;
                script::Cmd(script::OP_CLEAR_CHAR_TASKS_IMMEDIATELY).I(fixture.player).Run();
                return true;
            });
        }
    }

    void Reset() override {
        for (const Saved* s : {&out, &in})
            if (s->at) Flags(s->at) = s->flags, Link(s->at) = s->link;
    }

    void Details(std::ostream& out_) const override {
        out_ << ",\"way_out_flags\":" << (out.at ? Flags(out.at) : -1) << ",\"door_flags\":" << (in.at ? Flags(in.at) : -1)
             << ",\"way_out_linked\":" << int(out.at && Link(out.at)) << ",\"door_linked\":" << int(in.at && Link(in.at))
             << ",\"area\":" << areaSeen;
    }
};
static Registration<VerdantMeadowsHouse> verdantMeadowsHouse(__FILE__);
}  // namespace coop::test
