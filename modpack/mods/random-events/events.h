#pragma once
// The director: when and where an event appears, its life and its end. Runs on the game thread from CGame::Process.
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "catalog.h"
#include "config.h"
#include "coop_sync.h"
#include "hud.h"
#include "random_events_api.h"

namespace revents {

struct Frame;
class Event;

using LogFn = void (*)(const char*);
using SendFn = int(__cdecl*)(uint8_t channel, uint32_t modTag, const void* data, uint32_t len);

class Director {
public:
    Director();
    ~Director();
    void Configure(const Config& cfg);
    const Config& Cfg() const { return m_cfg; }
    void SetLog(LogFn log) { m_log = log; }
    void SetSend(SendFn send) { m_send = send; }

    void Tick();
    void Shutdown();  // unload or disable: every entity of the running event is released
    void Receive(uint8_t sender, const void* data, uint32_t len);
    const HudModel& Hud() const { return m_hud; }

    // tests
    int Force(EventType type, int variant, const Point* at);
    void Inject(bool accept, bool decline, bool honk);
    void Read(RandomEventsStatus& out) const;

    // for the events
    HudModel& HudRef() { return m_hud; }
    Rng& Random() { return m_rng; }
    void Log(const char* fmt, ...) const;
    void Speak(int ped, const std::string& who, const char* text, uint32_t rgb);
    void Banner(EventType type);
    std::string KeyLabelAccept() const;
    std::string KeyLabelDecline() const;

private:
    bool CanRun(bool& abort, bool& forget);
    void TrySchedule(const Frame& f);
    bool Start(EventType type, int variant, const Point& at, float heading);
    void TickEvent(const Frame& f);
    void Finish(Outcome outcome);
    void Forget();
    void SendStart();
    void SendEnd(Outcome outcome, int reward);
    bool BindAmbient();
    bool OthersCloser(const Point& at) const;
    void ReadInput(Frame& f);

    Config m_cfg;
    Rng m_rng;
    Scheduler m_scheduler;
    RemoteEvents m_remote;
    HudModel m_hud;
    std::unique_ptr<Event> m_event;
    LogFn m_log = nullptr;
    SendFn m_send = nullptr;
    uint16_t m_nextId = 1;
    uint32_t m_lastTime = 0;
    uint32_t m_world = 0;
    bool m_started = false;
    bool m_worldKnown = false;
    int m_localPeer = 0;
    bool m_prevAccept = false, m_prevDecline = false, m_prevHonk = false;
    bool m_injectAccept = false, m_injectDecline = false, m_injectHonk = false;
    RandomEventsStatus m_last;
    int m_finished = 0;
    const void* m_ambient = nullptr;  // ambient::Api, when coop offers it
};

}  // namespace revents
