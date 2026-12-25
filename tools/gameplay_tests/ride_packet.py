"""Little-endian input for the offline native tools. See ride_packet.h."""
import struct


class RidePacket:
    def __init__(self):
        self.data = bytearray()

    def finish(self):
        return struct.pack("<I", len(self.data)) + self.data

    def put(self, fmt, *args):
        self.data.extend(struct.pack("<" + fmt, *args))

    def optional(self, value, fmt):
        self.put("?", value is not None)
        if value is not None:
            self.put(fmt, *(value if isinstance(value, tuple) else (value,)))

    def text(self, value):
        raw = (value or "").encode()
        self.put("I", len(raw))
        self.data.extend(raw)

    def shape(self, m):
        self.put("i", m.model_id)
        self.text(m.name)
        self.optional((*m.bounds.minimum, *m.bounds.maximum) if m.bounds else None, "6f")

    def pose(self, p):
        self.put("13f", *p.position, p.heading_rad, *p.right, *p.forward, *p.up)

    def motion(self, m):
        self.pose(m.pose)
        self.put("6f", *m.velocity_mps, *m.angular_velocity_rad_s)

    def car(self, v):
        self.put("i", v.handle)
        p = v.profile
        self.shape(p)
        self.put("if", p.subclass, p.mass_kg)
        for value in (p.wheelbase_m, p.steering_lock_rad, p.estimated_radius_m, p.max_braking_mps2,
                      p.max_lateral_mps2, p.traction_multiplier, p.traction_loss, p.traction_bias,
                      p.brake_coefficient, p.brake_bias, p.rear_axle_y_m, p.drag_multiplier,
                      p.engine_acceleration, p.engine_inertia, p.max_velocity_mps, p.max_reverse_velocity_mps):
            self.optional(value, "f")
        for value in (p.drive_type, p.gear_count, p.boost_multiplier):
            self.optional(value, "i")
        gears = p.transmission_gears or ((0., 0., 0.),) * 6
        self.put("18f", *(value for gear in gears for value in gear))
        self.motion(v.motion)
        self.put("4f???i", v.steer_rad, v.gas, v.brake, v.health, v.has_driver, v.siren, v.player_driven, v.status)
        self.put("iffI", v.gear, v.transmission_inertia_ratio, v.transmission_accel_smooth, len(v.autopilot_hints))
        for h in v.autopilot_hints:
            self.put("ii", h.link, h.lane)
            self.optional(h.anchor_xy, "2f")
            self.optional(h.direction_xy, "2f")
            self.put("iif", h.forward_lanes, h.opposite_lanes, h.median_half_width_m)

    def nodes(self, nodes):
        self.put("I", len(nodes))
        for node in nodes:
            self.put("I3fI", node.node_id, *node.position, node.asset_flags)
            self.text(node.class_hint)
            self.put("i", node.traffic_level)
            self.optional(node.width_m, "f")
            self.optional(node.speed_limit_mps, "f")
            self.put("I", len(node.exits))
            for link in node.exits:
                self.put("I3fif", link.destination_id, *link.end, link.link_id, link.length_m)
                self.optional(link.direction_xy, "2f")
                self.put("?", link.lanes is not None)
                if link.lanes is not None:
                    self.put("I", len(link.lanes))
                    for lane in link.lanes:
                        self.put("ii3f", lane.index, lane.direction, *lane.anchor_xy, lane.offset_m)

    def stop_lines(self, lines):
        """Traffic lights from ride_assets.stop_lines."""
        self.put("I", len(lines))
        for position, direction, light in lines:
            self.put("5fi", *position, *direction, light)

    def objects(self, objects, *, solids=True):
        self.put("I", len(objects))
        for obj in objects:
            self.shape(obj.model)
            self.pose(obj.pose)
            self.put("i?", obj.entity_type, obj.collision_enabled)
            self.optional(obj.velocity_mps, "3f")
            self.put("?", solids and obj.solids is not None)
            if solids and obj.solids is not None:
                self.put("I", len(obj.solids))
                for part in obj.solids:
                    self.put("9f", *part, *(() if len(part) == 9 else (-1., -1.)))

    def traffic(self, s):
        self.put("III", s.frame, s.game_ms, s.elapsed_ms)
        c = s.coverage
        self.put("3f?", c.vehicles_m, c.pedestrians_m, c.objects_m, c.objects_at_capacity)
        self.put("I", len(s.vehicles))
        for v in s.vehicles:
            self.car(v)
        self.put("I", len(s.pedestrians))
        for ped in s.pedestrians:
            self.put("i", ped.handle)
            self.shape(ped.model)
            self.motion(ped.motion)
            self.put("?", ped.is_player)

    def world(self, s, *, traffic_only=False, solids=True):
        self.traffic(s)
        self.optional(s.delta_ms, "I")
        self.car(s.ego)
        if traffic_only:
            return

        self.text(s.run_id)
        r, m = s.road, s.road.match
        self.put("II3f?", r.route_version, r.revision, *r.target_xy, r.reach, m is not None)
        if m:
            self.put("I7f", m.segment_index, *m.projected, m.fraction, m.distance_xy_m, m.lateral_m, m.elevation_error_m)
        self.nodes(r.waypoints)
        self.put("?", r.truncated)
        self.optional(r.available_m, "f")
        self.objects(s.objects, solids=solids)
        self.optional(s.rays_m, "7f")
