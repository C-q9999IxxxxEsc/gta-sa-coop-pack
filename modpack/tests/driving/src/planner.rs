//! The mod's planner and car model in a generated world. No property decisions here.
use crate::host::{cos, sin};
use crate::world::{Body, World};
use self_driving::app::driver::Driver;
use self_driving::app::settings::{Settings, Tunables};
use self_driving::entities::road::{Road, RoutePoint, project};
use self_driving::entities::scenery::{Object, ObjectKind, Part};
use self_driving::entities::traffic::forecast::{Actor, forecast};
use self_driving::entities::trajectory::evaluate::evaluate;
use self_driving::entities::trajectory::generate::generate;
use self_driving::entities::trajectory::lattice;
use self_driving::entities::trajectory::path::{self, Path};
use self_driving::entities::trajectory::plan::Plan;
use self_driving::entities::trajectory::{Situation, Trajectory};
use self_driving::entities::vehicle::physics::{AxleState, Controls, Physics};
use self_driving::entities::vehicle::{Bounds, Handling, Motion, Pedestrian, Pose, Vehicle};
use self_driving::entities::world::{Coverage, World as Snapshot};
use self_driving::shared::math::vec3;
use self_driving::widgets::supervisor::Mode;

pub fn motion(q: &Body) -> Motion {
    let (s, c) = (sin(q.heading), cos(q.heading));
    Motion {
        pose: Pose {
            position: vec3(q.x, q.y, q.z),
            heading: q.heading,
            right: vec3(c, s, 0.0),
            forward: vec3(-s, c, 0.0),
            up: vec3(0.0, 0.0, 1.0),
        },
        velocity: vec3(q.vx, q.vy, 0.0),
        spin: vec3(0.0, 0.0, q.spin),
    }
}

/// An Admiral.
fn car(q: &Body) -> Vehicle {
    Vehicle {
        handle: q.handle,
        model: 445,
        bounds: Some(Bounds { min: vec3(-1.14, -2.93, -0.99), max: vec3(1.15, 2.61, 0.87) }),
        handling: Handling {
            wheelbase: Some(3.47896),
            steering_lock: Some(0.523599),
            rear_axle: Some(-1.74265),
            ..Handling::default()
        },
        has_driver: q.disabled == 0,
        status: Vehicle::STATUS_PHYSICS,
        motion: motion(q),
        ..Vehicle::default()
    }
}

/// One car's drive.
pub struct Session {
    route: Vec<RoutePoint>,
    world: Snapshot,
    driver: Driver,
    settings: Settings,
    physics: Physics,
    state: AxleState,
}

pub struct Decision {
    pub mode: Mode,
    pub plan: Plan,
}

impl Session {
    pub fn new(w: &World, hurry: bool) -> Session {
        let point = |node: &crate::world::Node| RoutePoint {
            position: vec3(node.x, node.y, node.z),
            lane_offset: if w.opposite != 0 || w.lanes % 2 == 0 { 2.7 } else { 0.0 },
            forward_lanes: w.lanes as u8,
            opposite_lanes: w.opposite as u8,
            pad: [0; 2],
        };
        let ego = car(&w.ego);
        let mut session = Session {
            route: w.nodes[..w.n].iter().map(point).collect(),
            driver: Driver::default(),
            settings: Settings::new(&Tunables::default(), hurry),
            physics: Physics::from(&ego.handling),
            state: AxleState {
                x: w.ego.x.into(),
                y: w.ego.y.into(),
                heading: w.ego.heading.into(),
                speed: ego.motion.speed().into(),
                ..AxleState::default()
            },
            world: Snapshot {
                ego,
                coverage: Coverage { vehicles: 100.0, pedestrians: 60.0, objects: 60.0, objects_full: false },
                ..Snapshot::default()
            },
        };
        session.show(w);
        session
    }

    /// Everything around the car.
    pub fn show(&mut self, w: &World) {
        self.world.vehicles = w.cars().iter().map(car).collect();
        let person = |q: &Body| Pedestrian { handle: q.handle, motion: motion(q), ..Pedestrian::default() };
        self.world.pedestrians = w.people[..w.np].iter().map(person).collect();
        let solid = |q: &Body| Object {
            kind: ObjectKind::Object,
            pose: motion(q).pose,
            velocity: Some(vec3(q.vx, q.vy, 0.0)),
            parts: Some(vec![Part { half: vec3(q.hx, q.hy, q.hz), ..Part::default() }]),
            ..Object::default()
        };
        self.world.objects = w.solids().iter().filter(|q| q.disabled == 0).map(solid).collect();
    }

    pub fn ego(&self) -> &Vehicle {
        &self.world.ego
    }

    pub fn speed(&self) -> f64 {
        self.state.speed
    }

    fn sample(&self, ms: u32) -> Snapshot {
        let target = self.route[self.route.len() - 1].position.xy();
        Snapshot { ms, road: Road::ahead(self.ego().position(), &self.route, 1.0, 1, target), ..self.world.clone() }
    }

    pub fn plan(&mut self, ms: u32) -> Controls {
        let mut driver = std::mem::take(&mut self.driver);
        let out = driver.step(self.ego(), |_| self.sample(ms), 1, &self.settings, ms, false);
        self.driver = driver;
        out.controls
    }

    /// Moves the car, and `q` with it.
    pub fn apply(&mut self, controls: &Controls, dt: f32, q: &mut Body) {
        self.state = self.physics.simulate(&self.state, controls, dt.into());
        let a = &self.state;
        (q.x, q.y) = (a.x as f32, a.y as f32);
        if let Some(road) = project(vec3(q.x, q.y, q.z), self.route.iter().map(|p| p.position)) {
            q.z = road.projected.z + 1.0;
        }
        q.heading = a.heading as f32;
        q.spin = a.yaw_rate as f32;
        let (s, c) = (sin(q.heading), cos(q.heading));
        q.vx = -s * a.speed as f32 + c * a.side as f32;
        q.vy = c * a.speed as f32 + s * a.side as f32;
        let ego = &mut self.world.ego;
        ego.motion = motion(q);
        ego.steer = controls.steer as f32;
        ego.gas = controls.gas as f32;
        ego.brake = controls.brake as f32;
        ego.gear = a.gear;
    }

    /// An independent observation, not a tick of the drive.
    pub fn decide(&self, ms: u32) -> Decision {
        let settings = Settings::new(&Tunables::default(), false);
        let mut driver = Driver::default();
        driver.step(self.ego(), |_| self.sample(ms), 1, &settings, ms, false);
        let plan = driver.planned.take().map(|planned| planned.plan).unwrap_or_default();
        Decision { mode: driver.supervisor.mode(), plan }
    }

    pub fn paths(&self) -> Vec<Path> {
        lattice::build(&self.sample(1000), &path::Settings::default()).paths
    }

    pub fn forecast(&self) -> Vec<Actor> {
        forecast(&self.sample(1000), &[], &self.settings.forecast)
    }

    pub fn trials(&self) -> Vec<Trajectory> {
        let (world, actors) = (self.sample(1000), self.forecast());
        let now = Situation { world: &world, actors: &actors, physics: &self.physics };
        generate(now, &lattice::build(&world, &self.settings.paths).paths, &self.settings.driving, None)
    }

    pub fn evaluate(&self, trials: Vec<Trajectory>) -> Plan {
        evaluate(&self.sample(1000), &self.forecast(), trials, &self.settings.driving)
    }
}
