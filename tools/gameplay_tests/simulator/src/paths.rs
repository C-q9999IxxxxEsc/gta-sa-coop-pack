//! The paths ahead of one snapshot, and the lattice they were chosen from. ride_paths.py
use crate::Result;
use crate::packet::{Reader, Writer};
use self_driving::entities::trajectory::lattice::{self, Lattice};
use self_driving::entities::trajectory::path::Settings;
use self_driving::entities::trajectory::steering;
use std::time::Instant;

pub fn answer(r: &mut Reader) -> Result<Writer> {
    r.version(7)?;
    let along_route = r.flag()?;
    let mut settings = Settings::default();
    for field in [
        &mut settings.preview,
        &mut settings.min_preview,
        &mut settings.max_preview,
        &mut settings.spacing,
        &mut settings.steer_rate,
        &mut settings.clearance,
        &mut settings.roadside,
        &mut settings.local_preview,
    ] {
        if let Some(value) = r.optional(Reader::float)? {
            *field = value;
        }
    }
    let world = r.world()?;
    let start = Instant::now();
    let lattice = if along_route {
        lattice::build(&world, &settings)
    } else {
        Lattice { paths: steering::fan(&world, &settings), ..Lattice::default() }
    };
    let elapsed = start.elapsed().as_secs_f32() * 1e6;
    let mut out = Writer::default();
    out.count(world.frame as usize);
    out.floats(&[elapsed]);
    out.count(lattice.paths.len());
    for path in &lattice.paths {
        out.int(path.id.family as i32);
        out.int(path.id.variant);
        let gaps = [path.static_gap, path.traffic_gap].map(|gap| gap.unwrap_or(-1.0));
        out.floats(&[path.offset, path.max_curvature, gaps[0], gaps[1]]);
        out.flag(path.occupied);
        out.count(path.points.len());
        for p in &path.points {
            out.vec3(p.position);
            out.floats(&[p.heading, p.curvature, p.distance]);
        }
    }
    if along_route {
        out.count(lattice.nodes.len());
        out.count(lattice.edges.len());
        out.count(lattice.obstacles.len());
        for (p, status) in &lattice.nodes {
            out.floats(&[p.x, p.y]);
            out.int(*status as i32);
        }
        for &(from, to, status) in &lattice.edges {
            out.count(from);
            out.count(to);
            out.int(status as i32);
        }
        for part in &lattice.obstacles {
            out.vec3(part.center);
            out.vec3(part.half);
            out.floats(&[part.yaw]);
        }
    }
    Ok(out)
}
