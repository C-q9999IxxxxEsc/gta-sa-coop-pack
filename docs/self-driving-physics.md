# Self-driving vehicle model

`SimulateAxles` in `vehicle_physics.cpp` predicts how the car responds to steering, throttle and brakes.
The live planner uses it for every rollout, and the offline simulator and physics replay use the same code.
`AdmiralAxlePhysics()` holds values measured on an Admiral (model 445) at a 33–47 ms tick. The planner
combines them with the current vehicle's own handling data.

## Model

`SimulateAxles(AxleState, ControlInput, const AxlePhysics&, dtSeconds)` returns the next state by value: model-origin
XY in metres, heading, forward and rightward velocity, yaw rate, gear and grip per axle. Inputs are front-wheel angle,
signed throttle, brake, handbrake and grade. Use one game tick per call. Replay initializes the state from the starting
observation only, combining the two wheels on each axle using the higher state code. Older recordings lack gear and
wheel telemetry: speed initializes the gear, and brake demand above static grip implies a locked axle while moving.

- Thrust interpolates between zero, partial and full pedal measurements in each gear, with a decaying launch boost. Above the measured 31.3 m/s the last band is extrapolated.
- Straight coasting lost about 0.109 m/s per tick after subtracting quadratic drag (`0.001 v²` m/s²). Partial braking scaled at about 34 m/s² per unit pedal.
- Use separate upshift and downshift bands. Only four forward gears were measured. The 2→1 point (6.4 m/s) extrapolates the spacing between upshifts and downshifts. Reverse thrust interpolates the 60% and full-pedal measurements and cuts out above 11.354 m/s before the step, allowing overshoot.
- At axle coordinate `y`, rightward contact speed is `rightMps − y * yawRateRadS`. Rotate into the wheel frame; each axle requests cancellation of half the lateral slip per tick. The friction circle bounds the velocity change to `dt * 29.25 * axleShare`, reduced by 0.90 after sliding. The front axle receives 51% of grip, 52% of braking and all propulsion. Drive takes priority over lateral demand. Under combined braking and steering the requested vector scales to fit the circle. Locked wheels oppose contact velocity.
- Apply the summed impulses to velocity. The yaw rate increment is `−0.163 * sum(y * rightImpulse)` with the effective gain in m⁻². On the first ±0.11 rad step, 14.92 m/s² lateral acceleration and 4.22 rad/s² yaw acceleration at a 1.736 m lever arm give this ratio. Translate at the resulting world velocity, then rotate velocity into the updated body frame. The response is calibrated per game tick. Longer gaps are subdivided at 60 ms.
- The effective grade coefficient interpolates between 20 at zero pedal and 15.71 at full power. If the preceding history covers less than one wheelbase, the oldest available body pitch supplies the missing fraction of the grade estimate. This uses the resting pitch during launch when available. Suspension motion, changing slopes and GPS errors still affect predictions.

Steering inputs are the angle at the wheels. For a player driver (status 0) GTA 1.0 US multiplies the angle by
`asin(min(1, 4 * grip / v²)) / lock`, at most 1 (`0x6B2928`-`0x6B2A34`), with `grip` the 29.25 m/s² above scaled by the
car's traction multiplier. It keeps the whole angle at 0.5 m/s or less, under the handbrake, and while sliding faster
than 2.5 m/s away from the turn. GTA also keeps it while both left wheels are in the air, which the model cannot tell. Our driver-seat override now bypasses this. `ControlInput::playerSteeringCut` applies
it for rides recorded earlier.

The model omits collisions, suspension, separate left/right wheels and changes of road material. The handbrake
approximates full service braking. The limits are observed values, not guaranteed safety margins.

## Accuracy

Controlled trials, p95 endpoint position error in metres across **all** complete starts:

| Trial | 1 s | 3 s |
|---|---:|---:|
| Brake pulses while turning | 0.088 | 0.697 |
| Fast steering | 0.063 | 0.586 |
| Strong steering | 0.140 | 0.792 |
| Reverse, full | 0.163 | 0.373 |
| Shift cycle | 0.157 | 0.741 |
| Uphill, full | 0.449 | 3.753 |
| Downhill, full | 0.459 | 4.927 |
| Earlier low-speed brake | 0.126 | 0.144 |

These trials informed the parameters. A single measured rise provides limited evidence for how the grade
response varies with throttle.

Downtown drives, three-second **moving** starts with GPS + surface speed:

