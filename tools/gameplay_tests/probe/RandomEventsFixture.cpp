#include "RandomEventsFixture.h"

#include <windows.h>
#include <tlhelp32.h>

namespace coop::test {

using namespace game;

bool RandomEventsFixture::Bind() {
    if (api) return true;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (snap == INVALID_HANDLE_VALUE) return false;
    MODULEENTRY32W entry{sizeof(entry)};
    for (BOOL ok = Module32FirstW(snap, &entry); ok && !api; ok = Module32NextW(snap, &entry)) {
        auto get = reinterpret_cast<revents::GetTestApi>(GetProcAddress(entry.hModule, "RandomEventsGetTestApiV1"));
        if (get) api = get(sizeof(revents::RandomEventsTestApi), revents::kTestApiVersion);
    }
    CloseHandle(snap);
    return api != nullptr;
}

bool RandomEventsFixture::Force(int type, int variant, CVector at) {
    if (!Bind()) return false;
    if (auto* info = PlayerInfo(0)) moneyBefore = info->money;
    return api->force(type, variant, 1, at.x, at.y, at.z) == 1;
}

void RandomEventsFixture::Press(bool accept, bool decline, bool honk) {
    if (api) api->input(accept, decline, honk);
}

void RandomEventsFixture::Observe() {
    if (!api) return;
    api->status(&st);
    if (st.type && !st.active && st.questionBlipSprite >= 0) {
        seenSprite = st.questionBlipSprite;
        seenType = st.questionBlipType;
    }
    if (st.type)
        for (int i = 0; i < 4; ++i)
            if (st.peds[i] >= 0) peds[i] = st.peds[i];
    if (!ended && st.finished >= 1) {
        ended = true;
        if (auto* info = PlayerInfo(0)) moneyDelta = info->money - moneyBefore;
    }
}

bool RandomEventsFixture::PedReleased(int handle) const {
    CPed* p = handle >= 0 ? GetPed(handle) : nullptr;
    return !p || p->CreatedBy() == 1;
}

void RandomEventsFixture::Details(std::ostream& out) const {
    out << ",\"event_type\":" << st.type << ",\"event_active\":" << st.active << ",\"event_phase\":" << st.phase
        << ",\"has_dest\":" << st.hasDest;
}

void RandomEventsFixture::Metrics(std::ostream& out) const {
    out << ",\"question_sprite\":" << seenSprite << ",\"question_type\":" << seenType
        << ",\"last_type\":" << st.lastType << ",\"last_outcome\":" << st.lastOutcome
        << ",\"last_reward\":" << st.lastReward << ",\"finished\":" << st.finished
        << ",\"money_delta\":" << moneyDelta;
}

}  // namespace coop::test
