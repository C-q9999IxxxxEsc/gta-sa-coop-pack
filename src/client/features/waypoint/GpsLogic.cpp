#include "features/waypoint/GpsLogic.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <queue>

namespace coop::gps::logic {

float Dist(game::CVector2D a, game::CVector2D b) { return std::hypot(a.x - b.x, a.y - b.y); }

bool SameColour(const game::CRGBA& a, const game::CRGBA& b) {
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

bool KeepWhilePending(const RouteSlot& slot, game::CVector2D to) {
    return slot.on && slot.nodes.size() >= 2 && Dist(slot.target, to) <= kKeepWhilePending;
}

bool TrimOnRoute(RouteSlot& slot, drive::RoadPoint here) {
    if (slot.segment >= 0) return false;
    auto match = drive::MatchRoad(here, slot.nodes, 0, 16);
    if (match.distance > 32.f || slot.nodes.size() != slot.nodeAddrs.size()) return false;
    slot.nodes.erase(slot.nodes.begin(), slot.nodes.begin() + match.segment);
    slot.nodeAddrs.erase(slot.nodeAddrs.begin(), slot.nodeAddrs.begin() + match.segment);
    return true;
}

TargetChoice SelectWaypointTarget(bool localActive, game::CVector2D localPos, const game::CRGBA& localColour,
                                  bool partnerActive, game::CVector2D partnerPos, const game::CRGBA& partnerColour) {
    if (localActive) return {true, localPos, localColour};
    if (partnerActive) return {true, partnerPos, partnerColour};
    return {};
}

TargetChoice SelectQuestTarget(const TraceSample* traces, size_t count, int targetBlipHandle, game::CVector2D from) {
    TargetChoice out{};
    float best = 1e30f;
    for (size_t i = 0; i < count; ++i) {
        const TraceSample& t = traces[i];
        if (targetBlipHandle && (targetBlipHandle & 0xFFFF) == t.index &&
            t.counter == (uint16_t)(targetBlipHandle >> 16))
            continue;
        // tracked (in use) and not short-range, coordinate blip (type 4) shown on radar (display 2 or 3), no sprite
        if ((t.flags25 & 6) != 2 || ((t.bits26 >> 2) & 0xF) != 4 || !(t.bits26 & 2) || t.sprite != 0) continue;
        float d = Dist(t.worldPos, from);
        if (d < best) {
            best = d;
            out = {true, t.worldPos, kYellow};
        }
    }
    return out;
}

bool IsRouteUrgent(const RouteSlot& slot, game::CVector2D to, const game::CRGBA& colour, drive::RoadPoint here) {
    if (!slot.on || slot.nodes.size() < 2) return true;
    if (Dist(to, slot.target) > kTargetMoveThreshold || !SameColour(slot.colour, colour)) return true;
    auto match = drive::MatchRoad(here, slot.nodes, 0, 16);
    return match.distance > slot.offAtSearch + kOffRouteMargin ||
           std::fabs(match.point.z - here.z) > drive::kDeckTolerance;
}

bool ShouldSearchNow(const RouteSlot& slot, game::CVector2D to, const game::CRGBA& colour, drive::RoadPoint here,
                     uint64_t nowMs) {
    bool urgent = IsRouteUrgent(slot, to, colour, here);
    if (urgent && slot.searchMs == 0) return true;
    uint64_t interval = urgent ? kUrgentIntervalMs : kNormalIntervalMs;
    return nowMs >= slot.searchMs && (nowMs - slot.searchMs) >= interval;
}

SlotKind PickSearchSlot(const RouteSlot& quest, bool hasQuest, game::CVector2D questPos, const game::CRGBA& questColour,
                        const RouteSlot& waypoint, bool hasWp, game::CVector2D wpPos, const game::CRGBA& wpColour,
                        drive::RoadPoint here, uint64_t nowMs) {
    bool qDue = hasQuest && ShouldSearchNow(quest, questPos, questColour, here, nowMs);
    bool wDue = hasWp && ShouldSearchNow(waypoint, wpPos, wpColour, here, nowMs);
    if (!qDue && !wDue) return SlotKind::None;
    if (qDue && !wDue) return SlotKind::Quest;
    if (wDue && !qDue) return SlotKind::Waypoint;
    return waypoint.searchMs <= quest.searchMs ? SlotKind::Waypoint : SlotKind::Quest;
}

RequestRect ComputeRequestRect(game::CVector2D from, const game::CVector2D* targets, size_t count) {
    float minX = from.x, maxX = from.x, minY = from.y, maxY = from.y;
    for (size_t i = 0; i < count; ++i) {
        minX = std::min(minX, targets[i].x);
        maxX = std::max(maxX, targets[i].x);
        minY = std::min(minY, targets[i].y);
        maxY = std::max(maxY, targets[i].y);
    }
    return {
        std::max(minX, from.x - kAhead) - kMargin,
        std::min(maxX, from.x + kAhead) + kMargin,
        std::max(minY, from.y - kAhead) - kMargin,
        std::min(maxY, from.y + kAhead) + kMargin,
    };
}

bool RectEqual(const RequestRect& a, const RequestRect& b) {
    return std::memcmp(&a, &b, sizeof(RequestRect)) == 0;
}

bool RectMoved(const RequestRect& a, const RequestRect& b, float eps) {
    return std::fabs(a.minX - b.minX) >= eps || std::fabs(a.maxX - b.maxX) >= eps ||
           std::fabs(a.minY - b.minY) >= eps || std::fabs(a.maxY - b.maxY) >= eps;
}

bool CanModifyNodeRequest(bool enginePending, bool ourRequested, const RequestRect& engineRect,
                          const RequestRect& ourRect) {
    if (!enginePending) return true;
    return ourRequested && RectEqual(engineRect, ourRect);
}

DrawPlan PlanDraw(bool hasQuestNodes, bool hasWpNodes, float baseWidth) {
    if (hasQuestNodes && hasWpNodes) return {true, true, baseWidth * 1.2f, baseWidth * 0.75f};
    if (hasQuestNodes) return {true, false, baseWidth, 0.0f};
    if (hasWpNodes) return {false, true, 0.0f, baseWidth};
    return {};
}

bool StepWaypointArrival(ArrivalTracker& tracker, const ArrivalInput& in) {
    if (!in.hasLocalWaypoint || in.localBlipHandle == 0) {
        tracker.Reset();
        return false;
    }

    bool changed = !tracker.tracking || tracker.handle != in.localBlipHandle || Dist(tracker.wpPos, in.wpPos) > 2.0f;
    if (changed) {
        tracker.Reset();
        tracker.tracking = true;
        tracker.handle = in.localBlipHandle;
        tracker.wpPos = in.wpPos;
    }

    if (in.menuActive || in.inCutscene || in.inInterior) return false;

    float radius = in.inVehicle ? kDrivingArrivalRadius : kOnFootArrivalRadius;
    float dist = Dist(in.playerPos, in.wpPos);

    if (!tracker.hasUnpaused) {
        tracker.hasUnpaused = true;
        tracker.unpausedMs = in.nowMs;
        tracker.anchorPos = in.playerPos;
        tracker.startDist = dist;
        tracker.armed = dist >= radius;
        return false;
    }

    bool gracePassed = in.nowMs >= tracker.unpausedMs && (in.nowMs - tracker.unpausedMs) >= kArrivalGraceMs;

    if (!tracker.armed) {
        if (dist >= radius + kRearmMargin) {
            tracker.armed = true;
            return false;
        }
        if (tracker.startDist > kImmediatePinRadius) {
            bool movedEnough = Dist(in.playerPos, tracker.anchorPos) >= kNearbyMoveMin;
            bool reachedCloser = dist <= std::min(radius, tracker.startDist * 0.5f);
            if (!in.otherLevel && gracePassed && movedEnough && reachedCloser) {
                tracker.Reset();
                return true;
            }
        }
        return false;
    }

    if (!in.otherLevel && gracePassed && dist <= radius) {
        tracker.Reset();
        return true;
    }
    return false;
}

bool IsParkingNode(uint32_t flags) {
    return ((flags >> node_flags::kBehaviourShift) & node_flags::kBehaviourMask) == node_flags::kBehaviourParking;
}

bool IsDeadEndNode(uint32_t flags) {
    return (flags & node_flags::kDeadEnd) != 0 || (flags & node_flags::kNumLinksMask) < 2u;
}

bool IsSwitchedOffNode(uint32_t flags) { return (flags & node_flags::kSwitchedOff) != 0; }

bool IsValidRoadNode(uint32_t area, uint32_t flags) {
    if (area >= node_flags::kExteriorAreaCount) return false;
    if ((flags & node_flags::kNumLinksMask) == 0u) return false;
    if ((flags & node_flags::kWaterNode) != 0u) return false;
    if ((flags & node_flags::kRoadBlock) != 0u) return false;
    if (((flags >> node_flags::kTrafficLevelShift) & node_flags::kTrafficLevelMask) == 0u) return false;
    if (IsParkingNode(flags)) return false;
    return true;
}

bool IsPreferredRoadNode(uint32_t area, uint32_t flags) {
    return IsValidRoadNode(area, flags) && !IsDeadEndNode(flags) && !IsSwitchedOffNode(flags);
}

float RoadEdgeCostMultiplier(uint32_t toFlags) {
    if (IsParkingNode(toFlags)) return 8.0f;
    if (IsDeadEndNode(toFlags)) return 4.0f;
    if (IsSwitchedOffNode(toFlags)) return 2.5f;
    uint32_t trafficLevel = (toFlags >> node_flags::kTrafficLevelShift) & node_flags::kTrafficLevelMask;
    if (trafficLevel == node_flags::kTrafficLevelHighway) return 0.9f;
    return 1.0f;
}

float RoadLinkCostMultiplier(uint32_t toFlags, const RoadLink& link) {
    float mult = RoadEdgeCostMultiplier(toFlags);
    // Strongly avoid going the wrong way down a one-way carriageway / freeway (verified via CCarPathLink +0x0B).
    if (link.lanesForward == 0u && link.lanesOpposite > 0u) {
        mult *= 16.0f;
    }
    return mult;
}

// Verified against GTA SA 1.0 US CCarPathLink::OneWayLaneOffset (0x44DB00):
// Returns recommended right-hand lateral offset (meters) from road node centerline.
float ComputeRoadLaneOffset(uint8_t lanesForward, uint8_t lanesOpposite, uint8_t medianWidth) {
    constexpr float kLaneWidth = 4.2f;
    if (lanesForward == 0u) return 0.0f;
    if (lanesOpposite == 0u) {
        // One-way carriageway: 0x44DB0B returns (0.5 - 0.5 * N) for leftmost lane.
        // Pick center-right forward lane: 1-lane -> 0.0 m, 2-lane -> +2.1 m, 3-lane -> 0.0 m.
        float leftmostUnits = 0.5f - 0.5f * static_cast<float>(lanesForward);
        float chosenLaneIdx = static_cast<float>(lanesForward / 2u);
        return std::clamp((leftmostUnits + chosenLaneIdx) * kLaneWidth, -2.2f, 2.5f);
    }
    // Two-way road: 0x44DB46 returns medianWidth * (1/86.4) + 0.5 lane units for inner forward lane.
    float units = static_cast<float>(medianWidth) * (1.0f / 86.4f) + 0.5f;
    return std::clamp(units * kLaneWidth, 1.8f, 4.0f);
}

uint32_t SelectStartRoadNode(const IRoadGraph& graph, const game::CVector& from) {
    struct Ctx {
        game::CVector from;
        const IRoadGraph& graph;
        uint32_t mainClean = kNoNode, mainDrivable = kNoNode, mainAny = kNoNode, fallbackAny = kNoNode;
        float mainCleanD = 1e30f, mainDrivableD = 1e30f, mainAnyD = 1e30f, fallbackAnyD = 1e30f;
    } ctx{from, graph};

    graph.ForEachLoadedNode(
        [](const RoadNodeInfo& node, void* raw) {
            auto& c = *static_cast<Ctx*>(raw);
            uint32_t area = node.addr & 0xFFFFu;
            if (!IsValidRoadNode(area, node.flags)) return;
            float xy = std::hypot(node.pos.x - c.from.x, node.pos.y - c.from.y);
            float dz = std::fabs(node.pos.z - c.from.z);
            float d = xy + 3.f * dz;
            // Compare nearby links at the car, not just their (possibly sparse or sloped)
            // endpoints. A clean arterial above a quiet access road must not win its 20 m bonus.
            if (xy < 50.f && node.floodFill == node_flags::kMainRoadFloodFill) {
                if (dz > drive::kDeckTolerance) d += 40.f;
                RoadLink links[16];
                size_t count = c.graph.GetLinks(node.addr, links, 16);
                for (size_t i = 0; i < count; ++i) {
                    RoadNodeInfo next;
                    if (!c.graph.GetNode(links[i].to, next) || next.floodFill != node.floodFill ||
                        !IsValidRoadNode(next.addr & 0xFFFFu, next.flags)) continue;
                    auto at = drive::Project({c.from.x, c.from.y, c.from.z}, {node.pos.x, node.pos.y, node.pos.z},
                                             {next.pos.x, next.pos.y, next.pos.z});
                    float height = std::fabs(at.z - c.from.z);
                    if (height <= drive::kDeckTolerance)
                        d = std::min(d, std::hypot(at.x - c.from.x, at.y - c.from.y) + 3.f * height + xy * .1f);
                }
            }
            if (node.floodFill == node_flags::kMainRoadFloodFill) {
                if (!IsDeadEndNode(node.flags) && !IsSwitchedOffNode(node.flags) && d < c.mainCleanD) {
                    c.mainCleanD = d;
                    c.mainClean = node.addr;
                }
                if (!IsDeadEndNode(node.flags) && d < c.mainDrivableD) {
                    c.mainDrivableD = d;
                    c.mainDrivable = node.addr;
                }
                if (d < c.mainAnyD) {
                    c.mainAnyD = d;
                    c.mainAny = node.addr;
                }
            }
            if (d < c.fallbackAnyD) {
                c.fallbackAnyD = d;
                c.fallbackAny = node.addr;
            }
        },
        &ctx);

    if (ctx.mainDrivable != kNoNode && ctx.mainDrivableD <= 500.0f) {
        if (ctx.mainClean != kNoNode && ctx.mainCleanD <= ctx.mainDrivableD + 20.0f) return ctx.mainClean;
        return ctx.mainDrivable;
    }
    if (ctx.mainAny != kNoNode && ctx.mainAnyD <= 500.0f) return ctx.mainAny;
    if (ctx.mainClean != kNoNode) return ctx.mainClean;
    if (ctx.mainDrivable != kNoNode) return ctx.mainDrivable;
    if (ctx.mainAny != kNoNode) return ctx.mainAny;
    return ctx.fallbackAny;
}

uint32_t SelectTargetRoadNode(const IRoadGraph& graph, game::CVector2D to, uint8_t floodFill, float* outDist) {
    struct Ctx {
        game::CVector2D to;
        uint8_t fill;
        uint32_t pref = kNoNode, driv = kNoNode, any = kNoNode;
        float prefD = 1e30f, drivD = 1e30f, anyD = 1e30f;
    } ctx{to, floodFill};

    graph.ForEachLoadedNode(
        [](const RoadNodeInfo& node, void* raw) {
            auto& c = *static_cast<Ctx*>(raw);
            uint32_t area = node.addr & 0xFFFFu;
            if (node.floodFill != c.fill || !IsValidRoadNode(area, node.flags)) return;
            float d = Dist({node.pos.x, node.pos.y}, c.to);
            if (!IsDeadEndNode(node.flags) && !IsSwitchedOffNode(node.flags) && d < c.prefD) {
                c.prefD = d;
                c.pref = node.addr;
            }
            if (!IsDeadEndNode(node.flags) && d < c.drivD) {
                c.drivD = d;
                c.driv = node.addr;
            }
            if (d < c.anyD) {
                c.anyD = d;
                c.any = node.addr;
            }
        },
        &ctx);

    uint32_t chosen = kNoNode;
    float chosenD = 1e30f;
    // Allow quiet/cul-de-sac/dirt road targets when placed closer to them than to the nearest main arterial.
    // Map pins have no altitude. A pin directly on a ramp should beat a nearby
    // arterial at a different elevation even inside the usual 25 m preference.
    RoadNodeInfo quiet, arterial;
    bool onRamp = ctx.drivD <= 10.f && ctx.drivD < ctx.prefD &&
                  graph.GetNode(ctx.driv, quiet) && graph.GetNode(ctx.pref, arterial) &&
                  std::fabs(quiet.pos.z - arterial.pos.z) > drive::kDeckTolerance;
    if (ctx.driv != kNoNode && ctx.drivD <= 85.0f && (onRamp || ctx.pref == kNoNode || ctx.drivD + 25.0f < ctx.prefD)) {
        chosen = ctx.driv;
        chosenD = ctx.drivD;
    } else if (ctx.pref != kNoNode) {
        chosen = ctx.pref;
        chosenD = ctx.prefD;
    } else if (ctx.driv != kNoNode) {
        chosen = ctx.driv;
        chosenD = ctx.drivD;
    } else {
        chosen = ctx.any;
        chosenD = ctx.anyD;
    }
    // Also allow reaching the end of a dead-end spur/cul-de-sac when the marker sits right on it.
    if (ctx.any != kNoNode && ctx.anyD <= 45.0f && ctx.anyD + 35.0f < chosenD) {
        chosen = ctx.any;
        chosenD = ctx.anyD;
    }
    if (outDist) *outDist = chosenD;
    return chosen;
}

namespace {

struct VisitedNode {
    uint32_t addr = kNoNode;
    game::CVector2D pos{};
    float g = 1e30f;
    int32_t parent = -1;
    uint32_t flags = 0;
    bool closed = false;
    float z = 0;
};

struct AddrMap {
    struct Entry {
        uint32_t key = kNoNode;
        int32_t idx = -1;
    };
    std::vector<Entry> table;
    uint32_t mask = 0;

    explicit AddrMap(size_t expectedNodes) {
        size_t cap = 1024u;
        while (cap < expectedNodes * 4u) cap <<= 1u;
        table.assign(cap, {});
        mask = static_cast<uint32_t>(cap - 1u);
    }

    static uint32_t Hash(uint32_t k) {
        k ^= k >> 16;
        k *= 0x7feb352du;
        k ^= k >> 15;
        k *= 0x846ca68bu;
        k ^= k >> 16;
        return k;
    }

    int32_t Find(uint32_t key) const {
        uint32_t slot = Hash(key) & mask;
        for (size_t probes = 0; probes < table.size(); ++probes) {
            const Entry& e = table[slot];
            if (e.idx < 0) return -1;
            if (e.key == key) return e.idx;
            slot = (slot + 1u) & mask;
        }
        return -1;
    }

    void Insert(uint32_t key, int32_t idx) {
        uint32_t slot = Hash(key) & mask;
        for (size_t probes = 0; probes < table.size(); ++probes) {
            Entry& e = table[slot];
            if (e.idx < 0 || e.key == key) {
                e.key = key;
                e.idx = idx;
                return;
            }
            slot = (slot + 1u) & mask;
        }
    }
};

struct HeapItem {
    float f = 0.0f;
    float g = 0.0f;
    int32_t idx = -1;
    bool operator>(const HeapItem& o) const { return f > o.f; }
};

}  // namespace

PlannedRoute PlanRoadRoute(const IRoadGraph& graph, const game::CVector& from, game::CVector2D to,
                           size_t maxExpansions) {
    PlannedRoute out{};
    if (maxExpansions == 0u) return out;

    uint32_t startAddr = SelectStartRoadNode(graph, from);
    if (startAddr == kNoNode) return out;
    RoadNodeInfo startInfo{};
    if (!graph.GetNode(startAddr, startInfo)) return out;
    if (!IsValidRoadNode(startAddr & 0xFFFFu, startInfo.flags)) return out;

    float endSnap = 1e30f;
    uint32_t endAddr = SelectTargetRoadNode(graph, to, startInfo.floodFill, &endSnap);
    bool hasExactGoal = (endAddr != kNoNode && endSnap <= kExactGoalSnapLimit);
    if (hasExactGoal && endAddr == startAddr) return out;

    game::CVector2D goalPos = to;
    if (hasExactGoal) {
        RoadNodeInfo endInfo{};
        if (graph.GetNode(endAddr, endInfo)) goalPos = {endInfo.pos.x, endInfo.pos.y};
    }

    // Admissible heuristic when exact goal is in loaded graph (min edge mult = 0.9);
    // slightly greedy toward target when pushing to loaded-area frontier.
    const float hWeight = hasExactGoal ? 0.9f : 1.05f;
    auto heuristic = [&](game::CVector2D p) { return Dist(p, goalPos) * hWeight; };

    std::vector<VisitedNode> visited;
    const size_t maxVisited = maxExpansions * 3u;
    visited.reserve(std::min<size_t>(maxVisited, 18000u));
    AddrMap indexByAddr(maxVisited);
    std::priority_queue<HeapItem, std::vector<HeapItem>, std::greater<HeapItem>> open;

    game::CVector2D startPos{startInfo.pos.x, startInfo.pos.y};
    visited.push_back({startAddr, startPos, 0.0f, -1, startInfo.flags, false, startInfo.pos.z});
    indexByAddr.Insert(startAddr, 0);
    open.push({heuristic(startPos), 0.0f, 0});

    float startDistToTarget = Dist(startPos, to);
    int32_t bestFrontierIdx = 0;
    float bestFrontierDist = startDistToTarget;
    int32_t bestCleanIdx = IsPreferredRoadNode(startAddr & 0xFFFFu, startInfo.flags) ? 0 : -1;
    float bestCleanDist = bestCleanIdx >= 0 ? startDistToTarget : 1e30f;

    int32_t goalIdx = -1;
    size_t expanded = 0;
    RoadLink links[16];

    while (!open.empty() && expanded < maxExpansions) {
        HeapItem top = open.top();
        open.pop();
        VisitedNode& curRef = visited[static_cast<size_t>(top.idx)];
        if (curRef.closed) continue;
        curRef.closed = true;
        const uint32_t curAddr = curRef.addr;
        const game::CVector2D curPos = curRef.pos;
        const float curG = curRef.g;
        const uint32_t curFlags = curRef.flags;
        ++expanded;

        float distToTarget = Dist(curPos, to);
        if (distToTarget < bestFrontierDist) {
            bestFrontierDist = distToTarget;
            bestFrontierIdx = top.idx;
        }
        if (IsPreferredRoadNode(curAddr & 0xFFFFu, curFlags) && distToTarget < bestCleanDist) {
            bestCleanDist = distToTarget;
            bestCleanIdx = top.idx;
        }

        if (hasExactGoal && curAddr == endAddr) {
            goalIdx = top.idx;
            break;
        }

        size_t linkCount = graph.GetLinks(curAddr, links, 16u);
        for (size_t k = 0; k < linkCount; ++k) {
            uint32_t nextAddr = links[k].to;
            uint32_t nextArea = nextAddr & 0xFFFFu;
            RoadNodeInfo nextInfo{};
            if (!graph.GetNode(nextAddr, nextInfo)) continue;
            if (nextInfo.floodFill != startInfo.floodFill) continue;
            if (!IsValidRoadNode(nextArea, nextInfo.flags)) continue;

            float step = std::max<float>(static_cast<float>(links[k].length), 1.0f);
            float ng = curG + step * RoadLinkCostMultiplier(nextInfo.flags, links[k]);
            int32_t nextIdx = indexByAddr.Find(nextAddr);
            if (nextIdx < 0) {
                if (visited.size() >= maxVisited) continue;
                nextIdx = static_cast<int32_t>(visited.size());
                game::CVector2D nextPos{nextInfo.pos.x, nextInfo.pos.y};
                visited.push_back({nextAddr, nextPos, ng, top.idx, nextInfo.flags, false, nextInfo.pos.z});
                indexByAddr.Insert(nextAddr, nextIdx);
                open.push({ng + heuristic(nextPos), ng, nextIdx});
            } else {
                VisitedNode& vn = visited[static_cast<size_t>(nextIdx)];
                if (!vn.closed && ng < vn.g) {
                    vn.g = ng;
                    vn.parent = top.idx;
                    open.push({ng + heuristic(vn.pos), ng, nextIdx});
                }
            }
        }
    }

    int32_t destIdx = -1;
    if (goalIdx >= 0) {
        destIdx = goalIdx;
        out.exactTarget = true;
    } else {
        int32_t chosen =
            (bestCleanIdx >= 0 && bestCleanDist <= bestFrontierDist + 80.0f) ? bestCleanIdx : bestFrontierIdx;
        if (chosen > 0 && Dist(visited[static_cast<size_t>(chosen)].pos, to) < startDistToTarget - 1.0f) {
            destIdx = chosen;
        }
    }

    if (destIdx <= 0) return out;

    // Reconstruct path from destIdx back to start (idx 0), then reverse.
    std::vector<int32_t> rev;
    rev.reserve(256u);
    for (int32_t cur = destIdx; cur >= 0 && rev.size() <= visited.size();
         cur = visited[static_cast<size_t>(cur)].parent) {
        rev.push_back(cur);
        if (cur == 0) break;
    }
    if (rev.size() < 2u || rev.back() != 0) return out;
    std::reverse(rev.begin(), rev.end());
    if (rev.size() > kMaxRouteNodes) rev.resize(kMaxRouteNodes);

    out.nodeAddrs.reserve(rev.size());
    out.positions.reserve(rev.size());
    for (int32_t idx : rev) {
        const VisitedNode& vn = visited[static_cast<size_t>(idx)];
        out.nodeAddrs.push_back(vn.addr);
        out.positions.push_back({vn.pos.x, vn.pos.y, vn.z});
    }

    // Populate per-segment lane metadata from each directed link along the chosen route.
    for (size_t i = 0; i + 1 < out.nodeAddrs.size(); ++i) {
        size_t n = graph.GetLinks(out.nodeAddrs[i], links, 16u);
        for (size_t k = 0; k < n; ++k) {
            if (links[k].to == out.nodeAddrs[i + 1]) {
                out.positions[i].laneOffset =
                    ComputeRoadLaneOffset(links[k].lanesForward, links[k].lanesOpposite, links[k].medianWidth);
                out.positions[i].forwardLanes = links[k].lanesForward;
                out.positions[i].oppositeLanes = links[k].lanesOpposite;
                break;
            }
        }
    }
    if (out.positions.size() >= 2) {
        auto& last = out.positions.back();
        const auto& prev = out.positions[out.positions.size() - 2];
        last.laneOffset = prev.laneOffset;
        last.forwardLanes = prev.forwardLanes;
        last.oppositeLanes = prev.oppositeLanes;
    }

    if (out.exactTarget) {
        out.reach = 1.0f;
    } else {
        float endDist = Dist(XY(out.positions.back()), to);
        out.reach = std::clamp(1.0f - endDist / std::max(startDistToTarget, 1.0f), 0.0f, 1.0f);
    }
    return out;
}

}  // namespace coop::gps::logic
