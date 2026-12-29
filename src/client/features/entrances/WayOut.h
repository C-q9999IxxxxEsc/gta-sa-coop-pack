#pragma once
// Which entrances to open or link when our player's interior seems to have no way out (Entrances.cpp,
// OpenLockedHouse). Pure logic over a copy of the CEntryExit pool, so a native test can check it
// (modpack/tests/test_entrances.cpp).
//
// The game's rules (gta_sa.exe 1.0 US, checked against gta-reversed):
// - CEntryExitManager::LinkEntryExit (0x43F050): an entrance with CREATE_LINKED_PAIR links to the first one of its name
//   without it, and that one links back if it has no link yet. A house's door gets the flag, its way out does not.
// - CEntryExit::TransitionStarted: a linked entrance takes the player to its link's exit position, into its link's
//   area; an unlinked one to its own exit position, into its own area. So m_nArea is where a linked entrance stands,
//   but where an unlinked one leads.
// - CEntryExitManager::Update (0x440E12): the marker shows on an open entrance that is linked and stands in the
//   current area, or unlinked and leads out of it.
#include <cstdint>
#include <vector>

namespace coop::entrances {

constexpr uint16_t kEnableAccess = 0x4000;  // CEntryExit flag ENABLE_ACCESS
constexpr uint16_t kLinkedPair = 0x0004;    // CEntryExit flag CREATE_LINKED_PAIR

struct Door {
    bool used = false;          // the pool's slot holds an entrance
    char name[8] = {};          // m_szName, not NUL-terminated at 8 characters
    int8_t area = 0;            // m_nArea
    float x = 0, y = 0, z = 0;  // the centre of m_recEntrance, at m_fEntranceZ
    uint16_t flags = 0;
    int link = -1;              // the slot m_pLink points at, -1 for none
};

struct Repair {
    int index;              // the entrance of our interior to open
    int linkTo = -1;        // the door to link it to, -1 to keep its link
    bool backLink = false;  // the door had no link of its own either: it gets this one
};

// Nothing when an open entrance near the player has its marker and leads out to the world. Both entrances of the
// Verdant Meadows house (DESHOUS) carry CREATE_LINKED_PAIR, so the game never links them and each leads on its own:
// they are never linked here either.
std::vector<Repair> PlanWayOut(const std::vector<Door>& doors, int8_t area, float px, float py, float pz);

}  // namespace coop::entrances
