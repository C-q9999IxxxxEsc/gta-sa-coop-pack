// Discord Desktop local Windows Named Pipe IPC client (\\.\pipe\discord-ipc-0..9).
#include "features/discord/DiscordIpc.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"

namespace coop::discord {

bool IsValidAppId(std::string_view s) {
    if (s.size() < 15 || s.size() > 22) return false;
    for (unsigned char c : s) {
        if (c < '0' || c > '9') return false;
    }
    return true;
}

bool IsValidHttpUrl(std::string_view s) {
    if (s.size() < 10 || s.size() > 512) return false;
    bool http = s.size() >= 7 && _strnicmp(s.data(), "http://", 7) == 0;
    bool https = s.size() >= 8 && _strnicmp(s.data(), "https://", 8) == 0;
    if (!http && !https) return false;
    for (unsigned char c : s) {
        if (c <= 0x20 || c == '"' || c == '\\' || c == 0x7F) return false;
    }
    return true;
}

std::string Utf8Truncate(std::string_view s, size_t maxBytes) {
    if (s.size() <= maxBytes) return std::string(s);
    size_t n = maxBytes;
    while (n > 0 && ((static_cast<unsigned char>(s[n]) & 0xC0) == 0x80)) --n;
    return std::string(s.substr(0, n));
}

std::string JsonEscape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += static_cast<char>(c);
                }
                break;
        }
    }
    return out;
}

std::string BuildSetActivityJson(const PresenceSnapshot& snap, DWORD pid, uint64_t nonce, bool clear) {
    std::string json = "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":";
    json += std::to_string(pid);
    if (clear) {
        json += ",\"activity\":null},\"nonce\":\"";
        json += std::to_string(nonce);
        json += "\"}";
        return json;
    }

    json += ",\"activity\":{";
    bool first = true;
    auto sep = [&] {
        if (!first) json += ',';
        first = false;
    };

    if (snap.details.size() >= 2) {
        sep();
        json += "\"details\":\"";
        json += JsonEscape(Utf8Truncate(snap.details, 128));
        json += '"';
    }
    if (snap.state.size() >= 2) {
        sep();
        json += "\"state\":\"";
        json += JsonEscape(Utf8Truncate(snap.state, 128));
        json += '"';
    }
    if (snap.startTimestamp > 0) {
        sep();
        json += "\"timestamps\":{\"start\":";
        json += std::to_string(snap.startTimestamp);
        json += '}';
    }
    if (!snap.largeImage.empty()) {
        sep();
        json += "\"assets\":{\"large_image\":\"";
        json += JsonEscape(Utf8Truncate(snap.largeImage, 128));
        json += '"';
        if (snap.largeText.size() >= 2) {
            json += ",\"large_text\":\"";
            json += JsonEscape(Utf8Truncate(snap.largeText, 128));
            json += '"';
        }
        json += '}';
    }
    if (snap.partySize >= 1 && snap.partyMax >= snap.partySize && snap.partyMax >= 2 && !snap.partyId.empty()) {
        sep();
        json += "\"party\":{\"id\":\"";
        json += JsonEscape(Utf8Truncate(snap.partyId, 64));
        json += "\",\"size\":[";
        json += std::to_string(snap.partySize);
        json += ',';
        json += std::to_string(snap.partyMax);
        json += "]}";
    }
    if (!snap.buttons.empty()) {
        sep();
        json += "\"buttons\":[";
        for (size_t i = 0; i < snap.buttons.size() && i < 2; ++i) {
            if (i > 0) json += ',';
            json += "{\"label\":\"";
            json += JsonEscape(Utf8Truncate(snap.buttons[i].label, 32));
            json += "\",\"url\":\"";
            json += JsonEscape(snap.buttons[i].url);
            json += "\"}";
        }
        json += ']';
    }

    json += "}},\"nonce\":\"";
    json += std::to_string(nonce);
    json += "\"}";
    return json;
}

DiscordIpcClient::DiscordIpcClient(std::string customPipeName, uint64_t minUpdateIntervalMs)
    : m_customPipeName(std::move(customPipeName)), m_minUpdateIntervalMs(minUpdateIntervalMs) {}

