#pragma once
// Which entrances to open or link when our player's interior seems to have no way out (Entrances.cpp,
// OpenLockedHouse). Pure logic over a copy of the CEntryExit pool, so a native test can check it
// (modpack/tests/test_entrances.cpp).
#include <cstdint>
#include <vector>

namespace coop::entrances {

constexpr uint16_t kEnableAccess = 0x4000;  // CEntryExit flag ENABLE_ACCESS

struct Door {
    bool used = false;   // the pool's slot holds an entrance
    char name[8] = {};   // m_szName, not NUL-terminated at 8 characters
    int8_t area = 0;     // m_nArea: the interior the entrance stands in
    float x = 0, y = 0;  // the centre of m_recEntrance
    uint16_t flags = 0;
    int link = -1;       // the slot m_pLink points at, -1 for none
};

struct Repair {
    int index;           // the shut entrance to open
    int linkTo = -1;     // the outside door to link it to, -1 to keep its link
    bool backLink = false;  // the door had no link of its own either: it gets this one
};

// Nothing when the interior has a way out: any entrance of it near the player is open. In a normal save
// both entrances of the Verdant Meadows house (DESHOUS) are open and unlinked, and CJ walks out of it.
std::vector<Repair> PlanWayOut(const std::vector<Door>& doors, int8_t area, float px, float py);

}  // namespace coop::entrances
