#include <windows.h>

#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#include "NativeCases.h"
#include "features/discord/DiscordIpc.h"

using namespace coop::discord;

namespace {

[[noreturn]] void Fail(const char* phase, const std::string& msg) {
    std::fprintf(stderr, "FAIL [%s]: %s\n", phase, msg.c_str());
    std::fflush(stderr);
    std::exit(1);
}

void Check(bool cond, const char* phase, const std::string& msg) {
    if (!cond) Fail(phase, msg);
}

// Strict RFC 8259 JSON DOM + UTF-8 validator. Rejects duplicate keys, trailing
// commas, double commas, unescaped control bytes, bad escapes, invalid UTF-8,
// and trailing tokens.
struct JsonValue {
    using Array = std::vector<JsonValue>;
    using Object = std::map<std::string, JsonValue>;
    std::variant<std::nullptr_t, bool, int64_t, double, std::string, Array, Object> data;

    bool IsNull() const { return std::holds_alternative<std::nullptr_t>(data); }
    bool IsString() const { return std::holds_alternative<std::string>(data); }
    bool IsInt() const { return std::holds_alternative<int64_t>(data); }
    bool IsArray() const { return std::holds_alternative<Array>(data); }
    bool IsObject() const { return std::holds_alternative<Object>(data); }

    const std::string& AsString(const char* phase, const char* key) const {
        Check(IsString(), phase, std::string("expected string for ") + key);
        return std::get<std::string>(data);
    }
    int64_t AsInt(const char* phase, const char* key) const {
        Check(IsInt(), phase, std::string("expected integer for ") + key);
        return std::get<int64_t>(data);
    }
    const Array& AsArray(const char* phase, const char* key) const {
        Check(IsArray(), phase, std::string("expected array for ") + key);
        return std::get<Array>(data);
    }
    const Object& AsObject(const char* phase, const char* key) const {
        Check(IsObject(), phase, std::string("expected object for ") + key);
        return std::get<Object>(data);
    }
    const JsonValue& Require(const char* phase, const char* key) const {
        const auto& obj = AsObject(phase, "object");
        auto it = obj.find(key);
        Check(it != obj.end(), phase, std::string("missing required key: ") + key);
        return it->second;
    }
};

bool IsValidUtf8(const std::string& s) {
    size_t i = 0;
    while (i < s.size()) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) {
            ++i;
        } else if ((c & 0xE0) == 0xC0) {
            if (c < 0xC2 || i + 1 >= s.size()) return false;
            unsigned char c1 = static_cast<unsigned char>(s[i + 1]);
            if ((c1 & 0xC0) != 0x80) return false;
            i += 2;
        } else if ((c & 0xF0) == 0xE0) {
            if (i + 2 >= s.size()) return false;
            unsigned char c1 = static_cast<unsigned char>(s[i + 1]);
            unsigned char c2 = static_cast<unsigned char>(s[i + 2]);
            if ((c1 & 0xC0) != 0x80 || (c2 & 0xC0) != 0x80) return false;
            if (c == 0xE0 && c1 < 0xA0) return false;
            if (c == 0xED && c1 >= 0xA0) return false;  // surrogate
            i += 3;
        } else if ((c & 0xF8) == 0xF0) {
            if (c > 0xF4 || i + 3 >= s.size()) return false;
            unsigned char c1 = static_cast<unsigned char>(s[i + 1]);
            unsigned char c2 = static_cast<unsigned char>(s[i + 2]);
            unsigned char c3 = static_cast<unsigned char>(s[i + 3]);
            if ((c1 & 0xC0) != 0x80 || (c2 & 0xC0) != 0x80 || (c3 & 0xC0) != 0x80) return false;
            if (c == 0xF0 && c1 < 0x90) return false;
            if (c == 0xF4 && c1 >= 0x90) return false;
            i += 4;
        } else {
            return false;
        }
    }
    return true;
}

class JsonParser {
    const std::string& s_;
    size_t pos_ = 0;
    std::string err_;