| Recording | Starts | Median / p95 position error (m) | Starts over 2 m |
|---|---:|---:|---:|
| Junction `44192564` | 485 | 0.455 / 4.796 | 65 |
| Traffic `570d7e18` | 2,163 | 0.343 / 1.321 | 14 |
| Traffic `fd55b3f6` | 2,168 | 0.383 / 2.120 | 131 |

The windows overlap and include impacts. They measure the response to known controls, not driving quality.

## Physics replay

```powershell
python -m tools.gameplay_tests.ride_physics build/test-runs --output build/ride-physics.json
python -m tools.gameplay_tests.ride_world build/test-runs --all --output build/ask-for-ride.html
```

Select **Physics replay** in the viewer or append `#run=44192564&frame=198&view=physics&ms=3000`. Choose a prediction horizon and compare the pink simulation with the dashed green recorded trace. Footprints show matching half-second instants and the endpoint. **Worst error** jumps to the largest position miss among moving starts for that run and horizon. Calibration also has a trial selector. To export the runway trials alone, run `python -m tools.gameplay_tests.ride_world build/test-runs/<calibration_run_id>`.

For each start, the native replay uses the observed initial state and the subsequent **applied controls** from the end of each tick. It never corrects the rollout using later observed poses. For sparse recordings it holds each end sample over the full elapsed interval. Both traces are interpolated to 100 ms increments with wrapped heading differences. No comparison crosses a trial boundary, vehicle change or emergency reposition. Incomplete horizons are excluded. The JSON report gives counts, median, 95th percentile and maximum absolute errors in XY distance, heading and signed speed, with a separate breakdown for starts moving at least 1 m/s in either direction. Adjacent starts have overlapping windows.

## Diagnosing drift

```powershell
python -m tools.gameplay_tests.ride_drift build/test-runs/<junction_id> build/test-runs/<traffic_id> --output build/ride-drift.json
```

Use Downtown recordings with a complete control history. The tool rejects gaps within a continuous segment by comparing elapsed time against the physics timestep (within 2 ms for clock rounding). Each mode starts at the same moving frames, with errors measured at 0.5, 1, 2 and 3 seconds. Forward and right errors use the **recorded endpoint** axes. The report includes all windows, a separate summary for windows with unchanged health, and per-window signed errors. A drop in health can flag an impact. An unchanged value cannot rule out contacts.

The viewer offers three slope models for these recordings. The default **Hold current slope** uses the slope at the start. **GPS slope ahead** projects the nearest GPS segment's rise per horizontal metre along the predicted heading each tick. It uses only the first 20 links available at the start; without a usable link it holds the starting estimate. Nearest XY can select the wrong deck at a crossing or extend the last slope beyond the preview. **GPS + surface speed** also converts horizontal speed to speed along the slope using `sqrt(1 + grade²)`, applies forces there and projects travel back onto XY. These options affect replay only.

The CLI also tests flat ground and two diagnostics that use future observations. `measured-grade` and `measured-surface` replace GPS estimates with grades computed from the recorded vehicle's travel. Those estimates include suspension motion and lag at transitions. They are unavailable as predictions in the viewer. For each mode, `improved` counts windows with a smaller position error than the held slope.

Known causes of large misses, for calibrating expectations:

- `#run=44192564&frame=556&view=physics&ms=3000&grade=surface`: yaw rate changes from −0.005 to −1.157 rad/s in one tick with almost straight wheels, followed by a health drop. The simulator has no impact response.
- `#run=fd55b3f6&frame=2846&view=physics&ms=3000&grade=surface`: at frame 2859 the Admiral slowed from 8.08 to 5.82 m/s in 33 ms with zero brake while a pedestrian near its front right changed velocity abruptly. This suggests contact even though vehicle health stayed constant.

`braking` in the report compares the first and subsequent ticks with at least 90% brake. For analysis only, it selects starts with at most 0.25 m/s vertical motion, at most 0.1 rad steering, at least 2 m/s forward speed at both ends and unchanged health. It subtracts estimated gravity and drag from the loss in 3D speed. In `570d7e18`, the median was 29.25 m/s² on onset (27 ticks) and 26.33 m/s² on continued braking (25 ticks). In `fd55b3f6` it was 29.25 and 26.32 m/s² (19 and 44 ticks). Individual ticks may include contact or different wheel states.

## Calibration

```powershell
python tools/test.py ask-for-ride/vehicle-calibration --game --instance dist/ask-for-ride/instance
python tools/test.py ask-for-ride/response-calibration --game --instance dist/ask-for-ride/instance
python tools/test.py ask-for-ride/grade-calibration --game --instance dist/ask-for-ride/instance
python -m tools.gameplay_tests.ride_calibration build/test-runs/<response_id> build/test-runs/<grade_id> --output build/ride-calibration.json
```

