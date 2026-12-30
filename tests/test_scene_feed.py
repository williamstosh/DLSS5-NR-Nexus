"""Synthetic guide discovery, decoding, timing controls and disjoint replay."""

import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch
import warnings

import numpy as np

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools" / "scene-feed"))
from analyze import analyze
import dash_census
from scene_feed import REPLAY, SCHEMA, load_frames, read_texture, sample_guide, warp


def burst(directory, session, seed=1, n=4, packed=False, static=False, opposite=False, fixed=False, size=(96, 64)):
    directory.mkdir()
    w, h = size
    rng = np.random.default_rng(seed)
    pixels = rng.integers(0, 255, (h, w, 4), dtype=np.uint8)
    depth = rng.random((h, w), dtype=np.float32)
    rows = []
    for i in range(n):
        frame = 100 + i
        dx, dy = ((3, -2), (-4, -1), (2, 3), (-1, -3))[i % 4]
        if fixed:
            dx, dy = 3, 0
        if not static:
            pixels = np.roll(pixels, (dy, dx), axis=(0, 1))
            depth = np.roll(depth, (dy, dx), axis=(0, 1))
        motion = np.full((h, w, 2), (dx, dy), np.float32)
        if opposite:
            motion *= -1
        if packed:
            motion = motion * np.array([.499 / (w + 32), -.499 / (h + 16)]) + 32767 / 65535
            motion = np.round(motion * 65535).astype("<u2")
            motion[:8] = 0
        textures = []
        for slot, kind, data, fmt in ((0, "color", pixels, 28), (1, "motion", motion, 35 if packed else 16),
                                      (2, "depth", depth, 41)):
            file = f"data-{i}-{slot}.bin"
            data.tofile(directory / file)
            textures.append(dict(kind=kind, file=file, frame=frame, width=w, height=h, source_width=w + 32,
                                 source_height=h + 16, x=16, y=8, format=fmt, row_pitch=data.nbytes // h,
                                 id=f"{session}-{frame}-{slot}", binding=f"cs.srv.{slot}", source="scene"))
        cb = np.zeros(20, "<f4")
        cb[:2] = [-.25, .125] if i % 2 else [.25, -.125]
        cb[4:] = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 1, 0, 0, -.1, 0]
        cb.tofile(directory / f"cb-{i}.raw")
        rows.append(dict(schema=SCHEMA, api="d3d11", session=session, stream="s", view="main", frame=frame,
                         shader="0x2455ddaa", stage="cs", candidates=textures, qpc=i + 1000,
                         constant_buffers=[dict(file=f"cb-{i}.raw", slot=1, offset=32, size=cb.nbytes)]))
    save(directory, rows)
    return rows


def save(directory, rows):
    (directory / "manifest.json").write_text(json.dumps(dict(schema=SCHEMA, frames=rows)), encoding="utf-8")


