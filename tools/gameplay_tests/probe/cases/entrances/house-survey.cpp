// For each house, CJ is put inside the way a teleport, a script or a co-op /tp puts him (not through the door), the repair
// of features/entrances gets 7 s, then CJ walks into the house's way out. Details() lists per house: the way out's link
// and flags before and after, whether the outside door exists, the marker by the game's rule (CEntryExitManager::Update
// 0x440E12) and where CJ ended up. The houses whose door the clean save has, and the Verdant Meadows house (its door shut
// there: not bought), must let CJ out; the others are listed only (their doors come with the story, as in a plain game).
#include <windows.h>

#include <cmath>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

#include "../../Scenario.h"
#include "shared/game/Script.h"

namespace coop::test {
namespace {
using namespace game;

constexpr uintptr_t kEnexPool = 0x96A7D8;
constexpr uintptr_t kExitEnterState = 0x96A7CC;
constexpr uint16_t kEnableAccess = 0x4000, kLinkedPair = 0x4;

CPoolHeader* Pool() { return Ref<CPoolHeader*>(kEnexPool); }
uintptr_t Entry(int i) { return (uintptr_t)Pool()->objects + (uintptr_t)i * 0x3C; }
bool Used(int i) { return Pool()->byteMap[i] >= 0; }
uint16_t& Flags(uintptr_t e) { return Ref<uint16_t>(e + 0x30); }
uintptr_t& Link(uintptr_t e) { return Ref<uintptr_t>(e + 0x38); }
int8_t Area(uintptr_t e) { return Ref<int8_t>(e + 0x32); }
CVector Middle(uintptr_t e) {
    const float* r = &Ref<float>(e + 0x08);
    return {(r[0] + r[2]) * 0.5f, (r[1] + r[3]) * 0.5f, Ref<float>(e + 0x18)};
}
CVector ExitPos(uintptr_t e) { return Ref<CVector>(e + 0x20); }
int Index(uintptr_t e) { return e ? (int)((e - (uintptr_t)Pool()->objects) / 0x3C) : -1; }
bool Marker(uintptr_t e, int currArea) {  // CEntryExitManager::Update, 0x440E12
    if (!(Flags(e) & kEnableAccess)) return false;
    return Link(e) ? Area(e) == currArea : Area(e) != currArea;
}

struct House {
    const char* name;
    bool mustLeave = false;
    bool deshous = false;  // both entrances carry CREATE_LINKED_PAIR: start where the save had CJ, leave by the area-0 one
};
constexpr House kHouses[] = {
    {"ABATOIR", true}, {"GF1"},           {"SWEETS"},  {"RYDERS"},       {"CARLS", true},
    {"FDPIZA"},        {"MADDOGS", true}, {"SVLABIG"}, {"BURHOUS", true}, {"DESHOUS", true, true},
};

struct Result {
    std::string name;
    int way = -1, area = 0, doors = 0;
    unsigned flagsBefore = 0, flagsAfter = 0;
    int linkBefore = -2, linkAfter = -2;
    bool markerBefore = false, markerAfter = false, transition = false, inside = false;
    int endArea = -1;
    float endZ = 0;
};

}  // namespace

struct HouseSurvey final : Scenario {
    std::vector<Result> results;
    struct Saved {
        uintptr_t e;
        uint16_t flags;
        uintptr_t link;
    };
    std::vector<Saved> saved;
    uintptr_t way = 0;
    uint32_t since = 0;
    bool walking = false;

    // the way out of the house: the entrance of that name inside its interior that the game links to its door
    uintptr_t FindWayOut(const House& h, int& doors) {
        uintptr_t best = 0;
        doors = 0;
        for (int i = 0; i < Pool()->size; ++i) {
            if (!Used(i) || _strnicmp((const char*)Entry(i), h.name, 8)) continue;
            uintptr_t e = Entry(i);
            if (h.deshous) {
                if (Area(e) == 0 && std::fabs(Middle(e).x - 422.2f) < 3 && std::fabs(Middle(e).y - 2536.5f) < 3) best = e;
                if (Area(e) == 10) ++doors;
                continue;
            }
            if (Flags(e) & kLinkedPair) {
                if (Area(e) == 0) ++doors;
            } else if (Area(e) != 0 && !best) {
                best = e;
            }
        }
        return best;
    }