    void SkipWs() {
        while (pos_ < s_.size() &&
               (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\r' || s_[pos_] == '\n')) {
            ++pos_;
        }
    }

    static void AppendUtf8(std::string& out, uint32_t cp) {
        if (cp <= 0x7F) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FF) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp <= 0xFFFF) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }

    bool ParseHex4(uint32_t& out) {
        if (pos_ + 4 > s_.size()) {
            err_ = "truncated \\u escape";
            return false;
        }
        out = 0;
        for (int i = 0; i < 4; ++i) {
            char c = s_[pos_++];
            out <<= 4;
            if (c >= '0' && c <= '9') out |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') out |= static_cast<uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') out |= static_cast<uint32_t>(c - 'A' + 10);
            else {
                err_ = "invalid hex digit in \\u escape";
                return false;
            }
        }
        return true;
    }

    bool ParseString(std::string& out) {
        if (pos_ >= s_.size() || s_[pos_] != '"') {
            err_ = "expected '\"'";
            return false;
        }
        ++pos_;
        out.clear();
        while (pos_ < s_.size()) {
            unsigned char c = static_cast<unsigned char>(s_[pos_++]);
            if (c == '"') return true;
            if (c < 0x20) {
                err_ = "unescaped control character in string";
                return false;
            }
            if (c == '\\') {
                if (pos_ >= s_.size()) {
                    err_ = "truncated escape sequence";
                    return false;
                }
                char esc = s_[pos_++];
                switch (esc) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        uint32_t cp = 0;
                        if (!ParseHex4(cp)) return false;
                        if (cp >= 0xD800 && cp <= 0xDBFF) {
                            if (pos_ + 2 > s_.size() || s_[pos_] != '\\' || s_[pos_ + 1] != 'u') {
                                err_ = "missing low surrogate";
                                return false;
                            }
                            pos_ += 2;
                            uint32_t low = 0;
                            if (!ParseHex4(low) || low < 0xDC00 || low > 0xDFFF) {
                                err_ = "invalid low surrogate";
                                return false;
                            }
                            cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
                        } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                            err_ = "unexpected low surrogate";
                            return false;
                        }
                        AppendUtf8(out, cp);
                        break;
                    }
                    default:
                        err_ = std::string("invalid escape \\") + esc;
                        return false;
                }
            } else {
                out.push_back(static_cast<char>(c));
            }
        }
        err_ = "unterminated string";
        return false;
    }

    bool ParseNumber(JsonValue& out) {
        size_t start = pos_;
        bool isFloat = false;
        if (s_[pos_] == '-') ++pos_;
        if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') {
            err_ = "invalid number";
            return false;
        }
        if (s_[pos_] == '0') {
            ++pos_;
        } else {
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        if (pos_ < s_.size() && s_[pos_] == '.') {
            isFloat = true;
            ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') {
                err_ = "invalid fraction in number";
                return false;
            }
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            isFloat = true;
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') {
                err_ = "invalid exponent in number";
                return false;
            }
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        std::string token = s_.substr(start, pos_ - start);
        char* end = nullptr;
        if (!isFloat) {
            errno = 0;
            long long v = std::strtoll(token.c_str(), &end, 10);
            if (errno == 0 && end == token.c_str() + token.size()) {
                out.data = static_cast<int64_t>(v);
                return true;
            }
        }
        double d = std::strtod(token.c_str(), &end);
        if (end != token.c_str() + token.size()) {
            err_ = "number conversion failed";
            return false;
        }
        out.data = d;
        return true;
    }

    bool ParseValue(JsonValue& out, int depth) {
        if (depth > 32) {
            err_ = "nesting too deep";
            return false;
        }
        SkipWs();
        if (pos_ >= s_.size()) {
            err_ = "unexpected end of input";
            return false;
        }
        char c = s_[pos_];
        if (c == '{') {
            ++pos_;
            JsonValue::Object obj;
            SkipWs();
            if (pos_ < s_.size() && s_[pos_] == '}') {
                ++pos_;
                out.data = std::move(obj);
                return true;
            }
            while (true) {
                SkipWs();
                std::string key;
                if (!ParseString(key)) return false;
                if (obj.count(key)) {
                    err_ = "duplicate object key: " + key;
                    return false;
                }
                SkipWs();
                if (pos_ >= s_.size() || s_[pos_] != ':') {
                    err_ = "expected ':' after key " + key;
                    return false;
                }
                ++pos_;
                JsonValue val;
                if (!ParseValue(val, depth + 1)) return false;
                obj.emplace(std::move(key), std::move(val));
                SkipWs();
                if (pos_ >= s_.size()) {
                    err_ = "unterminated object";
                    return false;
                }
                if (s_[pos_] == '}') {
                    ++pos_;
                    out.data = std::move(obj);
                    return true;
                }
                if (s_[pos_] != ',') {
                    err_ = "expected ',' or '}' in object at pos " + std::to_string(pos_);
                    return false;
                }
                ++pos_;
            }
        }
        if (c == '[') {
            ++pos_;
            JsonValue::Array arr;
            SkipWs();
            if (pos_ < s_.size() && s_[pos_] == ']') {
                ++pos_;
                out.data = std::move(arr);
                return true;
            }
            while (true) {
                JsonValue val;
                if (!ParseValue(val, depth + 1)) return false;
                arr.push_back(std::move(val));
                SkipWs();
                if (pos_ >= s_.size()) {
                    err_ = "unterminated array";
                    return false;
                }
                if (s_[pos_] == ']') {
                    ++pos_;
                    out.data = std::move(arr);
                    return true;
                }
                if (s_[pos_] != ',') {
                    err_ = "expected ',' or ']' in array at pos " + std::to_string(pos_);
                    return false;
                }
                ++pos_;
            }
        }
        if (c == '"') {
            std::string str;
            if (!ParseString(str)) return false;
            out.data = std::move(str);
            return true;
        }
        if (c == 't' && s_.compare(pos_, 4, "true") == 0) {
            pos_ += 4;
            out.data = true;
            return true;
        }
        if (c == 'f' && s_.compare(pos_, 5, "false") == 0) {
            pos_ += 5;
            out.data = false;
            return true;
        }
        if (c == 'n' && s_.compare(pos_, 4, "null") == 0) {
            pos_ += 4;
            out.data = nullptr;
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            return ParseNumber(out);
        }
        err_ = std::string("unexpected character '") + c + "' at pos " + std::to_string(pos_);
        return false;
    }

