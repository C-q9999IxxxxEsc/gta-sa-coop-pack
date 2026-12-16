#pragma once
#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace coop::discord {

enum class IpcOp : uint32_t {
    Handshake = 0,
    Frame = 1,
    Close = 2,
    Ping = 3,
    Pong = 4,
};

struct FrameHeader {
    uint32_t opcode;
    uint32_t length;
};
static_assert(sizeof(FrameHeader) == 8);

struct ButtonSpec {
    std::string label;
    std::string url;
    bool operator==(const ButtonSpec& o) const = default;
};

struct PresenceSnapshot {
    bool enabled = false;
    std::string appId;
    std::string details;
    std::string state;
    int64_t startTimestamp = 0;
    int partySize = 0;
    int partyMax = 0;
    std::string partyId;
    std::string largeImage;
    std::string largeText;
    std::vector<ButtonSpec> buttons;

    bool operator==(const PresenceSnapshot& o) const = default;
};

enum class WorkerState {
    Disabled,
    Unconfigured,
    WaitingForDiscord,
    Connected,
    Rejected,
};

bool IsValidAppId(std::string_view s);
bool IsValidHttpUrl(std::string_view s);
std::string Utf8Truncate(std::string_view s, size_t maxBytes);
std::string JsonEscape(std::string_view s);
std::string BuildSetActivityJson(const PresenceSnapshot& snap, DWORD pid, uint64_t nonce, bool clear);

class DiscordIpcClient {
public:
    // Optional override for tests (e.g. "\\\\.\\pipe\\sacoop-discord-test-1234").
    // When empty, scans \\.\pipe\discord-ipc-0 through discord-ipc-9.
    explicit DiscordIpcClient(std::string customPipeName = {}, uint64_t minUpdateIntervalMs = 2500);
    ~DiscordIpcClient();

    void StartIfNeeded();
    void PushSnapshot(const PresenceSnapshot& snap, bool force = false);
    WorkerState Status() const { return m_state.load(std::memory_order_relaxed); }
    void Stop();

private:
    static constexpr uint32_t kMaxFrameBytes = 65536;
    static constexpr uint64_t kReconnectIntervalMs = 10000;
    static constexpr uint64_t kRejectedBackoffMs = 60000;

    bool WriteFrame(HANDLE pipe, IpcOp op, std::string_view payload);
    bool ReadExact(HANDLE pipe, void* dst, uint32_t count, uint32_t timeoutMs, bool& pipeBroken);
    bool ReadFrame(HANDLE pipe, IpcOp& opOut, std::string& bodyOut, uint32_t timeoutMs, bool& pipeBroken);
    HANDLE TryOpenPipe();
    void ClosePipe(HANDLE& pipe, bool sendClear, DWORD pid);
    void Run();

    std::string m_customPipeName;
    uint64_t m_minUpdateIntervalMs;
    std::mutex m_mu;
    std::condition_variable m_cv;
    std::thread m_thread;
    bool m_started = false;
    bool m_shutdownDone = false;
    std::atomic<bool> m_stop{false};
    std::atomic<WorkerState> m_state{WorkerState::Disabled};
    PresenceSnapshot m_desired;
    bool m_hasDesired = false;
    uint64_t m_generation = 0;
    uint64_t m_nonce = 0;
};

}  // namespace coop::discord