DiscordIpcClient::~DiscordIpcClient() { Stop(); }

void DiscordIpcClient::StartIfNeeded() {
    std::lock_guard<std::mutex> lk(m_mu);
    if (m_started || m_shutdownDone) return;
    m_started = true;
    m_stop = false;
    m_thread = std::thread([this] { Run(); });
}

void DiscordIpcClient::PushSnapshot(const PresenceSnapshot& snap, bool force) {
    std::lock_guard<std::mutex> lk(m_mu);
    if (!force && m_hasDesired && snap == m_desired) return;
    m_desired = snap;
    m_hasDesired = true;
    ++m_generation;
    m_cv.notify_one();
}

void DiscordIpcClient::Stop() {
    std::thread toJoin;
    {
        std::lock_guard<std::mutex> lk(m_mu);
        if (m_shutdownDone) return;
        m_shutdownDone = true;
        m_stop = true;
        m_cv.notify_one();
        if (m_thread.joinable()) toJoin = std::move(m_thread);
    }
    if (toJoin.joinable()) toJoin.join();
}

bool DiscordIpcClient::WriteFrame(HANDLE pipe, IpcOp op, std::string_view payload) {
    if (pipe == INVALID_HANDLE_VALUE) return false;
    FrameHeader hdr{static_cast<uint32_t>(op), static_cast<uint32_t>(payload.size())};
    std::string buf;
    buf.resize(sizeof(hdr) + payload.size());
    memcpy(buf.data(), &hdr, sizeof(hdr));
    if (!payload.empty()) memcpy(buf.data() + sizeof(hdr), payload.data(), payload.size());

    DWORD written = 0;
    BOOL ok = WriteFile(pipe, buf.data(), static_cast<DWORD>(buf.size()), &written, nullptr);
    return ok && written == buf.size();
}

bool DiscordIpcClient::ReadExact(HANDLE pipe, void* dst, uint32_t count, uint32_t timeoutMs, bool& pipeBroken) {
    uint8_t* out = static_cast<uint8_t*>(dst);
    uint32_t got = 0;
    uint64_t deadline = NowMs() + timeoutMs;
    while (got < count) {
        if (m_stop.load(std::memory_order_relaxed)) return false;
        DWORD avail = 0;
        if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &avail, nullptr)) {
            pipeBroken = true;
            return false;
        }
        if (avail == 0) {
            if (NowMs() >= deadline) return false;
            Sleep(20);
            continue;
        }
        DWORD toRead = std::min<DWORD>(avail, count - got);
        DWORD n = 0;
        if (!ReadFile(pipe, out + got, toRead, &n, nullptr) || n == 0) {
            pipeBroken = true;
            return false;
        }
        got += n;
    }
    return true;
}

bool DiscordIpcClient::ReadFrame(HANDLE pipe, IpcOp& opOut, std::string& bodyOut, uint32_t timeoutMs, bool& pipeBroken) {
    if (pipe == INVALID_HANDLE_VALUE) return false;
    if (timeoutMs == 0) {
        DWORD avail = 0;
        if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &avail, nullptr)) {
            pipeBroken = true;
            return false;
        }
        if (avail < sizeof(FrameHeader)) return false;
    }
    FrameHeader hdr{};
    if (!ReadExact(pipe, &hdr, sizeof(hdr), timeoutMs, pipeBroken)) return false;
    if (hdr.length > kMaxFrameBytes) {
        pipeBroken = true;
        return false;
    }
    opOut = static_cast<IpcOp>(hdr.opcode);
    bodyOut.resize(hdr.length);
    if (hdr.length > 0 && !ReadExact(pipe, bodyOut.data(), hdr.length, std::max<uint32_t>(timeoutMs, 1000), pipeBroken)) {
        return false;
    }
    return true;
}