public:
    explicit JsonParser(const std::string& s) : s_(s) {}
    bool Parse(JsonValue& out) {
        if (!IsValidUtf8(s_)) {
            err_ = "invalid UTF-8";
            return false;
        }
        if (!ParseValue(out, 0)) return false;
        SkipWs();
        if (pos_ != s_.size()) {
            err_ = "trailing bytes at pos " + std::to_string(pos_);
            return false;
        }
        return true;
    }
    const std::string& Error() const { return err_; }
};

JsonValue ParseJsonOrFail(const char* phase, const std::string& raw) {
    JsonValue v;
    JsonParser p(raw);
    Check(p.Parse(v), phase, "invalid JSON: " + p.Error() + " in payload: " + raw);
    return v;
}

bool ParseJsonOk(const std::string& raw) {
    JsonValue v;
    JsonParser p(raw);
    return p.Parse(v);
}

void AssertSetActivityMatches(const char* phase, const std::string& raw, const PresenceSnapshot& snap,
                              DWORD expectedPid, const std::string& expectedNonce) {
    JsonValue root = ParseJsonOrFail(phase, raw);
    const auto& rootObj = root.AsObject(phase, "root");
    Check(rootObj.size() == 3, phase, "expected 3 root keys (cmd, args, nonce)");
    Check(root.Require(phase, "cmd").AsString(phase, "cmd") == "SET_ACTIVITY", phase, "cmd mismatch");
    Check(root.Require(phase, "nonce").AsString(phase, "nonce") == expectedNonce, phase, "nonce mismatch");

    const auto& args = root.Require(phase, "args");
    const auto& argsObj = args.AsObject(phase, "args");
    Check(argsObj.size() == 2, phase, "expected 2 args keys (pid, activity)");
    Check(args.Require(phase, "pid").AsInt(phase, "pid") == static_cast<int64_t>(expectedPid), phase, "pid mismatch");

    const auto& act = args.Require(phase, "activity");
    Check(act.IsObject(), phase, "activity must be an object");
    const auto& actObj = act.AsObject(phase, "activity");

    size_t expectedKeys = 0;
    if (snap.details.size() >= 2) {
        ++expectedKeys;
        Check(act.Require(phase, "details").AsString(phase, "details") == snap.details, phase, "details mismatch");
    }
    if (snap.state.size() >= 2) {
        ++expectedKeys;
        Check(act.Require(phase, "state").AsString(phase, "state") == snap.state, phase, "state mismatch");
    }
    if (snap.startTimestamp > 0) {
        ++expectedKeys;
        const auto& ts = act.Require(phase, "timestamps");
        Check(ts.AsObject(phase, "timestamps").size() == 1, phase, "timestamps key count mismatch");
        Check(ts.Require(phase, "start").AsInt(phase, "timestamps.start") == snap.startTimestamp, phase,
              "timestamps.start mismatch");
    }
    if (!snap.largeImage.empty()) {
        ++expectedKeys;
        const auto& assets = act.Require(phase, "assets");
        Check(assets.Require(phase, "large_image").AsString(phase, "large_image") == snap.largeImage, phase,
              "large_image mismatch");
        size_t assetKeys = 1;
        if (snap.largeText.size() >= 2) {
            ++assetKeys;
            Check(assets.Require(phase, "large_text").AsString(phase, "large_text") == snap.largeText, phase,
                  "large_text mismatch");
        }
        Check(assets.AsObject(phase, "assets").size() == assetKeys, phase, "assets key count mismatch");
    }
    if (snap.partySize >= 1 && snap.partyMax >= snap.partySize && snap.partyMax >= 2 && !snap.partyId.empty()) {
        ++expectedKeys;
        const auto& party = act.Require(phase, "party");
        Check(party.AsObject(phase, "party").size() == 2, phase, "party key count mismatch");
        Check(party.Require(phase, "id").AsString(phase, "party.id") == snap.partyId, phase, "party.id mismatch");
        const auto& sizeArr = party.Require(phase, "size").AsArray(phase, "party.size");
        Check(sizeArr.size() == 2, phase, "party.size length mismatch");
        Check(sizeArr[0].AsInt(phase, "party.size[0]") == snap.partySize, phase, "party.size[0] mismatch");
        Check(sizeArr[1].AsInt(phase, "party.size[1]") == snap.partyMax, phase, "party.size[1] mismatch");
    }
    if (!snap.buttons.empty()) {
        ++expectedKeys;
        const auto& btns = act.Require(phase, "buttons").AsArray(phase, "buttons");
        const size_t n = snap.buttons.size() < 2 ? snap.buttons.size() : 2;
        Check(btns.size() == n, phase, "buttons length mismatch");
        for (size_t i = 0; i < n; ++i) {
            Check(btns[i].AsObject(phase, "button").size() == 2, phase, "button key count mismatch");
            Check(btns[i].Require(phase, "label").AsString(phase, "button.label") == snap.buttons[i].label, phase,
                  "button.label mismatch");
            Check(btns[i].Require(phase, "url").AsString(phase, "button.url") == snap.buttons[i].url, phase,
                  "button.url mismatch");
        }
    }
    Check(actObj.size() == expectedKeys, phase, "unexpected extra keys in activity object");
}

