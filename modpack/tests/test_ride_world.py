import io
import json
from pathlib import Path
import struct
import tempfile
import unittest

from tools.gameplay_tests import ride_assets, ride_snapshot, ride_world


class RideWorldTests(unittest.TestCase):
    def test_backfill_runtime_units_from_vehicle_handling_data(self):
        with tempfile.TemporaryDirectory() as tmp:
            data = Path(tmp) / "data"
            data.mkdir()
            (data / "vehicles.ide").write_text(
                "cars\n420, taxi, taxi, car, TAXI, TAXI, null, taxi, 10, 0\n"
                "421, taxi4, taxi, car, TAXI4, TAXI, null, taxi, 10, 0\n"
                "481, bmx, bmx, bmx, BMX, BMX, null, bicycle, 10, 0\nend\n",
                encoding="latin1")
            (data / "handling.cfg").write_text(
                "TAXI 1450 4056.4 2.2 0 0.3 -0.25 75 0.80 0.75 0.45 5 180 19 10 F P "
                "9.1 0.60 0 35 1.4 0.1 0 0.25 -0.15 0.54 0 0.2 0.51 20000 0 200000 0 1 0\n"
                "TAXI4 1450 4056.4 2.2 0 0.3 -0.25 75 0.80 0.75 0.45 5 216 19 10 4 P "
                "9.1 0.60 0 35 1.4 0.1 0 0.25 -0.15 0.54 0 0.2 0.51 20000 0 1000008 0 1 0\n"
                "BMX 100 50 1.6 0 0 0 103 1.0 0.9 0.5 4 120 25 5 R P 19 0.5 0 35\n",
                encoding="latin1")
            profiles = ride_assets.handling_profiles(tmp)
            profile = profiles[420]
            awd = profiles[421]

        self.assertAlmostEqual(profile["brake_coefficient"], 9.1 / 2500)
        self.assertAlmostEqual(profile["max_braking_mps2"], 36.4)
        self.assertEqual(profile["brake_bias"], .60)
        self.assertEqual(profile["drive_type"], ord("F"))
        self.assertEqual(profile["gear_count"], 5)
        self.assertAlmostEqual(profile["engine_acceleration"], 19 * .4 / 2500 / 2)
        self.assertAlmostEqual(awd["engine_acceleration"], 19 * .4 / 2500 / 4)
        self.assertAlmostEqual(profile["max_velocity_mps"], 40.2, delta=.2)
        self.assertEqual(profile["transmission_gears"][1][2], -.5)
        gears = profile["transmission_gears"]
        self.assertAlmostEqual(gears[1][1], 7.5044, delta=.001)
        self.assertAlmostEqual(gears[2][2], 4.7275, delta=.001)
        self.assertAlmostEqual(gears[3][2], 14.2951, delta=.001)
        self.assertTrue(awd["npc_neutral_handling"])
        self.assertAlmostEqual(awd["max_reverse_velocity_mps"], -12.5, delta=.001)
        self.assertEqual(profiles[481]["max_reverse_velocity_mps"], -2.5)
        self.assertEqual(len(profile["transmission_gears"]), 6)

    def test_collision_parts_exclude_horizontal_surfaces_and_keep_poles_and_walls(self):
        data = bytearray(256)
        struct.pack_into("<HHHBB7I", data, 72, 1, 1, 2, 0, 0, 0, 116, 136, 0, 164, 188, 0)
        struct.pack_into("<4f", data, 120, 4, 0, 1, .25)
        struct.pack_into("<6f", data, 140, 3.75, -.25, 0, 4.25, .25, 6)
        struct.pack_into("<12h", data, 168, 0,0,0, 640,0,0, 0,640,0, 0,0,384)
        struct.pack_into("<3H2x3H2x", data, 192, 0,1,2, 0,1,3)
        parts = ride_assets.solid_parts(data)
        self.assertEqual(len(parts), 3)
        self.assertIn((4,0,3,.25,.25,3,0), parts)
        self.assertIn((4,0,1,.25,.25,.25,0), parts)
        self.assertIn((2.5,0,1.5,2.5,.025,1.5,0), parts)

    def test_uphill_curb_and_wall(self):
        # roadsSFSE39: 19/128 m curb, 312/128 m grade over a 20 m span.
        data = bytearray(160)
        struct.pack_into("<HHHBB7I", data, 72, 0, 0, 2, 0, 0, 0, 0, 0, 0, 104, 128, 0)
        struct.pack_into("<3H2x3H2x", data, 132, 0, 1, 2, 2, 3, 0)
        for height in (19, 128):
            struct.pack_into("<12h", data, 108, -1,0,height, 0,0,0,
                             0,2560,312, -1,2560,312+height)
            parts = ride_assets.solid_parts(data)
            self.assertEqual(len(parts), 0 if height == 19 else 2)

    def test_cliff_slices_follow_the_face_at_each_height(self):
        data = bytearray(160)
        struct.pack_into("<HHHBB7I", data, 72, 0, 0, 1, 0, 0, 0, 0, 0, 0, 104, 128, 0)
        # 10 m wide base, 3 m horizontal setback over 6 m of height.
        struct.pack_into("<9h", data, 108, 0,0,0, 1280,0,0, 640,384,768)
        for indices in ((0,1,2), (2,1,0)):
            struct.pack_into("<3H", data, 132, *indices)
            parts = sorted(ride_assets.solid_parts(data), key=lambda p: p[2])
            self.assertEqual(len(parts), 6)
            bottom = 0
            for x,y,z,rx,ry,rz,yaw in parts:
                self.assertEqual((x,z-rz,rz,yaw), (5,bottom,1 if bottom < 4 else .25,0))
                self.assertAlmostEqual(y, z/2)
                self.assertAlmostEqual(ry, rz/2)
                self.assertAlmostEqual(rx, 5*(6-bottom)/6)
                bottom = z+rz
            self.assertEqual(bottom, 6)

    def test_old_recordings_get_their_tilted_objects_back(self):
        # A raised barrier, as recorded before its axes were kept exact.
        row = dict(pos=[0, 0, 0], heading_rad=0, right=[1, 0, 0], forward=[0, 1, .98], up=[0, -.98, .2])
        forward = ride_snapshot.object_pose(row).forward
        self.assertAlmostEqual(forward.y, .199, delta=.001)
        self.assertAlmostEqual(forward.z, .98)

    def test_one_way_and_reverse_share_lane_centers(self):
        # Area 22: the uphill approach to the Downtown benchmark's first junction.
        a, b = 448 << 16 | 22, 446 << 16 | 22
        raw = (14152, -11642, 22, 446, 33, 94, 0, 66, 1, 0)
        forward = ride_assets.lane_geometry(raw, a, b)
        reverse = ride_assets.lane_geometry(raw, b, a)
        self.assertEqual((forward["forward"], forward["opposite"]), (2, 0))
        self.assertEqual((reverse["forward"], reverse["opposite"]), (0, 2))
        self.assertEqual([x["center_xy"] for x in forward["lanes"]], [x["center_xy"] for x in reverse["lanes"]])
        self.assertAlmostEqual(forward["lanes"][0]["center_xy"][0], 1766.462)
        self.assertAlmostEqual(forward["lanes"][1]["center_xy"][1], -1456.141)
        self.assertIsNone(ride_assets.lane_geometry(raw, a, 0))

    def test_two_way_separation_and_missing_lane_counts(self):
        raw = (0, 0, 1, 0, 0, 100, 8, 9, 0, 0)
        lanes = ride_assets.lane_geometry(raw, 0, 1)["lanes"]
        self.assertAlmostEqual(lanes[0]["center_xy"][0], 3.2)
        self.assertAlmostEqual(lanes[1]["center_xy"][0], -3.2)
        self.assertIsNone(ride_assets.lane_geometry((*raw[:7], 0, 0, 0), 0, 1))

    def test_asset_link_to_a_different_area(self):
        def block(area, target):
            header = struct.pack("<5I", 1, 1, 0, 1, 1)
            node = bytearray(28)
            struct.pack_into("<hhh", node, 8, 0, 80 * area, 16)
            struct.pack_into("<I", node, 24, 0x1001)
            link = struct.pack("<hhHHbbBBBB", 0, 40, 1, 0, 0, 100, 0, 2, 0, 0)
            return header + node + link + struct.pack("<HH768xH", target, 0, 1024)

        class FakeArchive:
            def read(self, name):
                return block(0, 1) if name == "nodes0.dat" else block(1, 0)

        graph = ride_assets.Roads(FakeArchive())
        exit_ = graph.node(0)["exits"][0]
        self.assertEqual(exit_["pos"], [0, 10, 2])
        self.assertEqual(exit_["link"], 1024)
        self.assertEqual(exit_["navigation"]["forward"], 2)
        self.assertEqual(graph.node(1)["exits"][0]["navigation"]["opposite"], 2)
        self.assertIsNone(graph.link(1025))

    def test_model_space_wheels_and_asymmetric_box(self):
        def chunk(tag, data):
            return struct.pack("<III", tag, len(data), 0) + data

        def matrix(y, parent):
            return struct.pack("<12fiI", 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, y, 0, parent, 0)

        frames = struct.pack("<I", 5) + matrix(.5, -1) + matrix(1, 0) * 2 + matrix(-2, 0) * 2
        names = [b"body", b"wheel_rf_dummy", b"wheel_lf_dummy", b"wheel_rb_dummy", b"wheel_lb_dummy"]
        extensions = b"".join(chunk(3, chunk(0x253F2FE, n)) for n in names)
        data = chunk(0x10, chunk(14, chunk(1, frames) + extensions))
        entry = struct.pack("<4sIIHH24s", b"VER2", 1, 1, 1, 0, b"example.dff")
        archive = ride_assets.Archive(io.BytesIO(entry.ljust(2048, b"\0") + data))
        model = dict(model=445, bounds=[[-1, -3, -1], [1, 2, 1]], subclass=0, steering_lock_deg=45)
        result = ride_assets.profile(model, {445: "example"}, archive)
        self.assertEqual(result["wheel_positions"]["wheel_lf_dummy"], [0, 1.5, 0])
        self.assertEqual(result["length_m"], 5)
        self.assertAlmostEqual(result["estimated_radius_m"], 3)
        self.assertIsNone(result["max_braking_mps2"])

    def test_sample_clock_and_identity(self):
        ego = dict(id=14, model=445, pos=[1, 2, 3], vel_mps=[3, 4, 1], heading_rad=0, speed_mps=5)
        frame = dict(version=1, route=1, ego=ego, vehicles=[dict(ego, id=15)], pedestrians=[dict(ego, id=15)],
                     objects=[], coverage=dict(objects_at_capacity=0))
        rows = [dict(frame, frame=i, game_ms=(2**32 - 40 + t) % 2**32, elapsed_ms=t)
                for i, t in enumerate([0, 64, 78, 154])]
        args = rows, {1: {"nodes": [1, 2]}}, {445: {"bounds": None}}
        stats = ride_world.validate_frames(*args)
        self.assertEqual(stats["skipped_intervals"], 1)
        self.assertEqual(stats["vehicle_handles"], 1)
        rows[1]["vehicles"] = [ego]
        with self.assertRaisesRegex(ValueError, "duplicate vehicles"):
            ride_world.validate_frames(*args)
        rows[1]["vehicles"] = []
        rows[2]["game_ms"] += 1
        with self.assertRaisesRegex(ValueError, "inconsistent clock"):
            ride_world.validate_frames(*args)

    def test_reject_stale_warm_run(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path / "world.jsonl").write_text(json.dumps({"run_id": "previous"}))
            with self.assertRaisesRegex(ValueError, "wrong run"):
                list(ride_world.records(path, "world.jsonl", "current"))
            (path / "world.jsonl").write_text('{"run_id":"current","gas":NaN}')
            with self.assertRaisesRegex(ValueError, "non-finite"):
                list(ride_world.records(path, "world.jsonl", "current"))
