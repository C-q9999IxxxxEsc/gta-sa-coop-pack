#pragma once
// Common little-endian capture envelope. Each adapter supplies the header,
// transfer(IO&, Tick&) layout, pinned inputs and its own gameplay oracle.
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <deque>
#include <fstream>
#include <stdexcept>
#include <vector>

namespace trace {
constexpr size_t MaxTicks = 4096;

struct Checksum {
    uint32_t hash = 2166136261u;
    void add(const void* data, size_t n) {
        auto p = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < n; ++i) hash = (hash ^ p[i]) * 16777619u;
    }
};

struct Writer : Checksum {
    std::ofstream out;
    explicit Writer(const char* path) : out(path, std::ios::binary) {}
    void bytes(const void* data, size_t n) {
        out.write(static_cast<const char*>(data), n);
        add(data, n);
    }
    template<class T> void list(const std::vector<T>& items) {
        uint32_t size = items.size();
        bytes(&size, sizeof(size));
        if (size) bytes(items.data(), size * sizeof(T));
    }
};

struct Reader : Checksum {
    std::ifstream in;
    explicit Reader(const char* path) : in(path, std::ios::binary | std::ios::ate) {
        if (!in || in.tellg() > 64 * 1024 * 1024) throw std::runtime_error("missing or oversized capture");
        in.seekg(0);
    }
    void bytes(void* data, size_t n) {
        if (!in.read(static_cast<char*>(data), n)) throw std::runtime_error("incomplete capture");
        add(data, n);
    }
    template<class T> void list(std::vector<T>& items) {
        uint32_t size;
        bytes(&size, sizeof(size));
        if (size > 65536) throw std::runtime_error("oversized input list");
        items.resize(size);
        if (size) bytes(items.data(), size * sizeof(T));
    }
};

template<class Header, class Tick>
bool Save(const char* path, Header header, const std::vector<const Tick*>& ticks) {
    Writer w(path);
    header.count = ticks.size();
    w.bytes(&header, sizeof(header));
    for (auto tick : ticks) transfer(w, *tick);
    w.out.write(reinterpret_cast<const char*>(&w.hash), sizeof(w.hash));
    w.out.close();
    return bool(w.out);
}

template<class Tick, class Header>
std::vector<Tick> Read(const char* path, Header& header) {
    Reader r(path);
    r.bytes(&header, sizeof(header));
    if (std::memcmp(header.magic, Header{}.magic, 8) || !header.count || header.count > MaxTicks)
        throw std::runtime_error("unsupported capture or tick count");
    if (header.truncated) throw std::runtime_error("ring truncated; history incomplete");
    std::vector<Tick> ticks(header.count);
    for (auto& tick : ticks) transfer(r, tick);
    uint32_t hash;
    if (!r.in.read(reinterpret_cast<char*>(&hash), sizeof(hash)) || hash != r.hash || r.in.peek() != EOF)
        throw std::runtime_error("capture checksum or length mismatch");
    return ticks;
}

template<class Header, class Tick>
struct Ring {
    Header header;
    std::deque<Tick> ticks;

    template<class Frame, class Removable>
    Tick& Begin(const Frame& frame, Removable removable) {
        while (!ticks.empty() && (ticks.size() >= MaxTicks || frame.now - ticks.front().frame.now > 30000)) {
            auto it = std::find_if(ticks.begin(), ticks.end(), removable);
            if (it == ticks.end()) {
                if (ticks.size() < MaxTicks) break;
                it = ticks.begin(); // Even a malformed all-pinned stream stays bounded.
            }
            if (ticks.size() < MaxTicks && frame.now - it->frame.now <= 30000) break;
            header.truncated = 1;
            ticks.erase(it);
        }
        auto& tick = ticks.emplace_back();
        tick.frame = frame;
        return tick;
    }

    bool Flush(const char* path) const {
        std::vector<const Tick*> views;
        for (auto& tick : ticks) views.push_back(&tick);
        return Save(path, header, views);
    }
};

template<class Trace, class Removable, class Reproduces>
void Shrink(Trace& ticks, Removable removable, Reproduces reproduces) {
    for (size_t chunk = ticks.size(); chunk; chunk /= 2) {
        for (size_t i = 0; i < ticks.size();) {
            Trace candidate = ticks;
            auto first = candidate.begin() + i;
            auto last = candidate.begin() + std::min(i + chunk, candidate.size());
            candidate.erase(std::remove_if(first, last, removable), last);
            if (candidate.size() < ticks.size()) {
                try {
                    if (reproduces(candidate)) {
                        ticks.swap(candidate);
                        continue;
                    }
                } catch (const std::runtime_error&) {} // Missing inputs invalidate the trial.
            }
            i += chunk;
        }
    }
}
}  // namespace trace
