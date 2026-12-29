// The "house with no way out" repair of features/entrances (WayOut.cpp). The fixture is the Verdant Meadows house of
// slot 2 on 29.12: entrances 186 and 190 (DESHOUS) open (flags 4004) and unlinked, CJ inside interior 10. Upstream
// 0.3.6.1 linked the way out to the door and took away its marker and the exit.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "NativeCases.h"
#include "features/entrances/WayOut.h"

using namespace coop::entrances;

namespace {

void Check(bool cond, const char* what) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        std::exit(1);
    }
}

Door Make(const char* name, int8_t area, float x, float y, uint16_t flags, int link = -1) {
    Door d;
    d.used = true;
    std::strncpy(d.name, name, 8);
    d.area = area;
    d.x = x;
    d.y = y;
    d.flags = flags;
    d.link = link;
    return d;
}

// The pool as the log of 29.12 showed it: 186 the door (area 0), 190 the way out (area 10), others far away.
std::vector<Door> VerdantMeadows(uint16_t wayOutFlags = 0x4004, int wayOutLink = -1, int doorLink = -1) {
    std::vector<Door> pool(200);
    pool[3] = Make("BARBERS", 0, 2070.0f, -1793.0f, 0x4004);
    pool[40] = Make("DESHOUS", 10, -2000.0f, 900.0f, 0x0004);  // another house of interior 10, far off
    pool[186] = Make("DESHOUS", 0, 422.2f, 2536.5f, 0x4004, doorLink);
    pool[190] = Make("DESHOUS", 10, 424.0f, 2536.5f, wayOutFlags, wayOutLink);
    return pool;
}

constexpr float kInsideX = 418.1f, kInsideY = 2536.8f;

void OpenUnlinkedHouseIsLeftAlone() {
    auto plan = PlanWayOut(VerdantMeadows(), 10, kInsideX, kInsideY);
    Check(plan.empty(), "an open, unlinked way out must not be linked or touched");
}

void OpenLinkedHouseIsLeftAlone() {
    auto plan = PlanWayOut(VerdantMeadows(0x4004, 186, 190), 10, kInsideX, kInsideY);
    Check(plan.empty(), "an open, linked way out needs nothing");
}

void ShutUnlinkedWayOutGetsItsDoor() {
    auto plan = PlanWayOut(VerdantMeadows(0x0004), 10, kInsideX, kInsideY);
    Check(plan.size() == 1 && plan[0].index == 190, "the shut way out is opened");
    Check(plan[0].linkTo == 186 && plan[0].backLink, "and linked to the one door of its name, both ways");
}

void ShutLinkedWayOutIsOnlyOpened() {
    auto plan = PlanWayOut(VerdantMeadows(0x0004, 186, 190), 10, kInsideX, kInsideY);
    Check(plan.size() == 1 && plan[0].index == 190 && plan[0].linkTo < 0, "a linked shut way out is opened, not relinked");
}

void OutdoorsDoesNothing() {
    Check(PlanWayOut(VerdantMeadows(0x0004), 0, 422.0f, 2540.0f).empty(), "nothing outdoors");
}

void AmbiguousDoorIsNotGuessed() {
    auto pool = VerdantMeadows(0x0004);
    pool[187] = Make("DESHOUS", 0, 430.0f, 2540.0f, 0x4004);  // two doors of that name: no guess
    Check(PlanWayOut(pool, 10, kInsideX, kInsideY).empty(), "no relink when the door is ambiguous");
}

// Any open entrance of the player's interior near them means no repair, whatever the links, the other entrances' flags
// and where in the house the player stands.
void OpenEntranceIsAWayOut(Property& p) {
    int wayOutLinked = p.Input("way-out-linked", p.Pick(0, 1));
    int doorLinked = p.Input("door-linked", p.Pick(0, 1));
    int doorOpen = p.Input("door-open", p.Pick(0, 1));
    int dx = p.Input("player-dx", p.Pick(-50, 50));
    int dy = p.Input("player-dy", p.Pick(-50, 50));
    int extra = p.Input("shut-extra-inside", p.Pick(0, 1));
    auto pool = VerdantMeadows(0x4004, wayOutLinked ? 186 : -1, doorLinked ? 190 : -1);
    pool[186].flags = doorOpen ? 0x4004 : 0x0004;
    if (extra) pool[191] = Make("DESHOUS", 10, 425.0f, 2530.0f, 0x0004);  // a shut second way out beside it
    auto plan = PlanWayOut(pool, 10, 424.0f + dx, 2536.5f + dy);
    p.Check("no-repair-with-open-entrance", 0, (int)plan.size());
}

}  // namespace

int main(int argc, char** argv) {
    NativeCases run(argc, argv);
    if (run("open-unlinked-house-left-alone")) OpenUnlinkedHouseIsLeftAlone();
    if (run("open-linked-house-left-alone")) OpenLinkedHouseIsLeftAlone();
    if (run("shut-unlinked-way-out-gets-its-door")) ShutUnlinkedWayOutGetsItsDoor();
    if (run("shut-linked-way-out-only-opened")) ShutLinkedWayOutIsOnlyOpened();
    if (run("outdoors-does-nothing")) OutdoorsDoesNothing();
    if (run("ambiguous-door-not-guessed")) AmbiguousDoorIsNotGuessed();
    run.Generate("property-open-entrance-is-a-way-out", OpenEntranceIsAWayOut);
    return run.Result();
}
