#include "manoeuvre_search.h"

#include <queue>
#include <unordered_map>

namespace selfdrive::planning {
using namespace collision;
namespace {

constexpr float kMarginM = .15f, kComfortM = .5f;   // to anything solid; closer than the second costs time
constexpr float kForwardMps = 5.f, kReverseMps = 4.f, kShiftSec = 1.f, kSteerSec = .06f, kNearSec = .15f;
constexpr float kGoalSideM = 1.2f, kGoalTurnRad = .3f, kRunOutM = 10.f; // free road needed beyond the end
constexpr float kGuessMps = 5.f, kTurnSec = .9f;      // per radian still to turn
constexpr float kGuessWeight = 1.3f;                 // over 1: a slightly longer way, found much sooner
constexpr int kMaxExpanded = 200000, kHeadings = 72, kSteers = 2;
constexpr float kNever = 1e30f;

using Entry = std::pair<float, int>;
using Queue = std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>>;

// Square grid around the car.
struct Grid {
    float cellM;
    int n = int(2.f * (kManoeuvreReachM + 10.f) / cellM);
    int Axis(float v) const { return int(std::floor(v / cellM)) + n / 2; }
    int At(Vec2 p) const {
        const int i = Axis(p.x), j = Axis(p.y);
        return i < 0 || j < 0 || i >= n || j >= n ? -1 : i * n + j;
    }
    // Cells whose centre is closer than `reach` to the box.
    template<class F> void Near(const Box2D& b, float reach, F f) const {
        const float ex = b.Radius({1, 0}) + reach, ey = b.Radius({0, 1}) + reach;
        for (int i = std::max(0, Axis(b.center.x - ex)); i <= std::min(n - 1, Axis(b.center.x + ex)); ++i)
            for (int j = std::max(0, Axis(b.center.y - ey)); j <= std::min(n - 1, Axis(b.center.y + ey)); ++j) {
                const Vec2 d = Vec2{(i - n / 2 + .5f) * cellM, (j - n / 2 + .5f) * cellM} - b.center;
                const Vec2 out{std::max(0.f, std::abs(Dot(d, b.right)) - b.half.x),
                               std::max(0.f, std::abs(Dot(d, b.forward)) - b.half.y)};
                if (Length(out) < reach) f(i * n + j);
            }
    }
};

class Walls {
    const ManoeuvreProblem& problem_;
    Grid grid_{1.f};
    std::vector<std::vector<int>> cells_{size_t(grid_.n) * grid_.n};
    std::vector<float> allowed_; // gap owed to each box: one touching at the start may not come closer
public:
    explicit Walls(const ManoeuvreProblem& p) : problem_(p) {
        const float reach = std::hypot(std::abs(p.car.center.x) + p.car.half.x, std::abs(p.car.center.y) + p.car.half.y) +
                            kComfortM + .75f;
        const auto car = MakeFootprint(p.car, {}, p.headingRad, 0.f);
        for (size_t i = 0; i < p.boxes.size(); ++i) {
            allowed_.push_back(AllowedGap(car.Gap(p.boxes[i]), kMarginM));
            grid_.Near(p.boxes[i], reach, [&](int cell) { cells_[cell].push_back(int(i)); });
        }
    }
    // Free space around the pose up to kComfortM, or negative when it hits something or leaves the searched area.
    float Clear(Vec2 at, float heading) const {
        const int cell = grid_.At(at);
        if (cell < 0 || Length(at) > kManoeuvreReachM) return -1.f;
        const auto car = MakeFootprint(problem_.car, at, heading, 0.f);
        float best = kComfortM;
        for (int i : cells_[cell]) {
            const float gap = car.Gap(problem_.boxes[i]);
            if (gap < allowed_[i]) return -1.f;
            best = std::min(best, std::max(0.f, gap));
        }
        return best;
    }
};

// Time to a goal round the obstacles for something as wide as the car that can turn on the spot, and part of the time
// to turn to the lane there. Without the second the search tries every heading all the way.
class Guess {
    const ManoeuvreProblem& problem_;
    Grid grid_{.5f};
    std::vector<float> seconds_ = std::vector<float>(size_t(grid_.n) * grid_.n, kNever);
    std::vector<uint8_t> goal_ = std::vector<uint8_t>(seconds_.size()); // the one reached soonest
public:
    explicit Guess(const ManoeuvreProblem& p) : problem_(p) {
        std::vector<char> wall(seconds_.size());
        for (const auto& b : p.boxes)
            grid_.Near(b, std::max(.3f, p.car.half.x - .1f), [&](int cell) { wall[cell] = 1; });
        Queue open;
        auto reach = [&](int cell, float value, uint8_t goal) {
            if (wall[cell] || value >= seconds_[cell]) return;
            seconds_[cell] = value;
            goal_[cell] = goal;
            open.push({value, cell});
        };
        for (size_t i = 0; i < std::min<size_t>(p.goals.size(), 256); ++i) {
            const auto& g = p.goals[i];
            for (float s = 0.f; s <= g.lengthM; s += grid_.cellM) {
                const Vec2 at = g.start + g.axis * s;
                const int cell = grid_.At(at);
                if (cell >= 0 && Length(at) < kManoeuvreReachM - 1.f)
                    reach(cell, std::max(0.f, g.costSec - g.seconds * s / g.lengthM), uint8_t(i));
            }
        }
        while (!open.empty()) {
            const auto [value, cell] = open.top();
            open.pop();
            if (value > seconds_[cell]) continue;
            const int i = cell / grid_.n, j = cell % grid_.n;
            for (int a = -1; a <= 1; ++a)
                for (int b = -1; b <= 1; ++b) {
                    if ((!a && !b) || i + a < 0 || j + b < 0 || i + a >= grid_.n || j + b >= grid_.n) continue;
                    reach((i + a) * grid_.n + j + b, value + grid_.cellM * (a && b ? 1.41421f : 1.f) / kGuessMps,
                          goal_[cell]);
                }
        }
    }
    float At(Vec2 p, float heading) const {
        int cell = grid_.At(p);
        if (cell < 0) return kNever;
        float best = seconds_[cell];
        // The origin can be closer to a wall than the middle of the car ever is.
        if (best >= kNever)
            for (int middle = cell, a = -2; a <= 2; ++a)
                for (int b = -2; b <= 2; ++b) {
                    const int near = middle + a * grid_.n + b;
                    if (near >= 0 && near < int(seconds_.size()) && seconds_[near] < best) best = seconds_[cell = near];
                }
        if (best >= kNever) return kNever;
        const Vec2 axis = problem_.goals[goal_[cell]].axis;
        const float turn = std::acos(std::clamp(Dot(axis, HeadingDir(heading)), -1.f, 1.f));
        return best + turn * kTurnSec;
    }
};

struct Node {
    Vec2 p;       // model origin
    float h{}, g{};
    int parent = -1;
    int8_t gear{}, steer{};
};

uint32_t Key(const Node& n) {
    const auto axis = [](float v) { return uint32_t((v + 100.f) * 2.f); };
    const auto turn = uint32_t(std::floor(WrapAngle(n.h) / kTau * kHeadings + kHeadings + .5f)) % kHeadings;
    return ((axis(n.p.x) * 400u + axis(n.p.y)) * kHeadings + turn) * 2u + (n.gear < 0);
}

} // namespace

std::optional<ManoeuvrePath> SearchManoeuvre(const ManoeuvreProblem& problem, const std::atomic<bool>* cancel) {
    if (problem.goals.empty()) return {};
    const Walls walls(problem);
    const Guess guess(problem);
    std::vector<Node> nodes{{{}, problem.headingRad}};
    std::unordered_map<uint32_t, float> seen;
    Queue open;
    open.push({0.f, 0});
    int goal = -1, expanded = 0;
    float goalCost = kNever;

    auto arrive = [&](int id) {
        const Node n = nodes[id];
        const Vec2 forward = HeadingDir(n.h);
        for (const auto& g : problem.goals) {
            const Vec2 d = n.p - g.start;
            const float along = Dot(d, g.axis);
            if (along < 0.f || along > g.lengthM || std::abs(Dot(d, RightOf(g.axis))) > kGoalSideM ||
                Dot(forward, g.axis) < std::cos(kGoalTurnRad)) continue;
            const float cost = n.g + std::max(0.f, g.costSec - g.seconds * along / g.lengthM);
            if (cost >= goalCost) continue;
            bool free = true;
            for (float ahead = 1.f; free && ahead <= kRunOutM; ahead += 1.f)
                free = walls.Clear(n.p + forward * ahead, n.h) >= 0.f;
            if (free) goalCost = cost, goal = id;
        }
    };

    while (!open.empty() && expanded < kMaxExpanded) {
        if ((expanded & 255) == 0 && cancel && *cancel) return {};
        const auto [f, id] = open.top();
        open.pop();
        if (f >= goalCost) break;
        const Node n = nodes[id];
        if (n.parent >= 0 && n.g > seen[Key(n)] + 1e-4f) continue;
        ++expanded;
        if (n.gear > 0) arrive(id);
        for (int gear : {1, -1}) {
            if (!n.gear && gear == problem.blockedGear) continue;
            for (int steer = -kSteers; steer <= kSteers; ++steer) {
                const float k = problem.maxCurvature * float(steer) / kSteers;
                Node m = n;
                float room = kComfortM;
                for (int half = 0; half < 2 && room >= 0.f; ++half) {
                    const float ds = gear * kManoeuvreStepM / 2.f;
                    const Vec2 axle = m.p + HeadingDir(m.h) * problem.rearAxleYM + HeadingDir(m.h + k * ds / 2.f) * ds;
                    m.h += k * ds;
                    m.p = axle - HeadingDir(m.h) * problem.rearAxleYM;
                    room = std::min(room, walls.Clear(m.p, m.h));
                }
                if (room < 0.f) continue;
                m.parent = id;
                m.gear = int8_t(gear);
                m.steer = int8_t(steer);
                m.g += kManoeuvreStepM / (gear > 0 ? kForwardMps : kReverseMps) + kSteerSec * std::abs(steer - n.steer) +
                       kNearSec * (kComfortM - room) + (n.gear && n.gear != gear ? kShiftSec : 0.f);
                const float left = guess.At(m.p, m.h);
                if (left >= kNever) continue;
                const auto [at, added] = seen.try_emplace(Key(m), m.g);
                if (!added) {
                    if (at->second <= m.g) continue;
                    at->second = m.g;
                }
                open.push({m.g + kGuessWeight * left, int(nodes.size())});
                nodes.push_back(m);
            }
        }
    }
    if (goal < 0) return {};
    ManoeuvrePath path;
    path.seconds = nodes[goal].g;
    path.expanded = expanded;
    for (int id = goal; id >= 0; id = nodes[id].parent) {
        const Node& n = nodes[id];
        path.points.push_back({n.p, WrapAngle(n.h), problem.maxCurvature * float(n.steer) / kSteers, n.gear < 0});
    }
    std::reverse(path.points.begin(), path.points.end());
    return path;
}

} // namespace selfdrive::planning
