# Self-driving planner

NPC rides and driver-seat AI share this planner. At the configured interval it copies the
current GPS route and nearby live GTA pools into owning world snapshots, predicts nearby vehicles
and pedestrians and checks candidate trajectories. `FollowPlan` then runs on every game tick to
refresh the co-op physics override.

The planner applies a selected trajectory only when its hard feasibility checks pass. If route
geometry is missing, no safe candidate is available, or the plan expires, it brakes and retries;
it does not execute the planner's minimum-violation fallback or switch to another controller.
`AskForRideGetPlannerStateV1` exposes current planner status and candidate/actor counts
without changing the original probe-state ABI.

[Settings](ask-for-ride.md#settings) are in `scripts/AskForRide.ini`.

Both cutoff modes score tracking error and skidding independently of `ComfortWeight`. The tracking
cost adds 0.05 times the squared peak error in metres up to the cutoff and 3 times the fraction
of axle substeps spent skidding or locked above 0.5 m/s. For example, 2 m of error costs 0.20
and skidding for 20% of the rollout costs 0.60. In offline simulation, `trajectory.wTracking`
and `trajectory.wSkid` set these weights.

## Driving modes

The live driver and `ride_sim` share a synchronous `DrivingSupervisor`. It samples the current
ego pose and throttle each tick and reuses the latest snapshot's collision boxes between replans.
A mode change requests a fresh world and plan immediately. A car without a driver, even one still rolling,
or one that stays within 0.5 m of its anchor for over 1.5 s, counts as a fixed obstacle. That includes
queues at junctions. Leaving the snapshot discards its track.

- **FLOW** runs the forward lattice. Below 5 m/s a blocked plan or less than 12 m of clear
  corridor switches to **THREAD**. A viable FLOW rollout must travel more than 12 m and
  still be moving at the end.
- **THREAD** caps speed at 5 m/s, uses a 0.12 m car margin and tries a forward steering fan
  when the lattice cannot produce a departure. It checks FLOW again with more than 18 m
  clear. Handback requires a fresh viable rollout and less than 25° of heading error.
  After a failed check it waits for a metre of displacement or a new opening before probing again.
- **UNSTICK** can enter from either forward mode below 0.8 m/s if no forward arc clears
  2.5 m, an opposing or sideways stopped vehicle blocks a lateral bypass, or more than 0.8 m
  of commanded creep goes unfulfilled. Only throttle above 25% contributes to that distance;
  moving above 1.5 m/s clears it. There is no elapsed stall or cooldown requirement.

THREAD and UNSTICK may drive away from a parked vehicle that is already inside the margin or
touching the car: the gap may not shrink by more than a centimetre and must exceed the margin by
the end. Parked vehicles get no drift allowance in these modes. When the car is standing and fixed
obstacles reject every THREAD departure, that counts as a deadlock; waiting for moving traffic
does not. `ask-for-ride/reverse-out` forces a live retreat.

THREAD can immediately try a slow forward departure if a static part is already inside the normal
margin. Each such part must have positive clearance
and retain or increase that clearance throughout the manoeuvre, allowing for floating-point roundoff.
The driver checks swept motion and requires every part to regain the normal margin within the configured
distance. Replanning retains the distance already travelled. Other obstacles keep their normal margins.
Forward recovery targets 3 m/s and rejects speeds above 4 m/s.

Automatic reverse requires `HardStaticObstacles=1`, a positive clearance budget and a complete
static-object query. UNSTICK checks seven reverse steering angles through braking and scores
backing distance and open space in front of the resulting pose. The follower projects both
the vehicle and trajectory onto the rear axle, brakes before changing direction and compensates
for grade and drag in either gear. The initial reverse target is 3 m at up to 3.2 m/s.
An opening or blocked rear can end it earlier. Failed departures increase the target to at most
6 m and alternate steering preference; 1.5 m of forward progress resets escalation.

If all seven arcs fail, the planner tries a one-second full-lock wiggle, reversing the steering
halfway through. Both directions must pass the same checks to be selectable. An unsafe pulse
leaves the brake applied. UNSTICK always hands back to THREAD. A boxed-in pose must gain
space, move, register new wasted drive effort or have a reverse arc become safe before another
attempt. Replanning preserves the reverse distance, initial clearance budget and wiggle start. Reverse enforces predicted
traffic clearance even with `HardPredictedCollisions=0`.
In offline simulation, set `trajectory.reverseOnStaticStall` to `false` to compare against forward-only recovery.

## Collisions

Each actor hit is charged once, at its worst moment, whatever the length of the trajectory. The charge rises
with closing speed and depth. When choosing among trajectories that pass the hard checks:

1. A path that clears everyone comes first, including one that needs slowing or swerving.
2. If a pedestrian blocks our own lane and no path keeps moving clear of them, the car drives on. The
   charge favours a low impact speed. It never leaves its lane to go through someone.
3. The car hits a vehicle or a co-op player on foot only if every option does, including stopping.

Stopping behind a queue still competes on cost with driving round it. UNSTICK never backs into anyone.

## Speed and braking

The planner works backwards from each bend, reducing available braking as cornering uses more
grip. It applies the slope contribution separately. The approach assumes normal braking
(9.5 m/s² live) so that extra braking capacity stays in reserve. When the car is already too fast
for the bend, `Cruise`, `Moderate` and `Slow` can request up to 12 m/s². A lower requested speed on a
straight road does not trigger this correction. `Follow` and stop profiles retain their own limits.
In offline simulation, `trajectory.cornerBrakeMps2` caps the correction.

The follower uses measured vehicle pitch for braking. The axle model projects gravity along the slope
and back into the horizontal plane used for speed and distance. Downhill braking reserves additional
pedal travel to counter gravity.

## Vehicle and collision data

Vehicle collision boxes are read from `CEntity::GetColModel`; buildings use their collision solids
instead of broad model-wide bounds. The two-axle model reads each vehicle's converted handling data,
including brake strength and bias, traction, drag, driven axles and gear table. The planner and follower
use the current gear and, for automobiles and monster trucks, the transmission's inertia values.
The Admiral calibration still supplies the base grip scale, yaw response, coasting loss and fallback
parameters when data is missing. Wheelbase and rear axle position are estimated from the collision box.
Steep slopes, unexpected traffic and collisions can still cause prediction errors.

Paths come from the local lattice (`GenerateLocalPaths`). THREAD also uses the steering fan
(`GeneratePaths`). Every candidate is rolled out with the [axle model](self-driving-physics.md).