void AssertClearActivityMatches(const char* phase, const std::string& raw, DWORD expectedPid,
                                const std::string& expectedNonce) {
    JsonValue root = ParseJsonOrFail(phase, raw);
    Check(root.AsObject(phase, "root").size() == 3, phase, "expected 3 root keys");
    Check(root.Require(phase, "cmd").AsString(phase, "cmd") == "SET_ACTIVITY", phase, "cmd mismatch");
    Check(root.Require(phase, "nonce").AsString(phase, "nonce") == expectedNonce, phase, "nonce mismatch");
    const auto& args = root.Require(phase, "args");
    Check(args.AsObject(phase, "args").size() == 2, phase, "expected 2 args keys");
    Check(args.Require(phase, "pid").AsInt(phase, "pid") == static_cast<int64_t>(expectedPid), phase, "pid mismatch");
    Check(args.Require(phase, "activity").IsNull(), phase, "clear activity must be explicit JSON null");
}

// Overlapped named pipe wrapper with bounded timeouts and clean cancellation.
class OverlappedPipe {
    HANDLE pipe_ = INVALID_HANDLE_VALUE;
    HANDLE event_ = nullptr;
    std::string name_;

    bool WaitOp(OVERLAPPED& ov, DWORD pendingErr, DWORD& transferred, uint32_t timeoutMs, const char* phase,
                std::string& errOut) {
        if (pendingErr == ERROR_SUCCESS) {
            return GetOverlappedResult(pipe_, &ov, &transferred, FALSE) != FALSE;
        }
        if (pendingErr != ERROR_IO_PENDING) {
            errOut = std::string(phase) + " failed (err=" + std::to_string(pendingErr) + ")";
            return false;
        }
        DWORD wait = WaitForSingleObject(event_, timeoutMs);
        if (wait == WAIT_OBJECT_0) {
            if (!GetOverlappedResult(pipe_, &ov, &transferred, FALSE)) {
                errOut = std::string(phase) + " result failed (err=" + std::to_string(GetLastError()) + ")";
                return false;
            }
            return true;
        }
        CancelIoEx(pipe_, &ov);
        DWORD dummy = 0;
        GetOverlappedResult(pipe_, &ov, &dummy, TRUE);
        errOut = std::string(phase) + " timed out after " + std::to_string(timeoutMs) + " ms";
        return false;
    }

public:
    explicit OverlappedPipe(const std::string& prefix) {
        static std::atomic<uint32_t> seq{0};
        char buf[128];
        snprintf(buf, sizeof(buf), "\\\\.\\pipe\\sacoop-%s-%lu-%u", prefix.c_str(),
                 static_cast<unsigned long>(GetCurrentProcessId()), ++seq);
        name_ = buf;
        event_ = CreateEventA(nullptr, TRUE, FALSE, nullptr);
        Check(event_ != nullptr, "pipe-create", "CreateEventA failed");
        pipe_ = CreateNamedPipeA(name_.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                                 PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, 65536, 65536, 0, nullptr);
        Check(pipe_ != INVALID_HANDLE_VALUE, "pipe-create", "CreateNamedPipeA failed");
    }