HANDLE DiscordIpcClient::TryOpenPipe() {
    if (!m_customPipeName.empty()) {
        if (m_stop.load(std::memory_order_relaxed)) return INVALID_HANDLE_VALUE;
        return CreateFileA(m_customPipeName.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    }
    for (int i = 0; i < 10; ++i) {
        if (m_stop.load(std::memory_order_relaxed)) return INVALID_HANDLE_VALUE;
        char name[48];
        snprintf(name, sizeof(name), "\\\\.\\pipe\\discord-ipc-%d", i);
        HANDLE h = CreateFileA(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h != INVALID_HANDLE_VALUE) return h;
    }
    return INVALID_HANDLE_VALUE;
}

void DiscordIpcClient::ClosePipe(HANDLE& pipe, bool sendClear, DWORD pid) {
    if (pipe == INVALID_HANDLE_VALUE) return;
    if (sendClear) {
        std::string clearJson = BuildSetActivityJson(PresenceSnapshot{}, pid, ++m_nonce, true);
        WriteFrame(pipe, IpcOp::Frame, clearJson);
        WriteFrame(pipe, IpcOp::Close, "{}");
    }
    CloseHandle(pipe);
    pipe = INVALID_HANDLE_VALUE;
}

void DiscordIpcClient::Run() {
    const DWORD pid = GetCurrentProcessId();
    HANDLE pipe = INVALID_HANDLE_VALUE;
    std::string connectedAppId;
    PresenceSnapshot lastSent;
    bool hasSent = false;
    uint64_t lastSentMs = 0;
    uint64_t nextConnectMs = 0;
    bool loggedUnconfigured = false;
    bool loggedWaiting = false;
    bool loggedRejected = false;
    uint64_t seenGeneration = 0;

    while (true) {
        PresenceSnapshot desired;
        bool hasDesired = false;
        bool stopping = false;
        {
            std::unique_lock<std::mutex> lk(m_mu);
            bool idleForever =
                pipe == INVALID_HANDLE_VALUE &&
                (!m_hasDesired || !m_desired.enabled || !IsValidAppId(m_desired.appId));
            auto wakeCond = [&] {
                return m_stop.load(std::memory_order_relaxed) || m_generation != seenGeneration;
            };
            if (idleForever) {
                m_cv.wait(lk, wakeCond);
            } else {
                auto waitMs = (pipe != INVALID_HANDLE_VALUE) ? 100 : 250;
                m_cv.wait_for(lk, std::chrono::milliseconds(waitMs), wakeCond);
            }
            stopping = m_stop.load(std::memory_order_relaxed);
            desired = m_desired;
            hasDesired = m_hasDesired;
            seenGeneration = m_generation;
        }

        if (stopping) {
            ClosePipe(pipe, hasSent, pid);
            break;
        }

        if (!hasDesired || !desired.enabled) {
            if (pipe != INVALID_HANDLE_VALUE) {
                LOGI("Discord Rich Presence disabled; clearing activity");
                ClosePipe(pipe, hasSent, pid);
                hasSent = false;
                connectedAppId.clear();
            }
            m_state.store(WorkerState::Disabled, std::memory_order_relaxed);
            continue;
        }

        if (!IsValidAppId(desired.appId)) {
            if (pipe != INVALID_HANDLE_VALUE) {
                ClosePipe(pipe, hasSent, pid);
                hasSent = false;
                connectedAppId.clear();
            }
            if (!loggedUnconfigured) {
                loggedUnconfigured = true;
                LOGI("Discord Rich Presence: app_id is not configured yet (set [discord] app_id in coop/coop.ini)");
            }
            m_state.store(WorkerState::Unconfigured, std::memory_order_relaxed);
            continue;
        }
        loggedUnconfigured = false;

        // Reconnect if app_id changed while connected.
        if (pipe != INVALID_HANDLE_VALUE && desired.appId != connectedAppId) {
            ClosePipe(pipe, hasSent, pid);
            hasSent = false;
            connectedAppId.clear();
            nextConnectMs = 0;
            loggedRejected = false;
        }

        uint64_t now = NowMs();

        // Drain incoming Discord frames when connected so the pipe stays healthy and pings are answered.
        if (pipe != INVALID_HANDLE_VALUE) {
            bool broken = false;
            IpcOp op{};
            std::string body;
            while (ReadFrame(pipe, op, body, 0, broken)) {
                if (op == IpcOp::Ping) {
                    if (!WriteFrame(pipe, IpcOp::Pong, body)) {
                        broken = true;
                        break;
                    }
                } else if (op == IpcOp::Close) {
                    LOGW("Discord closed IPC connection: %s", body.c_str());
                    broken = true;
                    break;
                }
            }
            if (broken) {
                ClosePipe(pipe, false, pid);
                hasSent = false;
                connectedAppId.clear();
                nextConnectMs = now + kReconnectIntervalMs;
                m_state.store(WorkerState::WaitingForDiscord, std::memory_order_relaxed);
            }
        }

        // Connect + Handshake if not currently connected.
        if (pipe == INVALID_HANDLE_VALUE) {
            if (now < nextConnectMs) continue;
            HANDLE h = TryOpenPipe();
            if (h == INVALID_HANDLE_VALUE) {
                if (!loggedWaiting) {
                    loggedWaiting = true;
                    LOGI("Discord Desktop not detected; will retry Rich Presence in background");
                }
                nextConnectMs = NowMs() + kReconnectIntervalMs;
                m_state.store(WorkerState::WaitingForDiscord, std::memory_order_relaxed);
                continue;
            }

            std::string handshake = "{\"v\":1,\"client_id\":\"";
            handshake += desired.appId;
            handshake += "\"}";
            if (!WriteFrame(h, IpcOp::Handshake, handshake)) {
                CloseHandle(h);
                nextConnectMs = NowMs() + kReconnectIntervalMs;
                m_state.store(WorkerState::WaitingForDiscord, std::memory_order_relaxed);
                continue;
            }

            IpcOp replyOp{};
            std::string replyBody;
            bool broken = false;
            bool gotReply = ReadFrame(h, replyOp, replyBody, 3000, broken);
            if (!gotReply || broken) {
                CloseHandle(h);
                nextConnectMs = NowMs() + kReconnectIntervalMs;
                m_state.store(WorkerState::WaitingForDiscord, std::memory_order_relaxed);
                continue;
            }

            if (replyOp == IpcOp::Close) {
                if (!loggedRejected) {
                    loggedRejected = true;
                    LOGW("Discord rejected app_id '%s': %s", desired.appId.c_str(), replyBody.c_str());
                }
                CloseHandle(h);
                nextConnectMs = NowMs() + kRejectedBackoffMs;
                m_state.store(WorkerState::Rejected, std::memory_order_relaxed);
                continue;
            }

            if (replyOp != IpcOp::Frame || replyBody.find("\"READY\"") == std::string::npos) {
                LOGW("Discord handshake unexpected response (op=%u): %s", static_cast<unsigned>(replyOp), replyBody.c_str());
                CloseHandle(h);
                nextConnectMs = NowMs() + kReconnectIntervalMs;
                m_state.store(WorkerState::WaitingForDiscord, std::memory_order_relaxed);
                continue;
            }

            pipe = h;
            connectedAppId = desired.appId;
            hasSent = false;
            loggedWaiting = false;
            loggedRejected = false;
            m_state.store(WorkerState::Connected, std::memory_order_relaxed);
            LOGI("Discord Rich Presence connected (app_id=%s)", connectedAppId.c_str());
        }

        // Send SET_ACTIVITY when snapshot changed and cooldown elapsed.
        now = NowMs();
        if (!hasSent || (!(desired == lastSent) && (now - lastSentMs >= m_minUpdateIntervalMs))) {
            std::string payload = BuildSetActivityJson(desired, pid, ++m_nonce, false);
            if (!WriteFrame(pipe, IpcOp::Frame, payload)) {
                LOGI("Discord IPC pipe disconnected; will reconnect in background");
                ClosePipe(pipe, false, pid);
                hasSent = false;
                connectedAppId.clear();
                nextConnectMs = NowMs() + kReconnectIntervalMs;
                m_state.store(WorkerState::WaitingForDiscord, std::memory_order_relaxed);
                continue;
            }
            lastSent = desired;
            hasSent = true;
            lastSentMs = now;
            LOGD("Discord Rich Presence updated: details='%s' state='%s' party=%d/%d",
                 desired.details.c_str(), desired.state.c_str(), desired.partySize, desired.partyMax);
        }
    }
}

}  // namespace coop::discord
