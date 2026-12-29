// The "house with no way out" repair of features/entrances (WayOut.cpp), by the game's rules for markers, links and
// transitions (see WayOut.h). The Verdant Meadows fixture is slot 2 of 29.12: entrance 186 (DESHOUS) stands in the room
// beside CJ and leads outside, 190 stands at the door upstairs and leads in; both carry CREATE_LINKED_PAIR, so the game
// never links them. Upstream 0.3.6.1 linked them and CJ could not leave.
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

Door Make(const char* name, int8_t area, float x, float y, float z, uint16_t flags, int link = -1) {
    Door d;
    d.used = true;
    std::strncpy(d.name, name, 8);
    d.area = area;
    d.x = x;
    d.y = y;
    d.z = z;
    d.flags = flags;
    d.link = link;
    return d;
}

constexpr uint16_t kOpen = kEnableAccess, kPair = kLinkedPair;

// The pool as the log of 29.12 showed it, with another DESHOUS far away and a shop elsewhere.
std::vector<Door> VerdantMeadows(uint16_t doorFlags = kOpen | kPair, uint16_t wayOutFlags = kOpen | kPair) {
    std::vector<Door> pool(200);
    pool[3] = Make("BARBERS", 0, 2070.0f, -1793.0f, 13.5f, kOpen | kPair);
    pool[40] = Make("DESHOUS", 10, -2000.0f, 900.0f, 30.0f, kPair);
    pool[186] = Make("DESHOUS", 0, 422.2f, 2536.5f, 10.0f, wayOutFlags);  // in the room, leads outside
    pool[190] = Make("DESHOUS", 10, 424.0f, 2536.5f, 16.2f, doorFlags);   // at the door upstairs, leads in
    return pool;
}
constexpr float kInX = 418.1f, kInY = 2536.8f, kInZ = 10.0f;

// Sweet's house: the door (CREATE_LINKED_PAIR) on the street, the way out in interior 1 high over it.
std::vector<Door> Sweets(uint16_t wayOutFlags, int wayOutLink, int doors = 1, int doorLink = -1) {
    std::vector<Door> pool(300);
    pool[225] = Make("SWEETS", 1, 2524.0f, -1679.5f, 1015.5f, wayOutFlags, wayOutLink);
    if (doors >= 1) pool[31] = Make("SWEETS", 0, 2522.0f, -1679.0f, 15.5f, kOpen | kPair, doorLink);
    if (doors >= 2) pool[32] = Make("SWEETS", 0, 2530.0f, -1679.0f, 15.5f, kOpen | kPair);
    return pool;
}
constexpr float kSwX = 2526.0f, kSwY = -1679.0f, kSwZ = 1015.0f;

void BoughtHouseLeftAlone() {
    Check(PlanWayOut(VerdantMeadows(), 10, kInX, kInY, kInZ).empty(), "both open and unlinked: the way out works as it is");
}

void UnboughtHouseLeftAlone() {
    Check(PlanWayOut(VerdantMeadows(kPair), 10, kInX, kInY, kInZ).empty(), "door shut until bought: the way out still works");
}

void VerdantMeadowsNeverLinked() {
    for (uint16_t door : {uint16_t(kPair), uint16_t(kOpen | kPair)})
        for (uint16_t way : {uint16_t(kPair), uint16_t(kOpen | kPair)})
            for (const Repair& r : PlanWayOut(VerdantMeadows(door, way), 10, kInX, kInY, kInZ))
                Check(r.linkTo < 0, "the halves of the Verdant Meadows house are never linked");
}

void LinkedHouseLeftAlone() {
    auto pool = Sweets(kOpen, 31, 1, 225);
    Check(PlanWayOut(pool, 1, kSwX, kSwY, kSwZ).empty(), "a linked, open way out needs nothing");
}

void UnlinkedWayOutGetsItsDoor() {
    auto plan = PlanWayOut(Sweets(kOpen, -1), 1, kSwX, kSwY, kSwZ);
    Check(plan.size() == 1 && plan[0].index == 225, "the unlinked way out (no marker, leads back in) is repaired");
    Check(plan[0].linkTo == 31 && plan[0].backLink, "it gets the one door of its name, both ways, as LinkEntryExit does");
}

void ShutLinkedWayOutOnlyOpened() {
    auto plan = PlanWayOut(Sweets(0, 31, 1, 225), 1, kSwX, kSwY, kSwZ);
    Check(plan.size() == 1 && plan[0].index == 225 && plan[0].linkTo < 0, "a shut, linked way out is opened, not relinked");
}

void NoDoorNoGuess() {
    Check(PlanWayOut(Sweets(kOpen, -1, 0), 1, kSwX, kSwY, kSwZ).empty(), "no door to link to: nothing");
    Check(PlanWayOut(Sweets(kOpen, -1, 2), 1, kSwX, kSwY, kSwZ).empty(), "two doors of that name: no guess");
}