    ~OverlappedPipe() {
        Close();
        if (event_) CloseHandle(event_);
    }

    const std::string& Name() const { return name_; }

    void Cancel() {
        if (pipe_ != INVALID_HANDLE_VALUE) CancelIoEx(pipe_, nullptr);
    }

    void Close() {
        if (pipe_ != INVALID_HANDLE_VALUE) {
            DisconnectNamedPipe(pipe_);
            CloseHandle(pipe_);
            pipe_ = INVALID_HANDLE_VALUE;
        }
    }

    bool Accept(uint32_t timeoutMs, std::string& errOut) {
        ResetEvent(event_);
        OVERLAPPED ov{};
        ov.hEvent = event_;
        BOOL ok = ConnectNamedPipe(pipe_, &ov);
        if (ok) return true;
        DWORD err = GetLastError();
        if (err == ERROR_PIPE_CONNECTED) return true;
        DWORD dummy = 0;
        return WaitOp(ov, err, dummy, timeoutMs, "pipe-connect", errOut);
    }

    bool WriteFrame(IpcOp op, const std::string& payload, uint32_t timeoutMs, const char* phase, std::string& errOut) {
        FrameHeader hdr{static_cast<uint32_t>(op), static_cast<uint32_t>(payload.size())};
        std::string buf(sizeof(hdr) + payload.size(), '\0');
        memcpy(buf.data(), &hdr, sizeof(hdr));
        if (!payload.empty()) memcpy(buf.data() + sizeof(hdr), payload.data(), payload.size());

        size_t sent = 0;
        while (sent < buf.size()) {
            ResetEvent(event_);
            OVERLAPPED ov{};
            ov.hEvent = event_;
            DWORD written = 0;
            BOOL ok = WriteFile(pipe_, buf.data() + sent, static_cast<DWORD>(buf.size() - sent), &written, &ov);
            DWORD err = ok ? ERROR_SUCCESS : GetLastError();
            if (!WaitOp(ov, err, written, timeoutMs, phase, errOut)) return false;
            sent += written;
        }
        return true;
    }

