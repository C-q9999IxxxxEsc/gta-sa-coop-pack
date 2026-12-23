// Offline pipe adapter for the 32-bit native planner. No I/O or timing in the algorithm itself.
#include "path_generation.h"
#include "ride_packet.h"

#include <chrono>
#include <cstdio>
#include <fcntl.h>
#include <io.h>
#include <stdexcept>
#include <type_traits>

namespace {
using namespace selfdrive::planning;

template<class T> void Write(T value) { std::fwrite(&value, sizeof(value), 1, stdout); }

void Run(RideReader in) {
    if (in.Get<uint32_t>() != 6) throw std::runtime_error("unsupported packet version");
    const bool local = in.Get<uint8_t>() != 0;
    GenerationConfig cfg;
    for (auto* field : {&cfg.previewSeconds, &cfg.minPreviewM, &cfg.maxPreviewM, &cfg.spacingM, &cfg.steerRateRadS,
                        &cfg.turnDegrees[0], &cfg.turnDegrees[1], &cfg.turnDegrees[2], &cfg.turnDegrees[3],
                        &cfg.shiftDegrees[0], &cfg.shiftDegrees[1], &cfg.avoidDegrees,
                        &cfg.clearanceM, &cfg.roadsideM, &cfg.localPreviewM})
        if (auto overrideValue = in.Optional<float>()) *field = *overrideValue;
    const auto world = in.World();
    if (in.left) throw std::runtime_error("unexpected frame bytes");
    const auto start = std::chrono::steady_clock::now();
    Lattice lattice;
    if (local) lattice=BuildLattice(world,cfg);
    else lattice.paths=GeneratePaths(world,cfg);
    const auto& paths=lattice.paths;
    const auto duration = std::chrono::steady_clock::now() - start;
    Write(world.frame);
    Write(std::chrono::duration<float, std::micro>(duration).count());
    Write(uint32_t(paths.size()));
    static_assert(sizeof(PathPoint) == 6*4);
    for (const auto& p : paths) {
        Write(static_cast<int>(p.id.family));
        Write(p.id.maneuver);
        Write(p.lateralOffsetM);
        Write(p.maxAbsCurvaturePerM);
        Write(p.staticGapM);
        Write(p.trafficGapM);
        Write(uint8_t(p.trafficOverlap));
        Write(uint32_t(p.points.size()));
        std::fwrite(p.points.data(), sizeof(PathPoint), p.points.size(), stdout);
    }
    if (local) {
        static_assert(sizeof(LatticeNode)==12 && sizeof(LatticeEdge)==12);
        Write(uint32_t(lattice.nodes.size()));
        Write(uint32_t(lattice.edges.size()));
        Write(uint32_t(lattice.obstacles.size()));
        for (auto node : lattice.nodes) Write(node);
        for (auto edge : lattice.edges) Write(edge);
        for (const auto& box : lattice.obstacles) Write(box.center), Write(box.half), Write(box.yaw);
    }
    std::fflush(stdout);
}
} // namespace

int main() try {
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    uint32_t size;
    while (std::fread(&size, sizeof(size), 1, stdin)) {
        if (!size || size > 16 * 1024 * 1024) throw std::runtime_error("bad packet length");
        std::vector<char> packet(size);
        if (std::fread(packet.data(), 1, size, stdin) != size) throw std::runtime_error("short packet");
        Run({packet.data(), size});
    }
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "ride_paths: %s\n", e.what());
    return 1;
}
