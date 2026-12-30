//! The car model against one continuous recorded drive. The controls seen at the end of each game tick are the ones
//! applied during that tick. Only the measured modes use future motion, to find out where a prediction drifts.
//! ride_physics.py
use crate::Result;
use crate::packet::{Reader, Writer, transmission};
use self_driving::entities::vehicle::Handling;
use self_driving::entities::vehicle::physics::{AxleState, Controls, Gear, Grip, Physics};
use std::io::{self, Read, Write};

const HORIZON_MS: f64 = 3000.0;

struct Command {
    dt: f64,
    controls: Controls,
}

struct Tick {
    ms: f64,
    z: f64,
    pitch: f64,
    brake: f64,
    state: AxleState,
    /// Recorded, or to be inferred from the brakes.
    grips: [Option<Grip>; 2],
    commands: Vec<Command>,
    /// The GPS route known then.
    road: Vec<[f64; 3]>,
}

fn grip(code: f64) -> Option<Grip> {
    [Grip::Rolling, Grip::Spinning, Grip::Skidding, Grip::Locked]
        .get(if code < 0.0 { 9 } else { code as usize })
        .copied()
}

/// How the road's slope is found.
#[derive(Clone, Copy, PartialEq)]
enum Slope {
    /// From the last metres before the start.
    Start,
    Flat,
    /// Also later, from the recording.
    Measured,
    /// From the GPS route that was known at the start.
    Route,
}

fn handling(r: &mut Reader) -> Result<Handling> {
    let has_transmission = r.flag()?;
    let h: [f64; 13] = r.array()?;
    let kind = [r.int()?, r.int()?, r.int()?];
    let gears: [f64; 18] = r.array()?;
    let given = |i: usize, is_given: bool| is_given.then_some(h[i] as f32);
    let mut transmissions = [Gear::default(); 6];
    for (gear, g) in transmissions.iter_mut().zip(gears.chunks(3)) {
        *gear = Gear { max: g[0] as f32, up: g[1] as f32, down: g[2] as f32 };
    }
    let engine = [9, 10, 11, 12].map(|i| given(i, has_transmission));
    Ok(Handling {
        wheelbase: given(0, h[0] > 0.0),
        rear_axle: given(1, h[1] != 0.0),
        steering_lock: given(2, h[2] > 0.0),
        brake_coefficient: given(3, h[3] > 0.0),
        brake_bias: given(4, h[4] >= 0.0),
        traction_multiplier: given(5, h[5] > 0.0),
        traction_loss: given(6, h[6] > 0.0),
        traction_bias: given(7, h[7] > 0.0),
        drag: given(8, h[8] >= 0.0),
        transmission: transmission(engine, kind.map(Some), transmissions),
    })
}

fn tick(r: &mut Reader, with_road: bool) -> Result<Tick> {
    let [
        ms,
        dt,
        x,
        y,
        heading,
        speed,
        yaw_rate,
        steer,
        gas,
        brake,
        handbrake,
        z,
        side,
        gear,
        front,
        rear,
        pitch,
        ratio,
        smooth,
    ] = r.array()?;
    let mut commands = r.list(|r| {
        let [dt, steer, gas, brake, handbrake, cut] = r.array()?;
        let controls =
            Controls { steer, gas, brake, handbrake: handbrake != 0.0, steering_cut: cut != 0.0, grade: 0.0 };
        Ok(Command { dt, controls })
    })?;
    if commands.is_empty() {
        let controls = Controls { steer, gas, brake, handbrake: handbrake != 0.0, ..Controls::default() };
        commands.push(Command { dt, controls });
    }
    Ok(Tick {
        ms,
        z,
        pitch,
        brake,
        state: AxleState {
            x,
            y,
            heading,
            speed,
            side,
            yaw_rate,
            gear: gear as i32,
            inertia_ratio: ratio,
            inertia_smooth: smooth,
            ..AxleState::default()
        },
        grips: [grip(front), grip(rear)],
        commands,
        road: if with_road { r.list(Reader::array)? } else { Vec::new() },
    })
}

/// Over the last wheelbase of travel. Shorter histories have less influence, so that suspension bounce at launch is not
/// a hill: the oldest available pitch, from before the car tilted, fills only the missing part.
fn slope_at(ticks: &[Tick], i: usize, wheelbase: f64) -> f64 {
    let start = &ticks[i];
    let (mut past, mut travel) = (i, 0.0);
    while past > 0 && travel < wheelbase && start.ms - ticks[past].ms < 1000.0 {
        let (a, b) = (&ticks[past - 1].state, &ticks[past].state);
        travel += (b.x - a.x).hypot(b.y - a.y);
        past -= 1;
    }
    let direction = if start.state.speed < 0.0 { -1.0 } else { 1.0 };
    let slope = (start.z - ticks[past].z) / travel.max(wheelbase) * direction;
    if travel < wheelbase { slope + (1.0 - travel / wheelbase) * ticks[past].pitch } else { slope }
}