    void Keep(uintptr_t e) {
        for (auto& s : saved)
            if (s.e == e) return;
        saved.push_back({e, Flags(e), Link(e)});
    }

    void Plan() override {
        fixture.QuietStreet();
        for (const House& h : kHouses) {
            Setup("enter", "CJ put inside the house without its door", 15000, [this, h] {
                if (!walking && !way) {
                    Result r;
                    r.name = h.name;
                    way = FindWayOut(h, r.doors);
                    if (!way) {
                        results.push_back(r);
                        return true;  // not in this game: listed with way -1
                    }
                    Keep(way);
                    r.way = Index(way);
                    r.area = h.deshous ? 10 : Area(way);
                    results.push_back(r);
                    CVector to = h.deshous ? CVector{418.1f, 2536.8f, 10.0f} : ExitPos(way);
                    fixture.Teleport({to.x, to.y, to.z + 1.0f}, r.area);
                }
                if (!way) return true;
                Result& r = results.back();
                auto* me = FindPlayerPed(0);
                if (!me || me->AreaCode() != r.area || !FreeRoam() || Ref<int32_t>(kExitEnterState) != 0) return false;
                r.flagsBefore = Flags(way);
                r.linkBefore = Index(Link(way));
                r.markerBefore = Marker(way, r.area);
                since = GetTickCount();
                return true;
            });
            Wait("repair", "the repair has run (7 s inside)", 10000, [this] {
                if (!way) return true;
                if (GetTickCount() - since < 7000) return false;
                Result& r = results.back();
                r.flagsAfter = Flags(way);
                r.linkAfter = Index(Link(way));
                r.markerAfter = Marker(way, r.area);
                if (Link(way)) Keep(Link(way));
                CVector to = Middle(way);
                script::Cmd(script::OP_TASK_GO_STRAIGHT_TO_COORD).I(fixture.player).F(to.x).F(to.y).F(to.z).I(4).I(10000).Run();
                walking = true;
                since = GetTickCount();
                return true;
            });
            Wait("leave", "CJ walked into the way out (up to 12 s)", 16000, [this, h] {
                if (!way) return true;
                Result& r = results.back();
                if (Ref<int32_t>(kExitEnterState) != 0) r.transition = true;
                auto* me = FindPlayerPed(0);
                bool settled = r.transition && Ref<int32_t>(kExitEnterState) == 0 && GetTickCount() - since > 3000;
                if (!settled && GetTickCount() - since < 12000) return false;
                r.endArea = me ? me->AreaCode() : -1;
                r.endZ = me ? me->GetPosition().z : 0;
                r.inside = r.endArea == r.area;
                if (h.mustLeave && !Expect(!r.inside && r.endArea == 0, h.name)) return false;
                script::Cmd(script::OP_CLEAR_CHAR_TASKS_IMMEDIATELY).I(fixture.player).Run();
                for (auto it = saved.rbegin(); it != saved.rend(); ++it) Flags(it->e) = it->flags, Link(it->e) = it->link;
                saved.clear();
                way = 0;
                walking = false;
                return true;
            });
        }
    }

    void Reset() override {
        for (auto it = saved.rbegin(); it != saved.rend(); ++it) Flags(it->e) = it->flags, Link(it->e) = it->link;
    }

    void Details(std::ostream& out) const override {
        out << ",\"houses\":[";
        for (size_t i = 0; i < results.size(); ++i) {
            const Result& r = results[i];
            out << (i ? "," : "") << "{\"name\":\"" << r.name << "\",\"way\":" << r.way << ",\"area\":" << r.area
                << ",\"doors\":" << r.doors << ",\"flags_before\":" << r.flagsBefore << ",\"flags_after\":" << r.flagsAfter
                << ",\"link_before\":" << r.linkBefore << ",\"link_after\":" << r.linkAfter
                << ",\"marker_before\":" << int(r.markerBefore) << ",\"marker_after\":" << int(r.markerAfter)
                << ",\"transition\":" << int(r.transition) << ",\"end_area\":" << r.endArea << ",\"end_z\":" << r.endZ
                << ",\"still_inside\":" << int(r.inside) << "}";
        }
        out << "]";
    }
};
static Registration<HouseSurvey> houseSurvey(__FILE__);
}  // namespace coop::test