`vehicle-calibration` controls an NPC-driven Admiral with a passenger on the Los Santos airport runway. It records `calibration.jsonl` once per observed game tick, resets to the starting position between trials, clears the override and restores the fixture. The eight trials cover full throttle and coast, 45% throttle and 35% braking, full braking at two speeds, a 0.15 rad step steer at two speeds, a steering ramp and combined turning/braking. A pass means the data collection completed without damage.

`VehicleCalibration.h` supplies the common live fixture. Each sweep starts after a one-second brake hold. It records the previous tick's applied controls and motion before issuing the next override. In addition to velocity and yaw, new recordings include vehicle health, body pitch sine, gear and four wheel states. On 1.0 US, `0x6B27E3` passes `CVehicle + 0x4B4` by reference to the transmission at `0x6D05E0`; `0x6A55E4`/`0x6A5737` and `0x6A5AB2`/`0x6A5C05` access the indexed 32-bit wheel states at `CAutomobile + 0x968`. The probe reads these fields only for the Admiral. The states are normal (0), spinning (1), skidding (2) and fixed (3). Gear 0 denotes reverse.

The viewer shows signed forward speed and the wheel states in native order. **Worst in trial** selects the largest endpoint error among all complete windows in that trial, including starts at rest. **Worst error** remains scoped to moving starts across the recording. The grade trials have no route data and use a held grade.

- **Brake pulses:** approach at full throttle for 4.4 s. Compare one tick of full brake followed by three coast or full-gas ticks, and three brake ticks followed by three gas ticks, with and without 0.08 rad steering. The analysis subtracts quadratic drag from the loss in 3D speed and groups brake onset separately from continuation.
- **Alternating steering:** approach at full throttle for 2 s, then hold 24% gas for 3.2 s. Alternate ±0.11 rad every four or ten ticks, then ±0.30 rad every ten ticks. Measure time to reverse yaw from the first changed tick and approximate lateral velocity at the rear axle as lateral speed at the model origin plus `1.74265 * yawRate`. The estimate assumes a planar rigid body.
- **Reverse and shifts:** accelerate in reverse at 60% or full pedal for 3 s, brake for 1 s and launch forwards. A separate forward sweep accelerates for 5.2 s, brakes at 35% for 1.6 s and reapplies full throttle. Shift speeds are observed immediately before the gear changes; the discrete steps limit threshold precision.
- **Grade:** use the same stretch of road near Grove Street in opposite directions, starting at rest with 65% or full throttle. Compare second gear in the common 10–16 m/s speed band. After adding back drag, difference the mean acceleration between directions and divide by the difference in mean vertical velocity fraction. This estimates the response of the powered vehicle to grade, including drivetrain effects. It cannot independently identify the engine's gravity constant.

Results for `6bc1d203` (1,578 runway ticks) and `a590f0aa` (467 road ticks):

| Measurement | Observed |
|---|---|
| Straight three-tick pulses | 29.250 m/s² on 7 lock onsets, 26.325 m/s² on 14 already-locked ticks, medians after drag. The ratio of 0.900 agrees with the Admiral's `traction_loss` of 0.90. |
| ±0.11 rad every 4 vs 10 ticks | 59 vs 23 of 80 ticks with at least one skidding wheel; median yaw reversal times 80 vs 114 ms |
| ±0.30 rad every 10 ticks | Skidding on 80/80 ticks. Speed fell from 17.77 to 13.09 m/s at 24% gas; median yaw reversal took 161 ms. |
| Reverse at 60% vs 100% | Peak magnitudes 11.65 and 11.74 m/s; stopped in 433 ms in both trials |
| Gear cycle | 2→3 at 18.45 m/s, 3→4 at 26.46; 4→3 at 24.21, 3→2 at 15.71 |
| Second gear on the hill | Mean acceleration uphill/downhill was 4.10/8.48 m/s² at full pedal and 2.23/6.79 at 65%. Effective grade coefficients 15.71 and 17.22 m/s² respectively. |

For full reverse, drag-corrected acceleration separates into two groups: approximately zero and at least 11.68 m/s². Splitting at the largest acceleration gap and comparing speeds **before** each tick puts the apparent thrust cutoff between 11.351 and 11.357 m/s in `6bc1d203`. The earlier run agrees within 0.001 m/s. One powered tick can carry the car past the cutoff, so clamping speed directly to that value would discard the observed overshoot.