    bool ReadExact(void* dst, uint32_t count, uint32_t timeoutMs, const char* phase, std::string& errOut) {
        uint8_t* out = static_cast<uint8_t*>(dst);
        uint32_t got = 0;
        ULONGLONG deadline = GetTickCount64() + timeoutMs;
        while (got < count) {
            ULONGLONG now = GetTickCount64();
            if (now >= deadline) {
                errOut = std::string(phase) + " timed out after " + std::to_string(timeoutMs) + " ms";
                return false;
            }
            ResetEvent(event_);
            OVERLAPPED ov{};
            ov.hEvent = event_;
            DWORD n = 0;
            BOOL ok = ReadFile(pipe_, out + got, count - got, &n, &ov);
            DWORD err = ok ? ERROR_SUCCESS : GetLastError();
            if (!WaitOp(ov, err, n, static_cast<DWORD>(deadline - now), phase, errOut)) return false;
            if (n == 0) {
                errOut = std::string(phase) + " pipe EOF";
                return false;
            }
            got += n;
        }
        return true;
    }

    bool ReadFrame(IpcOp& op, std::string& body, uint32_t timeoutMs, const char* phase, std::string& errOut) {
        FrameHeader hdr{};
        if (!ReadExact(&hdr, sizeof(hdr), timeoutMs, phase, errOut)) return false;
        if (hdr.length > 65536) {
            errOut = std::string(phase) + " frame too large: " + std::to_string(hdr.length);
            return false;
        }
        op = static_cast<IpcOp>(hdr.opcode);
        body.resize(hdr.length);
        if (hdr.length > 0 && !ReadExact(body.data(), hdr.length, timeoutMs, phase, errOut)) return false;
        return true;
    }
};

bool WaitForStatus(DiscordIpcClient& client, WorkerState expected, uint32_t timeoutMs) {
    ULONGLONG deadline = GetTickCount64() + timeoutMs;
    while (client.Status() != expected) {
        if (GetTickCount64() >= deadline) return false;
        Sleep(10);
    }
    return true;
}

PresenceSnapshot SampleSnapshot() {
    PresenceSnapshot snap;
    snap.enabled = true;
    snap.appId = "123456789012345678";
    snap.details = "Ganton, \"Los Santos\"\\HQ";
    snap.state = "Hosting Co-op\t(2/4)";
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
    return snap;
}

void TestSerialization() {
    Check(IsValidAppId("123456789012345678"), "validation", "valid 18-digit app id rejected");
    Check(IsValidAppId("1234567890123456789"), "validation", "valid 19-digit app id rejected");
    Check(!IsValidAppId(""), "validation", "empty app id accepted");
    Check(!IsValidAppId("YOUR_DISCORD_APP_ID"), "validation", "placeholder app id accepted");
    Check(!IsValidAppId("12345"), "validation", "short app id accepted");
    Check(!IsValidAppId("12345678901234567a"), "validation", "non-numeric app id accepted");

    Check(IsValidHttpUrl("https://github.com/C-q9999IxxxxEsc/gta-sa-coop-pack"), "validation", "https url rejected");
    Check(IsValidHttpUrl("http://example.com/coop"), "validation", "http url rejected");
    Check(!IsValidHttpUrl("javascript:alert(1)"), "validation", "javascript url accepted");
    Check(!IsValidHttpUrl("https://bad url.com"), "validation", "url with space accepted");
    Check(!IsValidHttpUrl("https://bad\"quote.com"), "validation", "url with quote accepted");

    Check(JsonEscape("a\"b\\c\n\t") == "a\\\"b\\\\c\\n\\t", "escape", "JsonEscape mismatch");
    std::string cyr = "\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2";  // 8 bytes, 4 chars
    Check(Utf8Truncate(cyr, 5).size() == 4, "utf8", "Utf8Truncate split a multi-byte char");

    // Sanity-check the JSON parser rejects malformed payloads.
    Check(!ParseJsonOk("{\"a\":1,,\"b\":2}"), "json-selftest", "double comma was accepted");
    Check(!ParseJsonOk("{\"a\":1,}"), "json-selftest", "trailing comma was accepted");
    Check(!ParseJsonOk("{\"a\":1,\"a\":2}"), "json-selftest", "duplicate key was accepted");
    Check(!ParseJsonOk("{\"a\":1} trailing"), "json-selftest", "trailing garbage was accepted");

    PresenceSnapshot snap = SampleSnapshot();
    AssertSetActivityMatches("set-activity", BuildSetActivityJson(snap, 4242, 7, false), snap, 4242, "7");
    AssertClearActivityMatches("clear-activity", BuildSetActivityJson(snap, 4242, 8, true), 4242, "8");
}