/// Along the predicted heading, at the nearest part of the route.
fn route_slope(road: &[[f64; 3]], state: &AxleState) -> Option<f64> {
    let mut best = f64::INFINITY;
    let mut slope = None;
    for pair in road.windows(2) {
        let ([ax, ay, az], [bx, by, bz]) = (pair[0], pair[1]);
        let (dx, dy) = (bx - ax, by - ay);
        let length = dx * dx + dy * dy;
        if length == 0.0 {
            continue;
        }
        let (x, y) = (state.x - ax, state.y - ay);
        let f = ((x * dx + y * dy) / length).clamp(0.0, 1.0);
        let away = (x - f * dx) * (x - f * dx) + (y - f * dy) * (y - f * dy);
        if away < best {
            best = away;
            slope = Some((bz - az) * (-dx * state.heading.sin() + dy * state.heading.cos()) / length);
        }
    }
    slope
}

fn start(tick: &Tick, physics: &Physics) -> AxleState {
    // Old recordings have no wheels. Infer a lock only if the brakes ask for more than the tyres can hold.
    let infer = |brake: f64, share: f64| {
        let locks = tick.state.speed != 0.0 && tick.brake * physics.brake_gain * brake > physics.grip * share;
        if locks { Grip::Locked } else { Grip::Rolling }
    };
    let front = infer(physics.front_brake, physics.front_grip);
    let rear = infer(1.0 - physics.front_brake, 1.0 - physics.front_grip);
    AxleState { front: tick.grips[0].unwrap_or(front), rear: tick.grips[1].unwrap_or(rear), ..tick.state }
}

pub fn run(mode: Option<&str>) -> Result<()> {
    // The surface modes apply forces to the speed along the slope, and project the travel back to the map.
    let (slope, on_surface) = match mode {
        None => (Slope::Start, false),
        Some("--flat") => (Slope::Flat, false),
        Some("--measured-grade") => (Slope::Measured, false),
        Some("--measured-surface") => (Slope::Measured, true),
        Some("--route-grade") => (Slope::Route, false),
        Some("--route-surface") => (Slope::Route, true),
        Some(mode) => return Err(format!("unknown mode {mode}")),
    };
    let mut data = Vec::new();
    io::stdin().read_to_end(&mut data).map_err(|e| e.to_string())?;
    let mut r = Reader::new(&data);
    let physics = Physics::from(&handling(&mut r)?);
    let mut ticks = Vec::new();
    while !r.is_empty() {
        ticks.push(tick(&mut r, slope == Slope::Route)?);
    }
    let slopes: Vec<_> = (0..ticks.len()).map(|i| slope_at(&ticks, i, physics.wheelbase)).collect();
    let mut out = Writer::default();
    for (i, first) in ticks.iter().enumerate() {
        let mut state = start(first, &physics);
        let mut previous = slopes[i];
        for (tick, measured) in ticks.iter().zip(&slopes).skip(i + 1) {
            for command in &tick.commands {
                let grade = match slope {
                    Slope::Start => slopes[i],
                    Slope::Flat => 0.0,
                    Slope::Measured => *measured,
                    Slope::Route => route_slope(&first.road, &state).unwrap_or(slopes[i]),
                };
                let controls = Controls { grade, ..command.controls };
                state = if on_surface {
                    let steep = 1.0_f64.hypot(grade);
                    let from = AxleState { speed: state.speed * 1.0_f64.hypot(previous), ..state };
                    let mut on_slope = physics;
                    on_slope.gravity *= steep;
                    on_slope.powered_gravity *= steep;
                    let next = on_slope.simulate(&from, &controls, command.dt);
                    AxleState {
                        x: state.x + (next.x - state.x) / steep,
                        y: state.y + (next.y - state.y) / steep,
                        speed: next.speed / steep,
                        ..next
                    }
                } else {
                    physics.simulate(&state, &controls, command.dt)
                };
                previous = grade;
            }
            out.doubles(&[state.x, state.y, state.heading, state.speed]);
            if tick.ms - first.ms >= HORIZON_MS {
                break;
            }
        }
    }
    io::stdout().write_all(out.bytes()).map_err(|e| e.to_string())
}
