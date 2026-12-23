#include "recorder.h"

#include <windows.h>
#include <cstring>
#include <type_traits>

namespace selfdrive {
namespace {
using namespace planning;

constexpr uint32_t kContinuousRide = 4;

// RIDELOGB (version 11, laid out as 10; a player driver's command now reaches the wheels in full): little-endian, length-prefixed replans. The Python importer owns
// formatting and analysis. Only plain numeric arrays go through block copies.
struct Writer {
    std::vector<char>& data;
    void Block(const void* ptr, size_t size) {
        if (!size) return;
        const auto* start = static_cast<const char*>(ptr);
        data.insert(data.end(), start, start + size);
    }
    template<class... T> void Put(const T&... values) {
        static_assert((std::is_trivially_copyable_v<T> && ...));
        (Block(&values, sizeof(values)), ...);
    }
    template<class T> void Count(const std::vector<T>& v) { Put(uint32_t(v.size())); }
    template<class T> void Array(const std::vector<T>& v) {
        static_assert(std::is_trivially_copyable_v<T>);
        Count(v);
        Block(v.data(), v.size() * sizeof(T));
    }
    void Shape(const Model& m) { Put(m.modelId, m.bounds.value_or(Bounds{})); }
    void Car(const Vehicle& v) {
        Put(v.handle);
        const auto& p = v.profile;
        Shape(p);
        Put(p.subclass, p.massKg, p.wheelbaseM.value_or(0), p.steeringLockRad.value_or(0),
            p.estimatedRadiusM.value_or(0), p.rearAxleYM.value_or(0), v.motion,
            v.steerRad, v.gas, v.brake, v.health, v.hasDriver, v.siren, v.status);
        const bool hasTransmission = p.engineAcceleration && p.engineInertia && p.gearCount;
        Put(hasTransmission, p.dragMultiplier.value_or(0), p.engineAcceleration.value_or(0),
            p.engineInertia.value_or(0), p.maxVelocityMps.value_or(0),
            p.maxReverseVelocityMps.value_or(0), p.brakeCoefficient.value_or(0),
            p.brakeBias.value_or(0), p.tractionMultiplier.value_or(0),
            p.tractionLoss.value_or(0), p.tractionBias.value_or(0),
            p.driveType.value_or(0), p.gearCount.value_or(0), p.boostMultiplier.value_or(0));
        for (const auto& gear : p.transmissionGears)
            Put(gear.maxVelocityMps, gear.changeUpMps, gear.changeDownMps);
        Put(v.gear, v.transmissionInertiaRatio, v.transmissionAccelSmooth, v.playerDriven);
    }
    void World(const WorldSnapshot& w) {
        static_assert(sizeof(Motion) == 76 && sizeof(Pose) == 52 && sizeof(SolidPart) == 28);
        Put(w.frame, w.coverage.vehiclesM, w.coverage.pedestriansM, w.coverage.objectsM,
            w.coverage.objectsAtCapacity);
        Car(w.ego);
        Count(w.vehicles);
        for (const auto& v : w.vehicles) Car(v);
        Count(w.pedestrians);
        for (const auto& p : w.pedestrians) {
            Put(p.handle);
            Shape(p.model);
            Put(p.motion, p.player);
        }
        Count(w.objects);
        for (const auto& o : w.objects) {
            Shape(o.model);
            Put(o.pose, o.entityType, o.collisionEnabled, bool(o.velocityMps));
            if (o.velocityMps) Put(*o.velocityMps);
            Put(bool(o.solids));
            if (o.solids) Array(*o.solids);
        }
        const auto& r = w.road;
        Put(r.routeVersion, r.target, r.reach, r.truncated, r.availableM.value_or(0), bool(r.match));
        if (r.match) Put(r.match->segmentIndex, r.match->projected, r.match->fraction,
                         r.match->distanceXYM, r.match->lateralM, r.match->elevationErrorM);
        Count(r.waypoints);
        for (const auto& n : r.waypoints) {
            Put(n.nodeId, n.position);
            Count(n.exits);
            for (const auto& link : n.exits) {
                Put(link.destinationId, link.end, link.linkId, link.lengthM,
                    link.direction.value_or(Vec2{}), bool(link.lanes));
                if (link.lanes) {
                    Count(*link.lanes);
                    for (const auto& l : *link.lanes) Put(l.index, l.direction, l.anchor, l.offsetM);
                }
            }
        }
    }
    void Decision(const PlannerRuntimeState& state, const PlannerRuntimeOutput& out,
                  const Config& settings) {
        const auto& g = out.recordedPath;
        const auto& t = out.recordedTrajectory;
        const auto& p = out.recordedPredict;
        const auto& s = settings.planner;
        Put(state.lastModeHurry, s.replanIntervalMs, settings.arrivalRadius,
            g.previewSeconds, g.localPreviewM, g.roadsideM, g.roadsideCandidateOffsetM,
            p.horizonSec, p.dtSec, p.maxRangeM, t.horizonSec, t.dtSec, t.desiredSpeedMps,
            t.comfortLatAccelMps2, t.maxLatAccelMps2, t.comfortBrakeMps2, t.emergencyBrakeMps2,
            t.maxAccelMps2, t.hardVehicleMarginM, t.hardPedMarginM, t.wProgress,
            s.followCrossTrackGain, s.followHeadingGain, s.followSpeedKp, t.hardPredictedCollisions,
            t.hardStaticObstacles,
            t.hardTrackingCutoff, t.maxTrackingErrorM, t.previousTailPenalty, t.wLane,
            t.softDynamicBufferM, t.wDynamicRisk, t.wComfort, t.wSpeed, t.wStaticBuffer);
        static_assert(sizeof(PredictedPose) == 36 && sizeof(TrajectorySample) == 48);
        Count(out.recordedPrediction.actors);
        for (const auto& actor : out.recordedPrediction.actors) {
            Put(actor.kind, actor.handle, actor.modelId);
            Count(actor.modes);
            for (const auto& mode : actor.modes) {
                Put(mode.flags, mode.probability);
                Array(mode.samples);
            }
        }
        const auto& plan = state.plan;
        Put(plan.status, plan.selectedIndex);
        Count(plan.candidates);
        for (const auto& c : plan.candidates) {
            const auto& a = c.trajectory;
            const auto& f = c.feasibility;
            const auto& cost = c.score;
            Put(0, 0, 0, // retired GPS spline ids, kept for the RIDELOG9 layout
                a.remainingPathClearM,
                cost.trackingCost, cost.previousTailCost);
            // Same fields and sample order as ride_trajectories.EvalCand.
            Put(a.pathId.family, a.pathId.maneuver, a.profile, a.lateralOffsetM, a.targetSpeedMps,
                a.maxTrackingErrorM, a.skiddingSteps, f.violations, f.minStaticClearanceM,
                f.minDynamicClearanceM, f.minUncClearanceM, f.firstStaticCollisionS,
                f.firstDynamicCollisionS, f.conflictActorHandle, f.conflictActorKind, f.terminalBrakeMarginM,
                cost.progressCost, cost.speedCost, cost.laneCost, cost.comfortCost,
                cost.staticBufferCost, cost.dynamicRiskCost, cost.totalCost);
            Array(a.samples);
        }
    }
};

bool Save(std::wstring& file, const std::vector<char>& record) {
    const bool first = file.empty();
    if (first) {
        wchar_t temp[MAX_PATH]{};
        const auto n = GetTempPathW(MAX_PATH, temp);
        if (!n || n >= MAX_PATH) return false;
        std::wstring dir = std::wstring(temp) + L"SelfDriving";
        if (!CreateDirectoryW(dir.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return false;
        FILETIME ft{};
        GetSystemTimeAsFileTime(&ft);
        static uint64_t lastName{};
        const uint64_t stamp = (uint64_t(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
        lastName = stamp > lastName ? stamp : lastName + 1;
        file = dir + L"\\" + std::to_wstring(lastName) + L"-" + std::to_wstring(GetCurrentProcessId()) + L".ride";
    }
    HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                           first ? CREATE_NEW : OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER start{};
    bool ok = SetFilePointerEx(h, {}, &start, FILE_END);
    if (ok) {
        DWORD written{};
        ok = WriteFile(h, record.data(), DWORD(record.size()), &written, nullptr) && written == record.size();
        // Leave the previous complete replans readable even if the disk fills up.
        if (!ok && SetFilePointerEx(h, start, nullptr, FILE_BEGIN)) SetEndOfFile(h);
    }
    CloseHandle(h);
    if (!ok && first) DeleteFileW(file.c_str());
    return ok;
}
} // namespace

void RideRecorder::Arm(size_t maxBytes) {
    if (!Enabled()) maxFileBytes = remainingBytes = maxBytes;
}

const char* RideRecorder::TakeError() {
    const char* message = error;
    error = nullptr;
    return message;
}

void RideRecorder::Append(const std::vector<char>& record) {
    if (record.size() > remainingBytes) error = "DRIVE LOG STOPPED - SIZE LIMIT";
    else if (!Save(file, record)) error = "DRIVE LOG STOPPED - WRITE FAILED";
    else {
        remainingBytes -= record.size();
        if (remainingBytes) return;
        error = "DRIVE LOG STOPPED - SIZE LIMIT";
    }
    remainingBytes = 0;
    lastTick.reset();
    file.clear();
}

void RideRecorder::Pause() {
    if (!Recording()) return;
    // A zero-size replan marks a break in planner control. Flush commands
    // since the last snapshot without fabricating a world for the hold.
    std::vector<char> tail;
    Writer w{tail};
    w.Put(uint32_t{0});
    w.Array(ticks);
    ticks.clear();
    Append(tail);
    lastTick.reset();
}

void RideRecorder::EndTrip() {
    Pause();
    file.clear();
    if (Enabled()) remainingBytes = maxFileBytes;
}

void RideRecorder::Stop() {
    Pause();
    remainingBytes = 0;
    file.clear();
}

void RideRecorder::Observe(uint32_t now, float speed, const Config& settings,
                            const PlannerRuntimeState& planner, const PlannerRuntimeOutput& planned,
                            const WhiskerReadings& rays, const PlannerStepResult& res) {
    if (!Enabled() || planner.history.empty()) return;
    if (lastTick && now == *lastTick) return;
    if (lastTick && now < *lastTick) { Stop(); return; }
    if (lastTick && now - *lastTick > 1000) Pause();
    if (!Enabled() || (!planned.replanned && !Recording())) return;
    lastTick = now;

    // Include the control ticks between two replans.
    Writer{ticks}.Put(now, speed, planned.targetSpeedMps, float(planned.control.steerRad),
        float(planned.control.gas), float(planned.control.brake), planned.control.handbrake,
        planned.lateralErrorM, planned.headingErrorRad, planned.planExpired,
        rays.frontLeftOuterDist, rays.frontLeftInnerDist, rays.frontCenterDist,
        rays.frontRightInnerDist, rays.frontRightOuterDist, rays.rearLeftDist, rays.rearRightDist,
        uint8_t(res.takeover), // 1 and 2 were the retired wall guard
        res.targetSpeedMps, res.steerAngle, res.gasPedal, res.brakePedal, res.handbrake,
        res.usingDirectPhysics);
    if (!planned.replanned) return;

    std::vector<char> frame;
    frame.reserve(128 * 1024);
    Writer w{frame};
    if (file.empty()) {
        w.Block("RIDELOGB", 8);
        w.Put(now, kContinuousRide);
    }
    const size_t header = frame.size();
    w.Put(uint32_t{0}, now);
    w.Array(ticks);
    ticks.clear();
    w.World(planner.history.back());
    w.Decision(planner, planned, settings);
    const auto size = uint32_t(frame.size() - header - 8);
    std::memcpy(frame.data() + header, &size, sizeof(size));
    Append(frame);
}
} // namespace selfdrive
