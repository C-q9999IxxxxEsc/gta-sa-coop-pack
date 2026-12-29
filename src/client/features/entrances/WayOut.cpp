#include "features/entrances/WayOut.h"

#include <cmath>
#include <cstring>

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
}  // namespace

std::vector<Repair> PlanWayOut(const std::vector<Door>& doors, int8_t area, float px, float py) {
    std::vector<Repair> out;
    if (area == 0) return out;
    std::vector<int> closed;
    for (int i = 0; i < (int)doors.size(); ++i) {
        const Door& d = doors[i];
        if (!d.used || d.area != area) continue;
        if (std::fabs(d.x - px) > 60.0f || std::fabs(d.y - py) > 60.0f) continue;  // another house of this interior's number
        // An open one is a way out, linked or not. Linking the Verdant Meadows house's open way out to its door took the
        // marker and the exit away (29.12, pack merge of 0.3.6.1).
        if (d.flags & kEnableAccess) return out;
        closed.push_back(i);
    }
    for (int i : closed) {
        int door = -1, count = 0;
        for (int k = 0; k < (int)doors.size(); ++k)
            if (doors[k].used && k != i && doors[k].area == 0 && SameName(doors[i], doors[k])) door = k, ++count;
        bool relink = doors[i].link < 0 && count == 1 && doors[i].name[0];
        if (doors[i].link < 0 && !relink) continue;
        Repair r{i};
        if (relink) r.linkTo = door, r.backLink = doors[door].link < 0;
        out.push_back(r);
    }
    return out;
}

}  // namespace coop::entrances