void TestHandshakeAndActivity() {
    OverlappedPipe pipe("discord-hs");
    std::string serverErr, receivedHandshake, receivedActivity;

    std::thread serverThread([&] {
        if (!pipe.Accept(3000, serverErr)) return;
        IpcOp op{};
        if (!pipe.ReadFrame(op, receivedHandshake, 3000, "handshake-read", serverErr)) return;
        if (op != IpcOp::Handshake) {
            serverErr = "handshake-read: expected Handshake opcode";
            return;
        }
        if (!pipe.WriteFrame(IpcOp::Frame, "{\"cmd\":\"DISPATCH\",\"evt\":\"READY\",\"data\":{}}", 3000, "ready-write",
                             serverErr))
            return;
        if (!pipe.ReadFrame(op, receivedActivity, 3000, "activity-read", serverErr)) return;
        if (op != IpcOp::Frame) {
            serverErr = "activity-read: expected Frame opcode";
            return;
        }
    });

    PresenceSnapshot snap = SampleSnapshot();
    DiscordIpcClient client(pipe.Name(), 50);
    client.StartIfNeeded();
    client.PushSnapshot(snap, true);

    bool connected = WaitForStatus(client, WorkerState::Connected, 3000);
    if (!connected) pipe.Cancel();
    serverThread.join();
    client.Stop();
    pipe.Close();

    Check(connected, "handshake-connect", "client did not reach Connected state");
    Check(serverErr.empty(), "handshake-server", serverErr);

    JsonValue hs = ParseJsonOrFail("handshake-json", receivedHandshake);
    Check(hs.AsObject("handshake-json", "root").size() == 2, "handshake-json", "expected 2 handshake keys");
    Check(hs.Require("handshake-json", "v").AsInt("handshake-json", "v") == 1, "handshake-json", "v != 1");
    Check(hs.Require("handshake-json", "client_id").AsString("handshake-json", "client_id") == snap.appId,
          "handshake-json", "client_id mismatch");

    AssertSetActivityMatches("activity-frame", receivedActivity, snap, GetCurrentProcessId(), "1");
}

