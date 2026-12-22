#include "planner_runtime.h"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace selfdrive {
namespace p = planning;
namespace {

float SelectedGrade(const p::Vehicle& ego, const p::DrivingPlan& plan) {
    // ReadPose normalizes XY separately but preserves the matrix's forward.z
    // (sin of pitch). Use the current pitch even when the path is a flat fan.
    const float pitchSin = ego.motion.pose.forward.z;
    if (std::isfinite(pitchSin) && std::abs(pitchSin) < .5f && ego.motion.pose.up.z > .8f)
        return std::clamp(pitchSin / std::sqrt(1.f - pitchSin*pitchSin), -.35f, .35f);
    const auto* selected = plan.Selected();
    if (!selected || selected->trajectory.samples.size() < 2) return 0.f;
    const auto& a = selected->trajectory.samples[0];
    const auto& b = selected->trajectory.samples[1];
    const float horizontal = std::hypot(b.position.x - a.position.x, b.position.y - a.position.y);
    const float signedRun = plan.gear == p::Gear::Reverse ? -horizontal : horizontal;
    return horizontal > .001f ? std::clamp((b.position.z - a.position.z) / signedRun, -.35f, .35f) : 0.f;
}

void ApplyMetrics(PlannerRuntimeOutput& out, PlannerRuntimeState& state) {
    out.candidateCount = state.candidateCount;
    out.actorCount = state.actorCount;
    out.objectCount = state.objectCount;
    out.contactRiskCount = state.contactRiskCount;
    out.planStatus = state.planStatus;
    out.selectedProfile = state.selectedProfile;
    out.selectedPathFamily = state.selectedPathFamily;
    out.selectedTargetSpeedMps = state.selectedTargetSpeedMps;
    out.targetSpeedMps = state.targetSpeedMps;
    out.lateralErrorM = state.lateralErrorM;
    out.headingErrorRad = state.headingErrorRad;
}

}  // namespace

void ResetLivePlanner(PlannerRuntimeState& state) {
    state = PlannerRuntimeState{};
}

PlannerRuntimeOutput StepPlanner(const p::Vehicle& ego, const std::function<p::WorldSnapshot()>& sampleWorld,
                                 uint32_t routeVersion, bool hurry, const PlannerConfig& config,
                                 PlannerRuntimeState& state, uint32_t nowMs, bool forceReplan, bool recording,
                                 PlannerTiming* timing) {
    PlannerRuntimeOutput out{};
    out.control.steerRad = ego.steerRad;
    out.control.brake = 1.0;
    out.control.handbrake = ego.motion.SpeedMps() < .25f;
    if (ego.handle < 0) {
        ApplyMetrics(out, state);
        return out;
    }

    const bool routeChanged = routeVersion != state.routeVersion;
    const bool modeChanged = state.haveMode && state.lastModeHurry != hurry;
    const bool intervalElapsed = nowMs < state.lastPlanMs ||
        (nowMs - state.lastPlanMs) >= config.replanIntervalMs;
    const auto physics = p::WithVehicleProfile(p::AdmiralAxlePhysics(), ego.profile);
    const bool replan = forceReplan || routeChanged || modeChanged || !state.hasPlan || intervalElapsed ||
                        state.supervisor.NeedsReplan(ego, nowMs, config.trajectory, physics);
    if (replan) {
        auto world = sampleWorld();
        if (routeChanged && state.hasPlan) {
            // Off-route GPS revisions can arrive faster than a single retreat.
            // Always discard the old path; keep recovery only for the same trip.
            if (!state.supervisor.Retreating(ego) || state.history.empty() ||
                state.history.back().ego.handle != ego.handle ||
                state.history.back().road.target.x != world.road.target.x ||
                state.history.back().road.target.y != world.road.target.y)
                ResetLivePlanner(state);
        }
        const bool changedContext = routeChanged || modeChanged || forceReplan || nowMs < state.lastPlanMs;
        const bool keepPreviousPlan = state.hasPlan && !changedContext;
        if (nowMs < state.lastPlanMs) state.history.clear();
        if (changedContext) state.follow = {};
        state.frame = world.frame;
        state.supervisor.Observe(world);
        std::vector<const p::WorldSnapshot*> history;
        history.reserve(state.history.size());
        for (const auto& past : state.history) history.push_back(&past);
        using Clock = std::chrono::steady_clock;
        const auto start = timing ? Clock::now() : Clock::time_point{};
        auto prediction = p::PredictWorld(world, history, config.prediction);
        const auto predicted = timing ? Clock::now() : Clock::time_point{};
        state.plan = state.supervisor.Plan(world, prediction, config.path, config.trajectory, physics,
                                           keepPreviousPlan ? &state.plan : nullptr);
        if (timing) {
            using Micros = std::chrono::duration<float, std::micro>;
            timing->predictionUs = Micros(predicted - start).count();
            timing->planningUs = Micros(Clock::now() - predicted).count();
        }
        state.planStatus = static_cast<uint8_t>(state.plan.status);
        state.candidateCount = static_cast<uint32_t>(state.plan.candidates.size());
        state.actorCount = static_cast<uint32_t>(prediction.actors.size());
        state.objectCount = static_cast<uint32_t>(world.objects.size());
        state.contactRiskCount = 0;
        for (const auto& candidate : state.plan.candidates) {
            if (candidate.feasibility.firstDynamicCollisionS >= 0.f ||
                candidate.feasibility.firstStaticCollisionS >= 0.f) ++state.contactRiskCount;
        }
        state.lastPlanMs = nowMs;
        state.routeVersion = routeVersion;
        state.lastModeHurry = hurry;
        state.haveMode = true;
        state.hasPlan = true;
        state.history.push_back(std::move(world));
        while (state.history.size() > kPlannerHistory) state.history.erase(state.history.begin());
        out.replanned = true;
        if (recording) {
            out.recordedPrediction = std::move(prediction);
            out.recordedTrajectory = config.trajectory;
            out.recordedPath = config.path;
            out.recordedPredict = config.prediction;
        }
    }

    const auto* selected = state.plan.Selected();
    if (selected) {
        state.selectedProfile = static_cast<uint8_t>(selected->trajectory.profile);
        state.selectedPathFamily = static_cast<uint8_t>(selected->trajectory.pathId.family);
        state.selectedTargetSpeedMps = selected->trajectory.targetSpeedMps;
    } else {
        state.selectedProfile = 255;
        state.selectedPathFamily = 255;
        state.selectedTargetSpeedMps = 0.f;
    }
    const auto output = state.plan.Output();
    out.hasFeasiblePlan = output.valid;
    if (out.hasFeasiblePlan) {
        const auto followed = p::FollowPlan(ego, output, nowMs, SelectedGrade(ego, state.plan),
                                            state.follow, physics, config.follow);
        out.control = followed.control;
        out.planExpired = followed.planExpired;
        state.follow = followed.nextState;
        state.targetSpeedMps = followed.targetSpeedMps;
        state.lateralErrorM = followed.lateralErrorM;
        state.headingErrorRad = followed.headingErrorRad;
    } else {
        // Never execute the planner's minimum-violation fallback.
        // Hold the brakes while the next bounded replan looks for a feasible path.
        out.control.steerRad = std::clamp(ego.steerRad, -.65f, .65f);
        out.control.gas = 0.0;
        out.control.brake = 1.0;
        out.control.handbrake = ego.motion.SpeedMps() < .25f;
        state.follow = {};
        state.targetSpeedMps = 0.f;
        state.lateralErrorM = 0.f;
        state.headingErrorRad = 0.f;
    }
    ApplyMetrics(out, state);
    return out;
}

}  // namespace selfdrive
