#pragma once
// The whole road map, read once from the installed nodes*.dat, and a table of the time from every directed road segment
// to one pin. A route is read out of the table instead of searched for, so it can use roads the game has not loaded and
// never ends early because of them. No GTA memory reads.
#include <array>
#include <cstdint>
#include <istream>
#include <memory>
#include <unordered_map>
#include <vector>

#include "features/waypoint/GpsLogic.h"
#include "features/waypoint/RoadClosures.h"

namespace coop::gps::logic {

class RoadMap final : public IRoadGraph {
public:
    // The 64 exterior areas from gta3.img (VER2). False when one is missing or malformed.
    static bool Read(std::istream& img, RoadMap& out);
    // Areas as the files hold them: vehicle nodes in id order, with their links.
    void Add(const RoadNodeInfo& node, const std::vector<RoadLink>& links);

    bool GetNode(uint32_t addr, RoadNodeInfo& out) const override;
    size_t GetLinks(uint32_t addr, RoadLink* out, size_t cap) const override;
    void ForEachLoadedNode(void (*cb)(const RoadNodeInfo& node, void* ctx), void* ctx) const override;

    size_t AreaSize(uint32_t area) const { return area < areas_.size() ? areas_[area].size() : 0u; }

private:
    friend class RoadNetwork;
    struct Node {
        RoadNodeInfo info;
        uint32_t first = 0, count = 0;  // in links_
    };
    int Index(uint32_t addr) const;

    std::vector<Node> nodes_;
    std::vector<RoadLink> links_;
    std::array<std::vector<int>, node_flags::kExteriorAreaCount> areas_;  // node id -> index in nodes_
};

struct RouteTable {
    uint32_t goal = kNoNode;
    std::vector<float> seconds;  // per segment, from its start to the goal
    std::vector<int> next;       // the segment after it, -1 at the goal
    std::vector<float> cost;     // per segment, to drive it when it is open
    std::vector<int> crossing;   // the closed line across it, -1 for none
};

// Immutable after construction: tables may be built from it on another thread.
class RoadNetwork {
public:
    explicit RoadNetwork(RoadMap map);

    const RoadMap& Map() const { return map_; }
    size_t Segments() const { return segments_.size(); }

    // A route goes through a closed line only when no other way leads to the goal.
    RouteTable Build(uint32_t goal, const RoadState& state = {}) const;

    // Per node of the map: no ambient traffic, as in the game after its scripts' switches.
    std::vector<uint8_t> SwitchedOff(const RoadState& state) const;

    // The segment the route goes on from: `segment` or one after it while the car follows them, another only when that
    // saves kSwitchSeconds. This is the one place that keeps a route stable. -1 for none.
    int Locate(const RouteTable& table, int segment, const game::CVector& from, float headingRad) const;

    // The route from a segment to the table's goal, up to the first closed line. `to` is the pin itself.
    PlannedRoute Route(const RouteTable& table, int segment, const game::CVector& from, game::CVector2D to) const;

private:
    struct Segment {
        int a = 0, b = 0;            // nodes
        uint32_t link = 0;           // in the map's links
        float length = 0, ux = 0, uy = 0;
        bool wrongWay = false;
    };
    struct Crossing {
        int segment = 0;
        float t = 0;  // share of the segment before the line
        Closure closure{};
    };
    struct At {
        float t = 0, off = 0;  // share of the segment passed; metres beside it, with a penalty for another deck
    };
    At Project(int segment, const game::CVector& from) const;
    float TurnSeconds(int from, int to) const;
    float SecondsFrom(const RouteTable& table, int segment, float t) const;
    int Nearest(const RouteTable& table, const game::CVector& from, float headingRad, float* seconds) const;

    RoadMap map_;
    std::vector<Segment> segments_;
    std::vector<uint32_t> inFirst_;  // segments into node i: in_[inFirst_[i]] .. in_[inFirst_[i + 1]]
    std::vector<int> in_;
    std::vector<Crossing> crossings_;
    std::unordered_map<int, std::vector<int>> grid_;  // 100 m cells
};

constexpr float kSwitchSeconds = 5.0f;

}  // namespace coop::gps::logic