class SceneFeedTests(unittest.TestCase):
    def setUp(self):
        base = ROOT / "tmp" / "scene-feed" / "analyzer"
        base.mkdir(parents=True, exist_ok=True)
        temp = tempfile.TemporaryDirectory(dir=base)
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.src, self.out = self.root / "src", self.root / "out"

    def test_signed_motion_depth_and_independent_replay(self):
        burst(self.src, "training")
        report = analyze(self.src, self.out, layer_frame=101)
        self.assertEqual(report["status"], "candidate")
        layers = report["layers"]
        self.assertEqual(layers["frame"], 101)
        self.assertEqual({p["mode"] for p in layers["planes"]},
                         {"rgb_clipped", "depth", "raw_rg", "motion", "reprojection_check"})
        self.assertTrue(all((self.out / p["file"]).is_file() for p in layers["planes"]))
        self.assertEqual(report["dash"]["reason"], "no_matching_camera_window")
        best = report["motion"][0]
        self.assertEqual(best["decode"]["scale"], [-1, -1])
        self.assertEqual(best["ratio"], 0)
        self.assertEqual(best["resolved_axes"], ["x", "y"])
        self.assertEqual(best["controls"]["depth"][0]["ratio"], 0)
        self.assertGreater(best["previous_motion"]["median_gain"], .9)
        self.assertEqual(report["depth"][0]["reversed"], "unknown")
        self.assertEqual(report["frames"][0]["camera"], "unknown")
        self.assertEqual(report["constant_buffers"][0]["possible_projection_offsets"], [48])
        self.assertEqual(report["constant_buffers"][0]["possible_jitter_xy"][0]["offset"], 32)
        self.assertTrue((self.out / best["preview"]["file"]).is_file())
        self.assertNotIn(str(self.src), json.dumps(report))
        rules = self.out / "rules.json"
        burst(self.root / "holdout", "validation", seed=7, n=13)
        replay = analyze(self.root / "holdout", self.root / "test", rules)
        self.assertEqual(replay["status"], "pass")
        self.assertTrue(replay["motion"][0]["independent"])
        self.assertFalse((self.root / "test" / "rules.json").exists())
        burst(self.root / "wrong", "wrong", seed=9, opposite=True)
        self.assertEqual(analyze(self.root / "wrong", self.root / "wrong-test", rules)["status"], "rejected")
        burst(self.root / "copy", "renamed", seed=1)
        duplicate = analyze(self.root / "copy", self.root / "dup-test", rules)
        self.assertIn("training_samples_reused", duplicate["motion"][0]["reasons"])
        burst(self.root / "same", "training", seed=6)
        self.assertEqual(analyze(self.root / "same", self.root / "same-test", rules)["status"], "rejected")

    def test_packed_motion_crop_and_holes(self):
        burst(self.src, "packed", packed=True)
        best = analyze(self.src, self.out)["motion"][0]
        self.assertEqual(best["status"], "candidate")
        self.assertEqual(best["decode"]["encoding"], "ue-rg")
        self.assertLess(best["ratio"], .01)
        self.assertLess(best["pairs"][0]["coverage"], .88)

    def test_static_unrelated_gaps_and_ambiguous_passes(self):
        burst(self.src, "static", static=True)
        report = analyze(self.src, self.out)
        self.assertIn("static_or_neutral", report["motion"][0]["reasons"])
        self.assertEqual(json.loads((self.out / "rules.json").read_text())["rules"], [])
        rows = burst(self.root / "gap", "gaps")
        rows.pop(1)
        rows[-1]["reset"] = True
        save(self.root / "gap", rows)
        report = analyze(self.root / "gap", self.root / "gap-out")
        self.assertEqual(report["status"], "insufficient")
        self.assertEqual([e["reason"] for e in report["motion"][0]["issues"]], ["non_adjacent", "reset"])
        save(self.root / "gap", rows * 2)
        report = analyze(self.root / "gap", self.root / "ambiguous")
        self.assertEqual(report["motion"], [])
        self.assertEqual(report["issues"][0]["reason"], "ambiguous_color_pass")

    def test_history_alias_and_indistinguishable_motion_are_not_validated(self):
        rows = burst(self.src, "history")
        for i in range(len(rows) - 1):
            rows[i]["outputs"] = [{"id": rows[i+1]["candidates"][0]["id"]}]
        save(self.src, rows)
        report = analyze(self.src, self.out)
        self.assertEqual(report["status"], "insufficient")
        self.assertEqual(report["motion"][0]["issues"][0]["reason"], "possible_previous_output_as_color")
        burst(self.root / "train", "train")
        analyze(self.root / "train", self.root / "rules")
        burst(self.root / "fixed", "fixed", seed=9, n=13, fixed=True)
        replay = analyze(self.root / "fixed", self.root / "test", self.root / "rules" / "rules.json")
        self.assertEqual(replay["status"], "insufficient")
        self.assertIn("timing_not_distinguishable", replay["motion"][0]["reasons"])
        self.assertEqual(replay["motion"][0]["resolved_axes"], ["x"])

    def test_per_pass_json_no_view_and_disjoint_sessions(self):
        rows = burst(self.src, "pass")
        (self.src / "manifest.json").unlink()
        for i, row in enumerate(rows):
            del row["view"]
            if i >= 2:
                row["session"] = "another"
            # Deliberately reverse filename order. Each independent session contains just one pair.
            (self.src / f"{100-i}-9.json").write_text(json.dumps(row))
        report = analyze(self.src, self.out)
        self.assertEqual(report["frames"][0]["view"], "unknown")
        self.assertEqual(report["motion"][0]["pairs_measured"], 2)

    def test_duplicate_pairs_do_not_extend_validation(self):
        burst(self.src, "train")
        analyze(self.src, self.out)
        sample = self.root / "sample"
        rows = burst(sample, "holdout", seed=17)
        save(sample, [dict(row, session=f"part-{i}") for i in range(4) for row in rows])
        report = analyze(sample, self.root / "checked", self.out / "rules.json")
        self.assertEqual(report["status"], "insufficient")
        self.assertEqual(report["motion"][0]["pairs_measured"], 3)
        self.assertEqual(report["motion"][0]["issues"][0]["reason"], "duplicate_color_pair")

    def test_malformed_identity_and_storage(self):
        rows = burst(self.src, "bad")
        t = rows[1]["candidates"][1]
        t["frame"] -= 1
        save(self.src, rows)
        with self.assertRaisesRegex(ValueError, "same-pass frame"):
            load_frames(self.src)
        t["frame"] += 1
        t["previous_frame"] = 42
        save(self.src, rows)
        with self.assertRaisesRegex(ValueError, "adjacent"):
            load_frames(self.src)
        del t["previous_frame"]
        t["row_pitch"] += 4
        save(self.src, rows)
        with self.assertRaisesRegex(ValueError, "byte count"):
            analyze(self.src, self.out)
        (self.root / "outside").write_bytes(b"data")
        t["file"] = "../outside"
        save(self.src, rows)
        with self.assertRaisesRegex(ValueError, "outside"):
            load_frames(self.src)

    def test_conflicting_recorded_input(self):
        rows = burst(self.src, "input-slot")
        t = rows[0]["candidates"][1]
        t["source"] = "d3d11.srv"
        rows[0]["inputs"] = [dict(t, width=t["source_width"], height=t["source_height"], id="other")]
        save(self.src, rows)
        with self.assertRaisesRegex(ValueError, "recorded input"):
            load_frames(self.src)
        rows[0]["inputs"][0]["id"] = t["id"]
        save(self.src, rows)
        self.assertEqual(len(load_frames(self.src)), 4)

    def camera_rows(self, n=4, size=(96, 64)):
        rows = burst(self.src, "camera", n=n, size=size)
        w, h = size
        width, height = w + 32, h + 16
        for i, row in enumerate(rows):
            dx, dy = ((3, -2), (-4, -1), (2, 3), (-1, -3))[i % 4]
            color, motion, depth = row["candidates"]
            rgba = np.fromfile(self.src / color["file"], "u1").astype("<f2") / 255
            rgba.tofile(self.src / color["file"])
            color.update(format=10, row_pitch=w * 8)
            depth.update(format=21, row_pitch=w * 8, depth_stencil=True)
            np.full((h, w, 2), .5, "<f4").tofile(self.src / depth["file"])
            velocity = np.zeros((h, w, 2), "<u2")
            velocity[:2] = 32767  # Encoded zero, distinct from unwritten camera pixels.
            motion.update(format=35, row_pitch=w * 4)
            velocity.tofile(self.src / motion["file"])
            inputs = []
            for slot, (fmt, identifier) in enumerate(((2, 1), (10, 2), (21, 3), (35, 4), (22, 3), (10, 5+i%2))):
                view = dict(format=fmt, binding=f"cs.srv.{slot}", mip=0, id=identifier, slot=slot,
                            width=width if slot else 1, height=height if slot else 1)
                if 1 <= slot <= 3:
                    t = (color, depth, motion)[slot - 1]
                    t.update(id=identifier, source="d3d11.srv", slot=slot, mip=0, binding=view["binding"])
                    view.update(kind=t["kind"], depth_stencil=t.get("depth_stencil"))
                inputs.append(view)
            row.update(shader="0x3DE48FAE", shader_bytes=10864, bindings_complete=True, inputs=inputs,
                       threads=[8, 8, 1], groups=[width // 8, height // 8, 1],
                       outputs=[dict(format=10, binding="cs.uav.0", id=6-i%2, width=width, height=height, mip=0)])
            g, v = np.zeros((29, 4), "<f4"), np.zeros((144, 4), "<f4")
            g[0, 0] = v[135, 1] = v[135, 2] = 1
            g[19] = g[23] = v[130] = [width, height, 1 / width, 1 / height]
            g[24, 2:] = [width, height]
            v[28:32] = v[32:36] = np.eye(4)[[0, 1, 3, 2]]
            v[30, 0] = v[126, 0] = (-1)**i * .02 / width
            v[126, 2] = -v[126, 0]
            g[28, 0] = v[126, 0] * width / 2
            v[122:126] = np.eye(4)
            v[125, :2] = [-2 * dx / width, 2 * dy / height]
            v.view("<u4")[58, 0] = 0x7f800001  # Non-float CB flag, signaling NaN when reinterpreted.
            row["constant_buffers"] = []
            for slot, data in enumerate((g, v)):
                name = f"{i}-{slot}.cb"
                data.tofile(self.src / name)
                row["constant_buffers"].append(dict(file=name, slot=slot, size=data.nbytes, offset=0))
        return rows

    def test_camera_rule_requires_taa_layout_and_excludes_written_velocity(self):
        rows = self.camera_rows()
        save(self.src, rows)
        with warnings.catch_warnings():
            warnings.simplefilter("error")
            result = analyze(self.src, self.out)
        self.assertEqual(result["status"], "candidate")
        self.assertEqual(result["motion"][0]["decode"]["encoding"], "stray-ue4-camera")
        self.assertLess(result["motion"][0]["ratio"], .05)
        sources = result["temporal_passes"][1]["motion_sources"]
        self.assertEqual(sources["game_pixels"], 192)
        self.assertEqual(sources["game_gt_half_px"], 0)
        self.assertEqual(sources["camera_pixels"], 62 * 96)
        self.assertEqual(sources["dynamic_objects"], "unverified")
        self.assertTrue(result["dash"]["source"]["verified"])
        window, = result["motion"][0]["dash"]["windows"]
        self.assertEqual(window["comparison"]["status"], "conflict")
        self.assertIn("depth_invalid", window["comparison"]["conflicts"])
        self.assertEqual(window["depth"][0]["constant_dumps"], 4)
        self.assertFalse(window["depth"][0]["first_read_vs_present"]["available"])
        self.assertEqual(window["captured_dispatches"], 4)
        self.assertEqual(window["observed_srv_reads"]["3"], 4)  # Depth and stencil are one read resource.
        self.assertEqual(window["velocity"]["game"]["status"], "no_pairs")
        self.assertFalse(window["matrices"]["accepted"])
        for row in rows:
            row["shader_bytes"] += 1
        save(self.src, rows)
        self.assertEqual(analyze(self.src, self.root / "other-shader")["status"], "insufficient")

    def upscaled_camera_rows(self, shader, shader_bytes):
        rows = self.camera_rows()
        for i, row in enumerate(rows):
            row.update(shader=shader, shader_bytes=shader_bytes, groups=[32, 20, 1])
            row["outputs"][0].update(width=256, height=160)
            history = row["inputs"][5]
            history.update(width=256, height=160, kind="color")
            # Equal saved dimensions, different coverage of the render and history grids.
            name = f"{i}-history.bin"
            np.zeros((64, 96, 4), "<f2").tofile(self.src / name)
            row["candidates"].append(dict(history, source="d3d11.srv", file=name, frame=row["frame"],
                                          source_width=256, source_height=160, x=80, y=48, width=96, height=64))
            path = self.src / row["constant_buffers"][0]["file"]
            g = np.fromfile(path, "<f4").reshape(-1, 4)
            g[20].view("<u4")[:] = [0, 0, 127, 79]
            g[21] = g[23] = [256, 160, 1 / 256, 1 / 160]
            g[24, 2:] = [256, 160]
            g[27] = g[19]
            g[28, 2:] = [.5, 2.]
            g.tofile(path)
        return rows

    def test_taa_shader_can_upsample_from_a_padded_render_grid(self):
        rows = self.upscaled_camera_rows("0x3DE48FAE", 10864)
        for row in rows:
            for view in row["inputs"][1:5]:
                view.update(width=130, height=82)
            for texture in row["candidates"][:3]:
                texture.update(source_width=130, source_height=82)
            path = self.src / row["constant_buffers"][0]["file"]
            g = np.fromfile(path, "<f4").reshape(-1, 4)
            g[19] = [130, 82, 1 / 130, 1 / 82]
            g.tofile(path)
        save(self.src, rows)
        result = analyze(self.src, self.out)
        self.assertEqual(result["status"], "candidate")
        match = result["motion"][0]["match"]
        self.assertEqual(match["render_size"], [128, 80])
        self.assertEqual(match["output_size"], [256, 160])
        # A pooled width is not the active render width for the scale pair.
        path = self.src / rows[-1]["constant_buffers"][0]["file"]
        g = np.fromfile(path, "<f4").reshape(-1, 4)
        g[28, 2:] = [130 / 256, 256 / 130]
        g.tofile(path)
        rejected = analyze(self.src, self.root / "pool-scale")
        self.assertEqual(rejected["temporal_passes"][-1]["camera_rejection"], "inconsistent_taau_extents")

    def test_taau_uses_render_grid_and_checks_history_output_and_time(self):
        rows = self.upscaled_camera_rows("0x0F76BA02", 10292)
        save(self.src, rows)
        result = analyze(self.src, self.out)
        self.assertEqual(result["status"], "candidate")
        match = result["motion"][0]["match"]
        self.assertEqual(match["color"]["binding"], "cs.srv.1")
        self.assertEqual(match["render_size"], [128, 80])
        self.assertEqual(match["output_size"], [256, 160])
        self.assertLess(result["motion"][0]["ratio"], .05)
        window, = result["motion"][0]["dash"]["windows"]
        self.assertEqual(window["origin"], [16, 8])
        self.assertEqual(window["render_size"], [128, 80])
        self.assertEqual(window["matrices"]["records_total"], 3)
        self.assertIn("matrix_pairs", window["comparison"]["insufficient"])
        for case in ("misplaced_depth", "different_shader", "stale_history", "wrong_extent"):
            with self.subTest(case=case):
                changed = json.loads(json.dumps(rows))
                for row in changed:
                    if case == "misplaced_depth":
                        row["candidates"][2]["x"] -= 1
                    elif case == "different_shader":
                        row["shader"] = "0x37A2D4CA"
                    elif case == "stale_history":
                        row["inputs"][5]["id"] = row["candidates"][3]["id"] = 99
                    else:
                        path = self.src / row["constant_buffers"][0]["file"]
                        g = np.fromfile(path, "<f4").reshape(-1, 4)
                        g[27, 0] -= 1
                        g.tofile(path)
                save(self.src, changed)
                rejected = analyze(self.src, self.root / case)
                self.assertEqual(rejected["status"], "insufficient")
                self.assertEqual(rejected["dash"]["status"], "unavailable")

    def test_raw_census_reports_unclassified_resources_and_independent_dump_states(self):
        dash, source = dash_census.load_analyzer()
        self.assertTrue(source["verified"])
        size = (256, 432)
        case = dash.SynthCase("generic", api="d3d12", width=size[0], height=size[1], bursts=1,
                              backbuffer=size, depth_src=size, velocity_src=size, velocity="uv_negative_x",
                              depth_skipped="unsupported", decoys=False)
        folder, _ = dash.write_synth_census(self.root, case)
        manifest = folder / dash.CENSUS_FILE
        rows = [json.loads(line) for line in manifest.read_text(encoding="utf-8").splitlines()]
        timeline = next(r for r in rows if r["type"] == "timeline" and r["frame"] == 1001)
        timeline["passes"][1]["root_cbv_updates"] = [
            dict(buffer=20001, parameter=parameter, offset=256, bytes=size, stages=32, scanned=64 if parameter == 2 else 0)
            for parameter, size in ((2, 64), (3, 32))]
        timeline["matrices"].append({"buffer": 20001, "offset": 256, "class": "near_identity",
                                     "m": np.eye(4).ravel().tolist()})
        manifest.write_text("".join(json.dumps(row) + "\n" for row in rows), encoding="utf-8")
        report = analyze(folder, self.out, layer_frame=1001)
        cb, short = report["layers"]["constants"]
        self.assertEqual((cb["pass_index"], cb["parameter"], cb["matrix_offsets"]), (1, 2, [256]))
        self.assertEqual((short["parameter"], short["matrix_offsets"]), (3, []))
        self.assertEqual(report["mode"], "census")
        self.assertEqual(report["layers"]["saved"], 2)
        planes = {p["resource"]: p for p in report["layers"]["planes"]}
        self.assertEqual(planes[dash.SYNTH_RES_HISTORY]["status"], "metadata_only")
        self.assertEqual(planes[dash.SYNTH_RES_DEPTH]["reason"], "unsupported")
        self.assertEqual(planes[dash.SYNTH_RES_VELOCITY]["mode"], "raw_rg")
        self.assertTrue((self.out / planes[dash.SYNTH_RES_VELOCITY]["file"]).is_file())
        self.assertEqual(report["source"], source)
        self.assertEqual(report["observed"]["velocity_candidates"], 1)
        # One burst predates the synthetic stats record. Individual skipped IDs are still retained.
        self.assertEqual(report["observed"]["depth"], "missing")
        self.assertEqual(report["sessions"][0]["verdict"]["overall"], "inconclusive")
        self.assertEqual(report["sessions"][0]["records"]["burst"], 3)
        inventory = {row["resource"]: row for row in report["inventory"]}
        self.assertEqual(inventory[dash.SYNTH_RES_VELOCITY]["dumps"], {"rg": 3})
        self.assertEqual(inventory[dash.SYNTH_RES_DEPTH]["skipped"], {"unsupported": 3})
        self.assertEqual(inventory[dash.SYNTH_RES_HISTORY]["dumps"], {})
        self.assertIsNone(inventory[dash.SYNTH_RES_HISTORY]["passes_reading"])
        self.assertFalse((self.out / "rules.json").exists())

        rows = manifest.read_text(encoding="utf-8").splitlines()
        rows[0] = json.dumps(dict(json.loads(rows[0]), session=12, schema=dash_census.CENSUS_SCHEMA))
        manifest.write_text("\n".join(rows), encoding="utf-8")
        state = dict(session=12, schema=dash_census.CENSUS_SCHEMA, api="d3d12", saved=3)
        self.assertEqual(dash_census.verify_capture(folder, state, 4242)["dumps"]["ok"], 6)
        with self.assertRaisesRegex(ValueError, "session"):
            dash_census.verify_capture(folder, state, 42)
        next(folder.glob("*.bin")).write_bytes(b"broken")
        with self.assertRaisesRegex(ValueError, "dump transfer"):
            dash_census.verify_capture(folder, state, 4242)

    def test_census_rgba16_unorm_secondary_geometry_and_direction(self):
        dash, source = dash_census.load_analyzer()
        self.assertTrue(source["verified"])
        case = dash.SynthCase("rgba16_unorm", velocity="biased", velocity_format=11)
        folder, _ = dash.write_synth_census(self.root, case)
        report = analyze(folder, self.out)
        session = report["sessions"][0]
        candidate = session["velocity"]["candidates"][0]
        self.assertEqual(candidate["src_format"], 11)
        self.assertTrue(candidate["structure"]["written_with_main_depth"])
        self.assertGreater(candidate["structure"]["passes_reading"], 0)
        self.assertEqual(candidate["structure"]["writer_draws_max"], 800)
        self.assertTrue(candidate["passed"])
        self.assertTrue(candidate["photometric"]["passed"])
        self.assertAlmostEqual(candidate["x"]["bias"], .5, delta=.02)
        self.assertAlmostEqual(candidate["y"]["bias"], .5, delta=.02)
        self.assertGreater(candidate["x"]["scale"], 0)
        self.assertGreater(candidate["y"]["scale"], 0)
        self.assertTrue(any(h.decode == "bias" and h.sign_x == -1 and h.sign_y == 1
                            for h in dash.build_hypotheses(11, False)))
        self.assertFalse((self.out / "rules.json").exists())

    def test_refused_census_never_becomes_a_game_capability_verdict(self):
        self.src.mkdir()
        manifest = self.src / "census.jsonl"
        manifest.write_text(json.dumps(dict(type="refused", reason="blocked")), encoding="utf-8")
        report = analyze(manifest, self.out)
        self.assertEqual(report["status"], "refused")
        self.assertEqual(report["sessions"][0]["verdict"]["overall"], "inconclusive")
        with self.assertRaisesRegex(ValueError, "frozen dispatch"):
            analyze(manifest, self.out, self.root / "rules.json")

    def test_dash_lock_checked_before_loading(self):
        vendor = self.root / "vendor"
        script = vendor / dash_census.SCRIPT
        script.parent.mkdir(parents=True)
        script.write_text("raise AssertionError('unverified code ran')", encoding="utf-8")
        lock = dash_census.VENDOR / "upstream.lock.json"
        (vendor / lock.name).write_bytes(lock.read_bytes())
        with patch.object(dash_census, "VENDOR", vendor):
            module, source = dash_census.load_analyzer()
        self.assertIsNone(module)
        self.assertFalse(source["verified"])
        self.assertEqual(source["reason"], "analyzer_hash_mismatch")

    def native_filter_rows(self, jittered=True):
        rows = self.camera_rows()
        previous = None
        for index, row in enumerate(rows):
            row.update(shader="0x136A00B7", shader_bytes=8192)
            color, motion, depth = row["candidates"]
            motion.update(format=11, row_pitch=96 * 8)
            row["inputs"][3]["format"] = 11
            np.zeros((64, 96, 4), "<u2").tofile(self.src / motion["file"])
            np.linspace(.01, .08, 96 * 64 * 2, dtype="<f4").tofile(self.src / depth["file"])
            gpath, vpath = [self.src / cb["file"] for cb in row["constant_buffers"]]
            g, v = [np.fromfile(p, "<f4").reshape(-1, 4) for p in (gpath, vpath)]
            g[21] = g[28] = v[132] = g[19]
            g[20].view("<u4")[:] = [0, 0, 127, 79]
            jitter = (-1)**index * .5
            v[30, 0] = v[126, 0] = jitter / 64
            v[126, 2] = -jitter / 64
            taps = [(0, -1), (-1, 0), (0, 0), (1, 0), (0, 1)]
            weights = np.exp([-2.29 * ((x - jitter)**2 + y*y) for x, y in taps])
            g[10:15, 0] = weights / weights.sum()
            g.tofile(gpath)
            v.tofile(vpath)
            # The input's raster phase alternates by a whole pixel relative to the
            # preceding frame. The history stores the previous unjittered image.
            world = np.fromfile(self.src / color["file"], "<f2").reshape(64, 96, 4)
            if previous is None:
                previous = np.roll(world, (2, -3), axis=(0, 1))
            if jittered and jitter > 0:
                np.roll(world, 1, axis=1).tofile(self.src / color["file"])
            history = row["inputs"][5]
            history.update(kind="color")
            name = f"{index}-history.bin"
            previous.tofile(self.src / name)
            row["candidates"].append(dict(history, source="d3d11.srv", file=name, frame=row["frame"],
                                          source_width=128, source_height=80, x=16, y=8, width=96, height=64))
            previous = world
        return rows

    def test_native_filter_candidate_binds_history_and_rejects_false_timing(self):
        rows = self.native_filter_rows()
        save(self.src, rows)
        result = analyze(self.src, self.out)
        candidate = result["motion"][0]
        self.assertEqual(candidate["status"], "candidate")
        self.assertEqual(candidate["decode"]["encoding"], "ue4-native-gaussian5-camera/1")
        self.assertEqual(candidate["match"]["history"]["binding"], "cs.srv.5")
        self.assertGreater(candidate["history_lag"]["median_gain"], .9)
        self.assertGreater(candidate["no_raster_offset"]["median_gain"], .9)
        self.assertTrue(result["dash"]["source"]["verified"])
        for case in ("foreign_view", "reused_output", "current_as_history", "missing_history", "other_crop"):
            with self.subTest(case=case):
                changed = json.loads(json.dumps(rows))
                for i, row in enumerate(changed):
                    if case == "foreign_view":
                        row["view"] = f"other-{i}"
                    elif case == "reused_output":
                        row["inputs"][5]["id"] = row["candidates"][3]["id"] = 99
                    elif case == "current_as_history":
                        row["candidates"][3]["file"] = row["candidates"][0]["file"]
                    elif case == "missing_history":
                        row["candidates"].pop()
                    else:
                        row["candidates"][3]["x"] -= 1
                save(self.src, changed)
                bad = analyze(self.src, self.root / case)
                self.assertNotEqual(bad["status"], "candidate")
                if case == "current_as_history":
                    self.assertIn("cannot_beat_history_lag", next(t for t in bad["motion"] if "dash" in t)["reasons"])

    def test_native_filter_needs_measurable_jitter_improvement(self):
        rows = self.native_filter_rows(jittered=False)
        save(self.src, rows)
        self.assertNotEqual(analyze(self.src, self.out)["status"], "candidate")

    def test_dash_active_grid_crop_transform(self):
        # Off-center capture on an active grid smaller than its padded allocation.
        size, roi = np.array([2573, 1448]), np.array([1024, 576])
        origin, jitter = np.array([776, 436]), np.array([.2, -.35])
        matrix = np.eye(4)
        matrix[:, :2] += [[.006, -.02], [-.004, -.008], [-.32, .86], [.01, -.05]]
        matrix[0, 3] = .009
        local = dash_census.roi_transform(matrix, origin, roi, size, jitter)
        p = np.array([[0, 1], [430, 255], [999, 400]])

        def reproject(xy, extent, transform):
            ndc = ((xy + .5) / extent - .5) * [2, -2]
            clip = np.column_stack([ndc, [.07, .3, .1], np.ones(3)]) @ transform
            return (clip[:, :2] / clip[:, 3:] - ndc) * [.5, -.5] * extent

        np.testing.assert_allclose(reproject(p, roi, local), reproject(p + origin, size, matrix) + jitter, atol=1e-9)

    def test_dash_windows_do_not_bridge_bad_timing_or_repeat_training(self):
        rows = self.camera_rows()
        rows[2]["qpc"] = rows[1]["qpc"]
        save(self.src, rows)
        result = analyze(self.src, self.out)
        camera = next(t for t in result["motion"] if "dash" in t)
        windows = camera["dash"]["windows"]
        self.assertEqual([(w["first_frame"], w["last_frame"]) for w in windows], [(100, 101), (102, 103)])
        reused = analyze(self.src, self.root / "dup", self.out / "rules.json")
        self.assertEqual(reused["dash"]["reason"], "training_samples_reused")

    def test_dash_keeps_its_own_camera_pair_threshold(self):
        rows = self.camera_rows(n=17, size=(192, 112))
        for row in rows:
            depth = self.src / row["candidates"][2]["file"]
            np.linspace(.01, .08, 192 * 112 * 2, dtype="<f4").tofile(depth)
            # A small depth-dependent component distinguishes the camera field from a clear marker.
            view = self.src / row["constant_buffers"][1]["file"]
            cb = np.fromfile(view, "<f4").reshape(-1, 4)
            cb[124, 0] = .005
            cb.tofile(view)
        for count, status in ((16, "insufficient"), (17, "consistent")):
            with self.subTest(count=count):
                save(self.src, rows[:count])
                result = analyze(self.src, self.out)
                self.assertEqual(result["status"], "candidate")
                window, = result["motion"][0]["dash"]["windows"]
                self.assertEqual(window["matrices"]["best"][0]["pairs_won"], count - 1)
                self.assertEqual(window["velocity"]["camera"]["pairs_won"], count - 1)
                self.assertEqual(window["comparison"]["status"], status)

    def test_storage_and_bilinear_masks(self):
        data = self.root / "packed.bin"
        bits = (15 << 6) | (16 << 17) | (14 << 27)
        np.array([bits, 0], "<u4").tofile(data)
        t = dict(file=data, width=1, height=1, row_pitch=8, format="DXGI_FORMAT_R11G11B10_FLOAT")
        np.testing.assert_equal(read_texture(t)[0, 0], [1, 2, .5])
        np.array([0x7fffffff, 0], "<u4").tofile(data)
        self.assertEqual(read_texture(dict(t, format=46))[0, 0, 0], 1)
        image = np.arange(16, dtype=np.float32).reshape(4, 4)
        m = np.full((4, 4, 2), [.5, 0], np.float32)
        m[1, 0] = np.nan
        projected, mask = warp(image, m)
        self.assertEqual(projected[1, 1], 5.5)
        self.assertFalse(mask[1, 0])
        self.assertFalse(mask[:, -1].any())

    def test_independent_crop_grid_and_broadcast(self):
        file = self.root / "depth.bin"
        np.array([[1, 2], [3, 4]], "<f4").tofile(file)
        t = dict(file=file, width=2, height=2, source_width=4, source_height=2, x=1, format=41)
        mapped = sample_guide(t, dict(width=8, height=4), np.arange(8)[None, :], np.arange(4)[:, None])
        self.assertEqual(mapped.shape, (4, 8, 1))
        self.assertTrue(np.isnan(mapped[:, :2]).all() and np.isnan(mapped[:, 6:]).all())
        np.testing.assert_equal(mapped[1, 2:6, 0], [1, 1, 2, 2])
        np.testing.assert_equal(mapped[2, 2:6, 0], [3, 3, 4, 4])

    def test_upscaled_replay_adapter(self):
        self.src.mkdir()
        fields = dict(schema=REPLAY, index=0, frames_requested=1, source=5, source_generation=1, sequence=49,
                      source_ns=2026, output=12, output_epoch=8, encoding=0, recording=123, recording_generation=5,
                      reset=0, create_flags=12, input_width=2, input_height=2, output_width=4, output_height=4,
                      motion_scale_x=-1, motion_scale_y=1, has_jitter=1, jitter_x=.5, jitter_y=-.25, C="null",
                      color_rect="0,0,4,4", motion_rect="1,1,2,2", depth_rect="0,0,2,2", complete=1)
        for name, fmt, data in (("S", 28, np.zeros((4, 4, 4), np.uint8)), ("M", 34, np.ones((3, 4, 2), "<f2")),
                                ("D", 20, np.full((2, 2), .4, "<f4"))):
            fields[name] = f"frame-0.{name}.raw"
            data.tofile(self.src / fields[name])
            fields.update({name + ".dxgi": fmt, name + ".height": data.shape[0], name + ".width": data.shape[1],
                           name + ".row_bytes": data.strides[0]})
        fields["D.footprint_dxgi"] = 39
        (self.src / "frame-0.meta").write_text("".join(f"{k}={v}\n" for k, v in fields.items()))
        f, = load_frames(self.src)
        self.assertEqual(f["frame"], 49)
        self.assertEqual(f["jitter"], [1, -.5])
        m, d = f["candidates"]
        self.assertEqual(m["previous_frame"], 48)
        self.assertEqual(m["motion_scale"], [-2, 2])
        self.assertTrue(m["jittered"] and d["reversed"])
        self.assertEqual(read_texture(m).shape, (2, 2, 2))
        np.testing.assert_allclose(read_texture(d), .4)


if __name__ == "__main__":
    unittest.main()