void TestPingAndClear() {
    OverlappedPipe pipe("discord-ping");
    HANDLE pongEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    Check(pongEvent != nullptr, "ping-setup", "CreateEventA failed");

    const uint32_t delayBeforePingMs = 500;
    std::string serverErr, receivedHandshake, receivedActivity, receivedPong, receivedClear;
    IpcOp receivedCloseOp = IpcOp::Handshake;

    std::thread serverThread([&] {
        if (!pipe.Accept(3000, serverErr)) return;
        IpcOp op{};
        if (!pipe.ReadFrame(op, receivedHandshake, 3000, "handshake-read", serverErr)) return;
        if (!pipe.WriteFrame(IpcOp::Frame, "{\"cmd\":\"DISPATCH\",\"evt\":\"READY\",\"data\":{}}", 3000, "ready-write",
                             serverErr))
            return;
        if (!pipe.ReadFrame(op, receivedActivity, 3000, "activity-read", serverErr)) return;

        // Deliberately delay before sending PING to verify event-based sync (no sleep race).
        Sleep(delayBeforePingMs);
        if (!pipe.WriteFrame(IpcOp::Ping, "ping-payload", 3000, "ping-write", serverErr)) return;
        if (!pipe.ReadFrame(op, receivedPong, 3000, "pong-read", serverErr)) return;
        if (op != IpcOp::Pong || receivedPong != "ping-payload") {
            serverErr = "pong-read: missing or mismatched Pong";
            return;
        }
        SetEvent(pongEvent);

        if (!pipe.ReadFrame(op, receivedClear, 3000, "clear-read", serverErr)) return;
        if (op != IpcOp::Frame) {
            serverErr = "clear-read: expected Frame opcode for clear";
            return;
        }
        std::string closeBody;
        if (!pipe.ReadFrame(receivedCloseOp, closeBody, 3000, "close-read", serverErr)) return;
        if (receivedCloseOp != IpcOp::Close) {
            serverErr = "close-read: expected Close opcode";
            return;
        }
    });

    PresenceSnapshot snap = SampleSnapshot();
    DiscordIpcClient client(pipe.Name(), 50);
    client.StartIfNeeded();
    client.PushSnapshot(snap, true);

    bool connected = WaitForStatus(client, WorkerState::Connected, 3000);
    DWORD pongWait = connected ? WaitForSingleObject(pongEvent, 3000) : WAIT_TIMEOUT;
    bool disabled = false;
    if (pongWait == WAIT_OBJECT_0) {
        snap.enabled = false;
        client.PushSnapshot(snap, true);
        disabled = WaitForStatus(client, WorkerState::Disabled, 3000);
    }
    if (!connected || pongWait != WAIT_OBJECT_0 || !disabled) pipe.Cancel();
    serverThread.join();
    client.Stop();
    pipe.Close();
    CloseHandle(pongEvent);

    Check(connected, "ping-connect", "client did not reach Connected state");
    Check(pongWait == WAIT_OBJECT_0, "pong-wait", "timed out waiting for matching Pong event");
    Check(disabled, "clear-disable", "client did not reach Disabled state after clearing");
    Check(serverErr.empty(), "ping-server", serverErr);

    AssertSetActivityMatches("ping-activity-frame", receivedActivity, snap, GetCurrentProcessId(), "1");
    AssertClearActivityMatches("clear-frame", receivedClear, GetCurrentProcessId(), "2");
}

void TestRejection() {
    OverlappedPipe pipe("discord-reject");
    std::string serverErr, receivedHandshake;
    HANDLE rejectedSeen = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    Check(rejectedSeen != nullptr, "reject-setup", "CreateEventA failed");

    std::thread serverThread([&] {
        if (!pipe.Accept(3000, serverErr)) return;
        IpcOp op{};
        if (!pipe.ReadFrame(op, receivedHandshake, 3000, "reject-handshake-read", serverErr)) return;
        if (op != IpcOp::Handshake) {
            serverErr = "reject-handshake-read: expected Handshake opcode";
            return;
        }
        if (!pipe.WriteFrame(IpcOp::Close, "{\"code\":4000,\"message\":\"Invalid Client ID\"}", 3000,
                             "reject-close-write", serverErr))
            return;
        WaitForSingleObject(rejectedSeen, 3000);
    });

    DiscordIpcClient client(pipe.Name(), 50);
    PresenceSnapshot snap;
    snap.enabled = true;
    snap.appId = "999999999999999999";
    snap.details = "In Main Menu";
    client.StartIfNeeded();
    client.PushSnapshot(snap, true);

    bool rejected = WaitForStatus(client, WorkerState::Rejected, 3000);
    SetEvent(rejectedSeen);
    if (!rejected) pipe.Cancel();
    serverThread.join();
    client.Stop();
    pipe.Close();
    CloseHandle(rejectedSeen);

    Check(rejected, "reject-status", "client did not reach Rejected state");
    Check(serverErr.empty(), "reject-server", serverErr);
    JsonValue hs = ParseJsonOrFail("reject-handshake-json", receivedHandshake);
    Check(hs.Require("reject-handshake-json", "client_id").AsString("reject-handshake-json", "client_id") ==
              snap.appId,
          "reject-handshake-json", "client_id mismatch");
}

}  // namespace

int main(int argc, char** argv) {
    NativeCases cases(argc, argv);
    if (cases("serialization")) TestSerialization();
    if (cases("handshake-activity")) TestHandshakeAndActivity();
    if (cases("ping-clear")) TestPingAndClear();
    if (cases("rejection")) TestRejection();
    return cases.Result();
}
