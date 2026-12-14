#pragma once
#include "shared/game/Game.h"

namespace coop::pedtasks {

// CPedScriptedTaskRecord::ms_scriptedTasks (1.0 US, 0x6085E0).
struct Record {
    int opcode;
    void* event;
    void* task;
    game::CPed* ped;
    int status;
};
static_assert(sizeof(Record) == 20);
inline auto& records = game::Ref<Record[128]>(0xC0B1E8);

inline bool TaskPending(game::CPed* ped) {
    for (auto& r : records)
        if (r.ped == ped && r.event) return true;
    return false;
}

// CTaskManager::FindActiveTaskByType: active primary chain and secondary tasks.
inline void* FindTask(game::CPed* ped, int type) {
    void* intel = ped->Intelligence();
    return intel ? game::CallMethod<0x681740, void*>((uint8_t*)intel + 4, type) : nullptr;
}

}  // namespace coop::pedtasks
