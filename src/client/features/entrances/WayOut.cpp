#include "features/entrances/WayOut.h"

#include <cmath>

namespace coop::entrances {

namespace {
bool SameName(const Door& a, const Door& b) {
    for (int i = 0; i < 8; ++i) {
        char x = a.name[i], y = b.name[i];
        if (x >= 'a' && x <= 'z') x = (char)(x - 'a' + 'A');
        if (y >= 'a' && y <= 'z') y = (char)(y - 'a' + 'A');
        if (x != y) return false;
        if (!x) return true;
    }
    return true;
}

bool Linked(const std::vector<Door>& doors, const Door& d) {
    return d.link >= 0 && d.link < (int)doors.size() && doors[d.link].used;
}

// the area walking into it takes the player to (CEntryExit::TransitionStarted)
int8_t Leads(const std::vector<Door>& doors, const Door& d) { return Linked(doors, d) ? doors[d.link].area : d.area; }

// whether the game draws its marker in this area (CEntryExitManager::Update)
bool Marker(const std::vector<Door>& doors, const Door& d, int8_t area) {
    return (d.flags & kEnableAccess) && (Linked(doors, d) ? d.area == area : d.area != area);
}
}  // namespace

std::vector<Repair> PlanWayOut(const std::vector<Door>& doors, int8_t area, float px, float py, float pz) {
    std::vector<Repair> out;
    if (area == 0) return out;
    // another house of this interior's number lies farther, an interior high over the street it shares x and y with
    auto near = [&](const Door& d) {
        return std::fabs(d.x - px) <= 60.0f && std::fabs(d.y - py) <= 60.0f && std::fabs(d.z - pz) <= 30.0f;
    };
    for (const Door& d : doors)
        if (d.used && near(d) && Marker(doors, d, area) && Leads(doors, d) == 0) return out;  // a way out
    for (int i = 0; i < (int)doors.size(); ++i) {
        const Door& d = doors[i];
        if (!d.used || d.area != area || !near(d)) continue;
        bool linked = Linked(doors, d);
        if (linked && (d.flags & kEnableAccess)) continue;  // open, and it leads elsewhere (a wardrobe's CHANGER)
        // the door the game links it to: only a way out without CREATE_LINKED_PAIR has one (LinkEntryExit)
        int door = -1, count = 0;
        if (!linked && !(d.flags & kLinkedPair) && d.name[0])
            for (int k = 0; k < (int)doors.size(); ++k)
                if (doors[k].used && k != i && doors[k].area == 0 && (doors[k].flags & kLinkedPair) &&
                    SameName(d, doors[k]))
                    door = k, ++count;
        bool relink = count == 1;
        if (!linked && !relink) continue;  // nothing to link it to: opening it would lead back inside
        Repair r{i};
        if (relink) r.linkTo = door, r.backLink = !Linked(doors, doors[door]);
        out.push_back(r);
    }
    return out;
}

}  // namespace coop::entrances
