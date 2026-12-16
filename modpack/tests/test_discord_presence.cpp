#include <windows.h>

#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "features/discord/DiscordIpc.h"

using namespace coop::discord;

namespace {

bool WritePipeFrame(HANDLE h, IpcOp op, const std::string& payload) {
    FrameHeader hdr{static_cast<uint32_t>(op), static_cast<uint32_t>(payload.size())};
    std::string buf;
    buf.resize(sizeof(hdr) + payload.size());
    memcpy(buf.data(), &hdr, sizeof(hdr));
    if (!payload.empty()) memcpy(buf.data() + sizeof(hdr), payload.data(), payload.size());
    DWORD written = 0;
    return WriteFile(h, buf.data(), static_cast<DWORD>(buf.size()), &written, nullptr) && written == buf.size();
}

bool ReadPipeExact(HANDLE h, void* dst, uint32_t count) {
    uint8_t* out = static_cast<uint8_t*>(dst);
    uint32_t got = 0;
    while (got < count) {
        DWORD n = 0;
        if (!ReadFile(h, out + got, count - got, &n, nullptr) || n == 0) return false;
        got += n;
    }
    return true;
}

bool ReadPipeFrame(HANDLE h, IpcOp& op, std::string& body) {
    FrameHeader hdr{};
    if (!ReadPipeExact(h, &hdr, sizeof(hdr))) return false;
    assert(hdr.length <= 65536);
    op = static_cast<IpcOp>(hdr.opcode);
    body.resize(hdr.length);
    if (hdr.length > 0 && !ReadPipeExact(h, body.data(), hdr.length)) return false;
    return true;
}

void TestValidationAndJson() {
    assert(IsValidAppId("123456789012345678"));
    assert(IsValidAppId("1234567890123456789"));
    assert(!IsValidAppId(""));
    assert(!IsValidAppId("YOUR_DISCORD_APP_ID"));
    assert(!IsValidAppId("12345"));
    assert(!IsValidAppId("12345678901234567a"));

    assert(IsValidHttpUrl("https://github.com/C-q9999IxxxxEsc/gta-sa-coop-pack"));
    assert(IsValidHttpUrl("http://example.com/coop"));
    assert(!IsValidHttpUrl("javascript:alert(1)"));
    assert(!IsValidHttpUrl("https://bad url.com"));
    assert(!IsValidHttpUrl("https://bad\"quote.com"));

    assert(JsonEscape("a\"b\\c\n\t") == "a\\\"b\\\\c\\n\\t");
    // UTF-8 truncation must never split a 2-byte Cyrillic char (0xD0 0x9F).
    std::string cyr = "\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2";  // 8 bytes, 4 chars
    assert(Utf8Truncate(cyr, 5).size() == 4);

    PresenceSnapshot snap;
    snap.enabled = true;
    snap.appId = "123456789012345678";
    snap.details = "Ganton, Los Santos";
    snap.state = "Hosting Co-op";
    snap.startTimestamp = 1700000000;
    snap.partySize = 2;
    snap.partyMax = 4;
    snap.partyId = "sacoop-host";
    snap.largeImage = "sa_coop_logo";
    snap.largeText = "GTA SA Co-op Pack";
    snap.buttons = {
        {"GitHub / Download", "https://github.com/C-q9999IxxxxEsc/gta-sa-coop-pack"},
        {"Website", "https://example.com"},
    };

    std::string json = BuildSetActivityJson(snap, 4242, 7, false);
    assert(json.find("\"cmd\":\"SET_ACTIVITY\"") != std::string::npos);
    assert(json.find("\"pid\":4242") != std::string::npos);
    assert(json.find("\"details\":\"Ganton, Los Santos\"") != std::string::npos);
    assert(json.find("\"state\":\"Hosting Co-op\"") != std::string::npos);
    assert(json.find("\"timestamps\":{\"start\":1700000000}") != std::string::npos);
    assert(json.find("\"assets\":{\"large_image\":\"sa_coop_logo\",\"large_text\":\"GTA SA Co-op Pack\"}") != std::string::npos);
    assert(json.find("\"party\":{\"id\":\"sacoop-host\",\"size\":[2,4]}") != std::string::npos);
    assert(json.find("\"buttons\":[{\"label\":\"GitHub / Download\",\"url\":\"https://github.com/C-q9999IxxxxEsc/gta-sa-coop-pack\"},{\"label\":\"Website\",\"url\":\"https://example.com\"}]") != std::string::npos);
    assert(json.find("\"nonce\":\"7\"") != std::string::npos);

    std::string clearJson = BuildSetActivityJson(snap, 4242, 8, true);
    assert(clearJson.find("\"activity\":null") != std::string::npos);
    assert(clearJson.find("\"nonce\":\"8\"") != std::string::npos);
}

void TestNamedPipeHandshakeActivityPingAndClear() {
    char pipeName[96];
    snprintf(pipeName, sizeof(pipeName), "\\\\.\\pipe\\sacoop-discord-test-%lu", static_cast<unsigned long>(GetCurrentProcessId()));

    HANDLE serverPipe = CreateNamedPipeA(
        pipeName, PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
        1, 65536, 65536, 0, nullptr);
    assert(serverPipe != INVALID_HANDLE_VALUE);

    std::atomic<bool> serverOk{false};
    std::string receivedHandshake, receivedActivity, receivedPong, receivedClear;
    IpcOp receivedCloseOp = IpcOp::Handshake;

    std::thread serverThread([&] {
        BOOL connected = ConnectNamedPipe(serverPipe, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED;
        assert(connected);

        IpcOp op{};
        assert(ReadPipeFrame(serverPipe, op, receivedHandshake));
        assert(op == IpcOp::Handshake);
        assert(receivedHandshake == "{\"v\":1,\"client_id\":\"123456789012345678\"}");

        assert(WritePipeFrame(serverPipe, IpcOp::Frame, "{\"cmd\":\"DISPATCH\",\"evt\":\"READY\",\"data\":{}}"));

        assert(ReadPipeFrame(serverPipe, op, receivedActivity));
        assert(op == IpcOp::Frame);

        assert(WritePipeFrame(serverPipe, IpcOp::Ping, "ping-payload"));
        assert(ReadPipeFrame(serverPipe, op, receivedPong));
        assert(op == IpcOp::Pong);
        assert(receivedPong == "ping-payload");

        assert(ReadPipeFrame(serverPipe, op, receivedClear));
        assert(op == IpcOp::Frame);
        assert(receivedClear.find("\"activity\":null") != std::string::npos);

        std::string closeBody;
        assert(ReadPipeFrame(serverPipe, receivedCloseOp, closeBody));
        assert(receivedCloseOp == IpcOp::Close);

        DisconnectNamedPipe(serverPipe);
        CloseHandle(serverPipe);
        serverOk = true;
    });

    DiscordIpcClient client(pipeName, 50);
    PresenceSnapshot snap;
    snap.enabled = true;
    snap.appId = "123456789012345678";
    snap.details = "Ganton, Los Santos";
    snap.state = "Hosting Co-op";
    snap.startTimestamp = 1700000000;
    snap.partySize = 2;
    snap.partyMax = 4;
    snap.partyId = "sacoop-host";
    snap.buttons = {{"GitHub / Download", "https://github.com/C-q9999IxxxxEsc/gta-sa-coop-pack"}};

    client.StartIfNeeded();
    client.PushSnapshot(snap, true);

    for (int i = 0; i < 200 && client.Status() != WorkerState::Connected; ++i) Sleep(20);
    assert(client.Status() == WorkerState::Connected);

    // Give the worker time to exchange PING/PONG before disabling.
    Sleep(350);

    snap.enabled = false;
    client.PushSnapshot(snap, true);
    for (int i = 0; i < 200 && client.Status() != WorkerState::Disabled; ++i) Sleep(20);
    assert(client.Status() == WorkerState::Disabled);

    serverThread.join();
    client.Stop();

    assert(serverOk.load());
    assert(receivedActivity.find("\"details\":\"Ganton, Los Santos\"") != std::string::npos);
    assert(receivedActivity.find("\"state\":\"Hosting Co-op\"") != std::string::npos);
    assert(receivedActivity.find("\"size\":[2,4]") != std::string::npos);
    assert(receivedActivity.find("https://github.com/C-q9999IxxxxEsc/gta-sa-coop-pack") != std::string::npos);
}

void TestNamedPipeRejectedAppId() {
    char pipeName[96];
    snprintf(pipeName, sizeof(pipeName), "\\\\.\\pipe\\sacoop-discord-reject-%lu", static_cast<unsigned long>(GetCurrentProcessId()));

    HANDLE serverPipe = CreateNamedPipeA(
        pipeName, PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
        1, 65536, 65536, 0, nullptr);
    assert(serverPipe != INVALID_HANDLE_VALUE);

    std::thread serverThread([&] {
        BOOL connected = ConnectNamedPipe(serverPipe, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED;
        assert(connected);
        IpcOp op{};
        std::string body;
        assert(ReadPipeFrame(serverPipe, op, body));
        assert(op == IpcOp::Handshake);
        assert(WritePipeFrame(serverPipe, IpcOp::Close, "{\"code\":4000,\"message\":\"Invalid Client ID\"}"));
        Sleep(100);
        DisconnectNamedPipe(serverPipe);
        CloseHandle(serverPipe);
    });

    DiscordIpcClient client(pipeName, 50);
    PresenceSnapshot snap;
    snap.enabled = true;
    snap.appId = "999999999999999999";
    snap.details = "In Main Menu";
    client.StartIfNeeded();
    client.PushSnapshot(snap, true);

    for (int i = 0; i < 200 && client.Status() != WorkerState::Rejected; ++i) Sleep(20);
    assert(client.Status() == WorkerState::Rejected);

    client.Stop();
    serverThread.join();
}

}  // namespace

int main() {
    TestValidationAndJson();
    TestNamedPipeHandshakeActivityPingAndClear();
    TestNamedPipeRejectedAppId();
    printf("test_discord_presence: ok\n");
    return 0;
}