void StreetBelowIsNotAWayOut() {
    auto pool = Sweets(0, 31, 1, 225);
    pool[50] = Make("", 0, 2525.0f, -1680.0f, 15.0f, kOpen);  // an unlinked jump on the street under the interior
    auto plan = PlanWayOut(pool, 1, kSwX, kSwY, kSwZ);
    Check(plan.size() == 1 && plan[0].index == 225, "an entrance 1000 m below is no way out of the interior");
}

void WardrobeIsNotAWayOut() {
    auto pool = Sweets(0, 31, 1, 225);
    pool[60] = Make("CHANGER", 1, 2520.0f, -1690.0f, 1017.0f, kOpen | kPair, 61);  // leads to the wardrobe room
    pool[61] = Make("CHANGER", 14, 255.0f, -42.0f, 1001.0f, kOpen);
    auto plan = PlanWayOut(pool, 1, kSwX, kSwY, kSwZ);
    Check(plan.size() == 1 && plan[0].index == 225, "a wardrobe does not lead out: the shut way out is still opened");
}

void OutdoorsDoesNothing() {
    Check(PlanWayOut(VerdantMeadows(kPair, kPair), 0, 422.0f, 2540.0f, 16.0f).empty(), "nothing outdoors");
}

// Whatever the two halves' flags and where in the room CJ stands, the Verdant Meadows house is never linked, and with its
// way out open nothing is touched at all.
void VerdantMeadowsAnyState(Property& p) {
    int doorOpen = p.Input("door-open", p.Pick(0, 1));
    int wayOpen = p.Input("way-out-open", p.Pick(0, 1));
    int dx = p.Input("player-dx", p.Pick(-8, 8));
    int dy = p.Input("player-dy", p.Pick(-8, 8));
    auto pool = VerdantMeadows(uint16_t(kPair | (doorOpen ? kOpen : 0)), uint16_t(kPair | (wayOpen ? kOpen : 0)));
    auto plan = PlanWayOut(pool, 10, kInX + dx, kInY + dy, kInZ);
    int linked = 0;
    for (const Repair& r : plan) linked += r.linkTo >= 0;
    p.Check("never-links-verdant-meadows", 0, linked);
    if (wayOpen) p.Check("way-out-open-means-no-repair", 0, (int)plan.size());
}

// An interior with one open way out, linked (stands here, its door outside) or unlinked (leads outside on its own), and
// other entrances of it shut or unlinked: nothing is repaired, whatever they are.
void OpenWayOutMeansNoRepair(Property& p) {
    int linked = p.Input("way-out-linked", p.Pick(0, 1));
    int others = p.Input("other-exits", p.Pick(1, 3));
    std::vector<Door> pool(100);
    if (linked) {
        pool[10] = Make("HOUSE", 0, 1000.0f, 1000.0f, 15.0f, kOpen | kPair, 11);
        pool[11] = Make("HOUSE", 4, 1002.0f, 1000.0f, 1015.0f, kOpen, 10);
    } else {
        pool[11] = Make("ROOM", 0, 1002.0f, 1000.0f, 1015.0f, uint16_t(kOpen | (p.Pick(0, 1) ? kPair : 0)));
    }
    for (int k = 0; k < others; ++k) {
        int shut = p.Input("other-shut", p.Pick(0, 1));
        int withDoor = p.Input("other-door", p.Pick(0, 1));
        char name[8] = "SIDE0";
        name[4] = char('0' + k);
        pool[20 + k] = Make(name, 4, 1005.0f + k, 1003.0f, 1015.0f, shut ? 0 : kOpen, shut && withDoor ? 30 + k : -1);
        if (withDoor) pool[30 + k] = Make(name, 0, 1005.0f + k, 1003.0f, 15.0f, kOpen | kPair, shut ? 20 + k : -1);
    }
    int dx = p.Input("player-dx", p.Pick(-20, 20));
    p.Check("no-repair-with-a-way-out", 0, (int)PlanWayOut(pool, 4, 1003.0f + dx, 1001.0f, 1015.0f).size());
}

}  // namespace

int main(int argc, char** argv) {
    NativeCases run(argc, argv);
    if (run("bought-house-left-alone")) BoughtHouseLeftAlone();
    if (run("unbought-house-left-alone")) UnboughtHouseLeftAlone();
    if (run("verdant-meadows-never-linked")) VerdantMeadowsNeverLinked();
    if (run("linked-house-left-alone")) LinkedHouseLeftAlone();
    if (run("unlinked-way-out-gets-its-door")) UnlinkedWayOutGetsItsDoor();
    if (run("shut-linked-way-out-only-opened")) ShutLinkedWayOutOnlyOpened();
    if (run("no-door-no-guess")) NoDoorNoGuess();
    if (run("street-below-is-not-a-way-out")) StreetBelowIsNotAWayOut();
    if (run("wardrobe-is-not-a-way-out")) WardrobeIsNotAWayOut();
    if (run("outdoors-does-nothing")) OutdoorsDoesNothing();
    run.Generate("property-verdant-meadows-any-state", VerdantMeadowsAnyState);
    run.Generate("property-open-way-out-means-no-repair", OpenWayOutMeansNoRepair);
    return run.Result();
}
