#pragma once
// RDR2-style pedestrian targeting, robbery, and talk interaction system.
#include <cstdint>
#include <string>
#include <vector>

#include "config.h"

namespace pedrob {

enum class PedDisposition : uint8_t {
    Idle = 0,
    Friendly,
    Agitated,
    HeldUp,
    Robbed,
    Empty,
    Hostile,
    Fleeing,
};

enum class ActionKind : uint8_t {
    Rob = 0,
    Talk,
    Greet,
    Antagonize,
    Defuse,
    AskRide,
};

struct HudAction {
    ActionKind kind = ActionKind::Greet;
    int vk = 0;
    std::string keyLabel;
    std::string label;
    bool enabled = true;
    bool danger = false;
    bool justPressed = false;
};

struct HudModel {
    bool visible = false;
    float alpha = 0.0f;           // 0..1 smooth fade
    bool armedMode = false;       // changes accent bar (crimson vs warm gold)
    std::string targetTitle;      // e.g. "STRANGER", "DRUG DEALER", "BALLAS"
    std::string statusBadge;      // e.g. "HANDS UP", "ROBBED", "AGITATED"
    uint32_t statusColor = 0;     // 0xRRGGBB
    std::vector<HudAction> actions;

    // Transient feedback toast displayed above the prompt panel.
    std::string feedbackText;
    uint32_t feedbackColor = 0xF2EEE4;
    float feedbackAlpha = 0.0f;

    // Bottom-center GTA-style conversation subtitle (CJ line -> NPC reply).
    std::string subtitleSpeaker;  // e.g. "CJ", "Stranger", "Paramedic"
    std::string subtitleText;
    uint32_t subtitleSpeakerColor = 0xE8C266;
    float subtitleAlpha = 0.0f;
};

struct PedProfile {
    const char* title;
    int complyGunPct;     // chance to surrender when held up with a firearm
    int complyMeleePct;   // chance to surrender when threatened with melee
    int resistPct;        // of non-complying peds, percent that fight instead of flee
    int minCash;
    int maxCash;
    bool isCop;
};

// Pure helper: maps GTA SA ePedType to its RDR2-style profile and cash/compliance tuning.
PedProfile ProfileForPedType(int32_t pedType);

// Pure helper: returns true for gang ped types (PED_TYPE_GANG1..PED_TYPE_GANG10).
bool IsGangPedType(int32_t pedType);

// Pure helper: returns true if the ped belongs to CJ's own gang (Grove Street, or Aztecas after Lowrider mission).
bool IsAlliedGangType(int32_t pedType, bool lowriderCompleted);

// Pure helper: returns the archetype-specific contextual Talk prompt label for a non-gang ped.
const char* TalkOptionLabel(int32_t pedType, PedDisposition state, bool alreadyAsked, bool targetInVehicle = false);

// Pure helper: scans main.scm ScriptSpace bytecode for $flag_sweet_mission_counter (before PRINT_BIG 'SWEET_6').
// Returns the byte offset in ScriptSpace, or -1 if not found.
int32_t FindSweetMissionCounterOffset(const uint8_t* scriptSpace, size_t size);

// Pure helper: classifies weapon ID into 0 = unarmed/harmless, 1 = melee threat, 2 = firearm.
int ClassifyWeapon(int32_t weaponType);

// Pure helper: computes aim-cone score for target selection (lower is better; <0 means outside cone/range).
float ScoreTargetCandidate(float camToPedDist, float playerToPedDist, float maxRange, float forwardDot);

// Pure helper: returns true if vehicle speed allows talking to nearby pedestrians.
bool CanTalkFromVehicle(float speedMetersPerSec, float maxSpeedMps);

// Pure helper: returns true if a seated ped is a driver moving slowly enough to talk to.
bool CanTalkToDriver(bool targetInVehicle, bool isDriver, float targetVehSpeedMps, float maxSpeedMps);

// Pure helper: returns true if CJ can ask this driver for a ride.
bool CanOfferRide(bool playerInVehicle, bool targetInVehicle, bool hasFreeSeat, PedDisposition state);

// Pure helper: 2D distance (meters) between car and map waypoint, and arrival threshold check.
float RideDistance2D(float ax, float ay, float bx, float by);
bool HasArrivedAtWaypoint(float dist2D, float thresholdMeters = 18.0f);

// Pure helper: scores a nearby ped/driver for in-car talking (lower is better; <0 means out of range).
float ScoreInCarCandidate(float playerToPedDist, float maxRange, float forwardDot);

// Initializes the interaction subsystem with the loaded configuration.
void InitInteraction(const Config& cfg);

// Updates configuration live without resetting active tracked ped state.
void ReloadInteractionConfig(const Config& cfg);

// Clears all runtime state (used on dev hot-reload unload).
void ShutdownInteraction();

// Called once per game tick from Idle -> CGame::Process.
void TickInteraction();

// Returns the current frame's HUD snapshot for rendering.
const HudModel& GetHudModel();

}  // namespace pedrob
