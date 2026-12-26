# SPDX-License-Identifier: MIT
"""Offline fixtures only. No game, graphics or Windows process access."""
import hashlib
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

import bridge_summary as summary
from test_bridge_metrics import HEADER, frame, handoff, packet, session, wire


def dump(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value), encoding="utf-8")


def dev(n):
    state = dict(pid=20, process_created="321", configuration_generation=7, config_epoch=10,
                 stages=[dict(stage="Present", accepted=n), dict(stage="Render", accepted=n)])
    return dict(available=True, response=dict(ok=True, state=state), present_sr=dict(accepted=n),
                observations=dict(status=dict(ok=True), hdr_status=dict(ok=True)), hdr=dict(accepted=n, output_format=24),
                fg=dict(nvidia_vfg=dict(presenter_generation=1, generated_presents_accepted=n)))


class Summary(unittest.TestCase):
    def setUp(self):
        root = Path(__file__).resolve().parents[2] / "tmp"
        root.mkdir(exist_ok=True)
        folder = tempfile.TemporaryDirectory(dir=root)
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.hashes = {"renodx-dlss5-bridge.addon32": "a" * 64, "NR-Nexus-Carrier/nexus-carrier.exe": "b" * 64,
                       "NR-Nexus-Carrier/renodx-dlss5.addon64": "c" * 64}
        dump(self.root / "inputs.json", [dict(path=k, sha256=v) for k, v in self.hashes.items()])
        dump(self.root / "request.json", dict(arguments=["--api", "dx10.1"]))
        dump(self.root / "artifact-lifecycle.json", dict(status="Passed"))
        self.folder = self.root / "capture"
        self.folder.mkdir()
        self.trace = self.root / "NR-Nexus-Carrier/NR-Nexus-Bridge.jsonl"
        self.trace.parent.mkdir()
        header = dict(HEADER, api=0xa000, width=640, height=480, output_width=1280, output_height=960, format=28)
        samples = [dict(type="memory", qpc=stamp, end_qpc=stamp+1,
                        source=dict(valid=1, private_commit_bytes=stamp),
                        processor_gpu=dict(valid=1, local_usage=stamp)) for stamp in (30, 90, 1100)]
        rows = session([frame(i) for i in range(1, 112)], samples, header)
        self.trace.write_text("".join(json.dumps(r) + "\n" for r in rows), encoding="utf-8")
        npm = wire([packet(n, role="U", basis="O" if n == 23 else "H") for n in range(1, 112)])
        self.npm = self.folder / "presentmon.npm1"
        self.npm.write_bytes(npm.encode())
        self.c = dict(schema="nr-nexus-carrier-capture/1", ok=True, session=header, display_epoch=1,
                      source=dict(pid=10, hwnd=41, created=123, path="private-name"),
                      output=dict(pid=20, hwnd=42, created=321), start_qpc=20, end_qpc=1040, source_frames=102,
                      first_sequence=2, last_sequence=103, dev_before=dev(20), dev_after=dev(70),
                      presentmon=dict(chain=7, sha256=hashlib.sha256(npm.encode()).hexdigest()))
        self.owner = dict(source=self.c["source"], carrier=dict(self.c["output"], generation=1))
        dump(self.folder / "capture.json", self.c)

    def row(self):
        return summary.summarize("case", self.root)

    def test_window_and_private_fields(self):
        row = self.row()
        self.assertEqual(row["issues"], [])
        self.assertEqual(row["display"]["basis"], "os")
        self.assertEqual(row["display"]["os_only"], 1)
        self.assertEqual(row["display"]["hardware_unknown"], 101)
        self.assertEqual(row["display"]["hardware_generated"], 0)
        self.assertEqual(row["display"]["hardware_intervals"], 100)
        self.assertAlmostEqual(row["display"]["hardware_fps"], 100000 / 1010)
        md = summary.markdown([row])
        self.assertIn("H 非重复 FPS", md)
        self.assertIn("101 / 1 | 99.01 | 0 / 0 / 0 / 101", md)
        self.assertEqual(row["display"]["unknown"], 102)
        self.assertIsNone(row["display"]["displayed_base_fps"])
        self.assertEqual(row["source"]["one_percent_low"], 100)
        self.assertEqual(row["timings"]["present_call"]["p95_ms"], 3)
        self.assertEqual(row["resources"]["processor"]["local_usage"], 90)
        self.assertEqual(row["accepted"]["nr"], 100)
        self.assertEqual(row["accepted"]["fg_generated_presents"], 50)
        self.assertIsNone(row["accepted"]["vsr"])
        self.assertEqual(row["route"]["output_width"], 1280)
        self.assertEqual(row["candidate"]["carrier"], "b" * 64)
        self.assertEqual((row["api"], row["requested_api"]), ("DX10", "dx10.1"))
        for text in (summary.markdown([row]), json.dumps(row)):
            self.assertNotIn("private-name", text)
            self.assertNotIn("source_pid", text)
            self.assertNotIn(str(self.root), text)

    def test_diagnostic_trend_is_separate_from_capture_and_shutdown(self):
        def sample(stamp, commit, free, frag, gpu, valid=7):
            return dict(type="memory", qpc=stamp, end_qpc=stamp+1, final=False,
                        source=dict(valid=valid, private_commit_bytes=commit, largest_free_bytes=free,
                                    fragmentation_permille=frag),
                        processor=dict(valid=1, private_commit_bytes=commit * 3),
                        source_gpu=dict(valid=1, local_usage=gpu, local_budget=10000),
                        processor_gpu=None if gpu == 20 else dict(valid=1, local_usage=gpu * 2))

        header = self.c["session"]
        samples = [sample(30, 100, 400, 50, 10), sample(90, 120, 390, 100, 11),
                   sample(60009, 200, 350, 120, 18), sample(60010, 220, 300, 170, 20),
                   sample(62010, 228, 240, 180, 21), sample(64010, 250, 0, 0, 19, valid=1)]
        data = session([frame(i) for i in range(1, 112)], samples, header)
        data[-1].update(sample(66010, 0, 800, 0, 0), final=True)
        for changes in (dict(generation=2), dict(session_qpc=11), dict(source_pid=50), dict(processor_pid=80)):
            data.extend(session([], [sample(55, 500, 600, 700, 800)], dict(header, **changes)))
        self.trace.write_text("".join(json.dumps(r, separators=(",", ":")) + "\n" for r in data),
                              encoding="utf-8-sig")
        row = self.row()
        self.assertEqual(row["issues"], [])
        self.assertEqual(row["resources"]["source"]["private_commit_bytes"], 120)
        t = row["memory_trend"]
        self.assertEqual((t["samples"], t["first_seconds"], t["last_seconds"], t["final_seconds"]),
                         (6, .02, 64, 66))
        self.assertEqual(t["capture_seconds"], [.01, 1.03])
        self.assertEqual(t["max_gap_seconds"], 59.919)
        self.assertTrue(t["other_sessions"])
        commit = t["source"]["private_commit_bytes"]
        self.assertEqual((commit["first"], commit["warm"], commit["last"], commit["delta"], commit["warm_delta"]),
                         (100, 220, 250, 150, 30))
        self.assertEqual((commit["warm_seconds"], commit["warm_samples"]), (60, 3))
        self.assertEqual(t["processor"]["private_commit_bytes"]["warm_delta"], 90)
        self.assertEqual(t["source"]["local_usage"]["warm_delta"], -1)
        self.assertEqual(t["processor"]["local_usage"]["warm_seconds"], 62)
        self.assertEqual(t["source"]["largest_free_bytes"]["min"], 240)
        self.assertEqual(t["source"]["largest_free_bytes"]["last_seconds"], 62)
        self.assertEqual(t["source"]["fragmentation_permille"]["warm_delta"], 10)
        self.assertNotIn("source_pid", json.dumps(t))
        self.assertIn("热身后增量", summary.markdown([row]))

    def test_short_trend_skips_frames_and_rejects_reordered_samples(self):
        with patch.object(summary.json, "loads", wraps=json.loads) as loads:
            trend = summary.memory_trend(self.trace, self.c["session"], {})
            self.assertEqual(loads.call_count, 5)  # Session and four samples, no frame decode.
        self.assertIsNone(trend["capture_seconds"])
        self.assertIsNone(trend["source"]["private_commit_bytes"]["warm_delta"])
        self.assertNotIn("largest_free_bytes", trend["source"])
        rows = self.trace.read_text(encoding="utf-8").splitlines()
        rows[-2], rows[-3] = rows[-3], rows[-2]
        self.trace.write_text("\n".join(rows), encoding="utf-8")
        row = self.row()
        self.assertIn("memory_trend", row["issues"])
        self.assertNotIn("memory_trend", row)
        self.assertTrue(row["capture"])

    def test_steam_recovered_failure(self):
        run = self.root / "game-test/20260101T000000Z-abcdef"
        for p in ("bridge-inputs.json", "bridge-deployment.json"):
            dump(self.root / p, dict(runId="unique", game="portal2", control="bridge",
                                    sha256=self.hashes, phase="restored", executable="game.exe", exeSha256="d" * 64))
        dump(run / "target.json", dict(game="portal2", platform="steam", bridge_root=str(self.root),
                                      executable="game.exe", carrier=dict(game_sha256="d" * 64)))
        tool = run.parent / "ocr-tool"
        dump(tool / "result.json", dict(result="passed", safe_exit="normal_exit_confirmed"))
        dump(run / "result.json", dict(result="failed", safe_exit="owned_process_terminated", exit_error="private-name"))
        dump(run / "guard-complete.json", dict(verified=True, owned_process_exited=True, collectors_stopped=True))
        dump(run / "carrier-process.json", self.owner)
        dump(run / "loaded-module.json", dict(pid=10, sha256="a" * 64))
        dump(run / "capture-script-result.json", dict(pid=10, exit_code=0))
        dump(run / "capture-complete.json", dict(pid=10, completed=True, carrier_pid=20, generation=1))
        self.folder.rename(run / "carrier-capture")
        (run / "final-logs").mkdir()
        self.trace.parent.rename(run / "final-logs" / self.trace.parent.name)
        row = self.row()
        self.assertTrue(row["capture"])
        self.assertEqual(row["protection"]["runner"], "failed")
        self.assertTrue(row["protection"]["exit_error"])
        self.assertTrue(row["protection"]["guard"] and row["protection"]["restored"])
        for game in ("batman-dx9", "batman-dx11", "crysis-dx9", "crysis-dx10", "crysis64-dx9", "crysis64-dx10",
                     "portal2-vulkan", "untrusted|private-name", "portal2"):
            with self.subTest(game=game):
                for path in (self.root / "bridge-inputs.json", self.root / "bridge-deployment.json", run / "target.json"):
                    dump(path, dict(summary.read(path), game=game))
                row = self.row()
                self.assertEqual(row.get("game"), None if "|" in game else game)
                self.assertIn("run_failed", row["issues"])
                self.assertTrue(row["capture"])
                self.assertEqual(row["source"]["frames"], 102)
                report = summary.markdown([row])
                self.assertIn("case（失败）", report)
                self.assertNotIn("private-name", report + json.dumps(row))
        self.assertIn("layout", summary.summarize("case", tool)["issues"])
        (run.parent / "20260101T000001Z-987654").mkdir()
        self.assertIn("layout", self.row()["issues"])
        self.assertEqual(summary.summarize("case", run), row)
        dump(run / "capture-complete.json", dict(pid=10, completed=True, carrier_pid=25, generation=1))
        self.assertIn("capture", summary.summarize("case", run)["issues"])

    def test_xonotic_session_only(self):
        dump(self.root / "inputs.json", dict(demo={}, source={}, links=[
            dict(relative=k, sha256=v) for k, v in self.hashes.items()]))
        dump(self.root / "carrier-process.json", self.owner)
        dump(self.root / "loaded-module.json", dict(pid=10, sha256="a" * 64))
        dump(self.root / "restoration.json", dict(inputs_unchanged=True))
        dump(self.root / "carrier-exit.json", dict(carrier=self.owner["carrier"], exited=555))
        dump(self.root / "exit.json", dict(status=0, recovery="automatic_exit"))
        row = self.row()
        self.assertEqual(row["kind"], "xonotic")
        self.assertEqual(row["scope"], "session")
        self.assertEqual(row["source"]["frames"], 111)
        self.assertFalse(row["display"]["available"])
        self.assertTrue(row["protection"]["guard"])
        self.assertTrue(row["protection"]["carrier_exited"])
        self.assertIsNone(row["accepted"]["nr"])

    def doom(self):
        root = self.root
        folder = root / "carrier-capture"
        self.folder.rename(folder)
        package = "BethesdaSoftworks.Doom32004_1.0.0.0_x64__3275kfvn8vcwc"
        content = root / "private-content"
        cfg = dict(path="private-profile", sha256="1" * 64, selected_sha256="2" * 64,
                   width=640, height=480, identity=[1, 2], mtime_ns=100)
        data = dict(config=cfg["path"])
        manifests = {str(content / name): "3" * 64 for name in ("appxmanifest.xml", "MicrosoftGame.Config")}
        front = "renodx-dlss5-bridge.addon64"
        names = [front, "opengl32.dll", "nexus-wgl64.dll"] + ["NR-Nexus-Carrier/" + n for n in (
            "nexus-carrier.exe", "dxgi.dll", "renodx-dlss5.addon64", "NR-Nexus/nexus-temporal.dll",
            "NR-Nexus/monitor/nexus-presentmon.exe")]
        hashes = {name: str(i) * 64 for i, name in enumerate(names)}
        bridge = dict(source=dict(bits=64), host=dict(architecture="x64", dllSha256=hashes["opengl32.dll"]),
                      links=[dict(relative=k, sha256=v) for k, v in hashes.items()])
        inputs = dict(aumid=summary.DOOM_AUMID, roots=[str(content)], package=package, binaries={"Doom3.exe": [1, 2]},
                      hashes=manifests, configuration=cfg, data=data, bridge=bridge)
        dump(root / "inputs.json", inputs)
        dump(root / "activation-pending.json", dict(aumid=summary.DOOM_AUMID))
        dump(root / "artifact-lifecycle.json", dict(status="Failed"))
        self.c["session"].update(api=0x10000, source_bits=64)
        self.trace.write_text("".join(json.dumps(r) + "\n" for r in session(
            [frame(i) for i in range(1, 112)], header=self.c["session"])), encoding="utf-8")
        src, out = self.c["source"], self.c["output"]
        src.update(path=str(content / "Doom3.exe"))
        out.update(path=str(root / names[3]))
        child = dict(out, generation=1, api="opengl", source_pid=10, source_hwnd=41)
        aliases = [str(root / package / n) for n in ("opengl32.dll", "Doom3.exe")]
        dump(root / "source-package.json", dict(package=package, source=src, image_stat=[1, 2],
                                                 source_alias=aliases, manifests=manifests))
        dump(root / "protected/manifest.json", [dict(verified=True, path=k, sha256=v) for k, v in manifests.items()])
        dump(root / "bound-window.json", src)
        dump(root / "owned-process.json", src)
        dump(root / "loaded-module.json", dict(pid=10, path=str(root / front), sha256=hashes[front]))
        dump(root / "carrier-process.json", dict(source=src, carrier=child, source_alias=dict(
            host=aliases[0], executable=aliases[1], host_mapped=True),
            source_modules={str((content if n == "opengl32.dll" else root) / n): hashes[n] for n in names[:3]},
            carrier_modules={str(root / n): hashes[n] for n in names[3:-1]}))
        dump(folder / "capture.json", self.c)
        dump(folder / "owner.json", {k: self.c[k] for k in ("source", "output", "session")})
        dump(folder / "work/artifact-lifecycle.json", dict(status="Passed"))
        dump(folder / "collector.json", dict(pid=20, executable=str(root / names[-1]), sha256=hashes[names[-1]],
                                             child=23, session_id="id"))
        dump(folder / "collector-closed.json", dict(child=23, session_id="id"))
        dump(root / "collectors-stopped.json", dict(time="ok"))
        dump(root / "capture-transfer.json", dict(source="carrier-capture/capture.json", capture_ok=True,
             source_pid=10, source_hwnd=41, processor_pid=20, output_hwnd=42, generation=1, session_qpc=10,
             source_size=[640, 480], output_size=[1280, 960], format=28, source_frames=102,
             first_sequence=2, last_sequence=103))
        dump(root / "observation.json", dict(src, output_geometry=out, graphics_api="opengl", bits=64, carrier=child))
        dump(root / "profile/before.json", [dict(cfg, verified=True)])
        dump(root / "profile/selected.json", dict(cfg, sha256=cfg["selected_sha256"], shared_read=True, writes_blocked=True))
        dump(root / "profile/after.json", [dict(path=cfg["path"], restored=True, identity_same=True,
                                                observed_sha256=cfg["selected_sha256"])])
        dump(root / "deployment.json", dict(content=str(content), phase="restored",
                                            files={"opengl32.dll": dict(sha256=hashes["opengl32.dll"])}))
        dump(root / "carrier-exit.json", dict(carrier=child, exited=500))
        receipt = dict(pid=10, created=123, exited=600, exit_code=1, close_hwnd=41)
        dump(root / "process-exit.json", receipt)
        dump(root / "exit.json", dict(receipt, mode="owned_process_terminated", data_after=data))

    def test_doom_capture_distinct_from_exit_and_restoration(self):
        self.doom()
        row = self.row()
        self.assertEqual(row["issues"], ["run_failed"])
        self.assertTrue(row["capture"] and row["package_verified"] and row["frontend_verified"])
        self.assertEqual(row["display"]["hardware_displays"], 101)
        self.assertTrue(row["protection"]["guard"] and row["protection"]["restored"])
        self.assertFalse(row["protection"]["close_status_accepted"])
        self.assertNotIn("private-", json.dumps(row) + summary.markdown([row]))
        receipt = dict(summary.read(self.root / "process-exit.json"), exit_code=0)
        dump(self.root / "process-exit.json", receipt)
        dump(self.root / "exit.json", dict(summary.read(self.root / "exit.json"), mode="normal_exit_confirmed", **receipt))
        self.assertTrue(self.row()["protection"]["close_status_accepted"])
        self.assertIn("run_failed", self.row()["issues"])
        dump(self.root / "artifact-lifecycle.json", dict(status="Passed"))
        self.assertEqual(self.row()["issues"], [])
        dump(self.root / "profile/after.json", [])
        dump(self.root / "carrier-capture/collector-closed.json", dict(child=24, session_id="id"))
        self.assertFalse(self.row()["protection"]["restored"])
        self.assertFalse(self.row()["protection"]["guard"])

    def test_doom_no_display_and_conflicting_identities(self):
        self.doom()
        self.c.pop("presentmon")
        self.c["ok"] = False
        dump(self.root / "carrier-capture/capture.json", self.c)
        path = self.root / "capture-transfer.json"
        dump(path, dict(summary.read(path), capture_ok=False))
        row = self.row()
        self.assertFalse(row["capture"] or row["display"]["available"])
        self.assertEqual(row["source"]["frames"], 102)
        self.assertIn("transfer_only", row["issues"])
        for name, key in (("source-package", "package"), ("capture-transfer", "output_hwnd"),
                          ("loaded-module", "sha256"), ("bound-window", "created")):
            path = self.root / (name + ".json")
            original = summary.read(path)
            dump(path, {**original, key: "conflict"})
            self.assertIn("doom3_identity", self.row()["issues"])
            dump(path, original)

    def test_legacy_layout_bound_to_modules_and_declared_exit(self):
        cwd = self.root / "game/System"
        source = dict(self.c["source"], path=str(cwd / "game.exe"))
        adapter = dict(path=str(cwd / "DDraw.dll"), sha256="d" * 64)
        links = [dict(relative=str(Path("game/System") / k), sha256=v) for k, v in self.hashes.items()]
        links.append(dict(relative=str(Path("game/System/DDraw.dll")), sha256=adapter["sha256"]))
        dump(self.root / "inputs.json", dict(source=dict(bits=32, sha256="e" * 64), links=links, cwd=str(cwd),
             required=["ddraw.dll"], request=dict(legacy="dx7", api="dx11", adapter="dgVoodoo", only=False,
                                                  verified=True, expected_close_status=1)))
        dump(self.root / "carrier-process.json", dict(self.owner, source=source, game_sha256="e" * 64))
        dump(self.root / "loaded-module.json", dict(pid=10, sha256="a" * 64))
        dump(self.root / "startup.json", dict(window=source, modules=dict(loaded={"ddraw.dll": adapter})))
        dump(self.root / "restoration.json", dict(inputs_unchanged=True))
        dump(self.root / "display-boundaries.json", dict(restored=True))
        dump(self.root / "carrier-exit.json", dict(carrier=self.owner["carrier"], exited=555))
        receipt = dict(source=source, status=1, expected_close_status=1, recovery="normal_exit_confirmed",
                       sample_completed=True, close_status_accepted=True)
        dump(self.root / "exit.json", receipt)
        self.c["session"]["api"] = 0xb000
        dump(self.folder / "capture.json", self.c)
        self.folder.rename(self.root / "carrier-capture")
        rows = self.trace.read_text(encoding="utf-8").splitlines()
        rows[0] = json.dumps(self.c["session"])
        self.trace.write_text("\n".join(rows) + "\n", encoding="utf-8")
        cwd.mkdir(parents=True)
        self.trace.parent.rename(cwd / self.trace.parent.name)
        row = self.row()
        self.assertEqual(row["issues"], [])
        self.assertEqual((row["kind"], row["requested_api"], row["adapter"], row["api"]),
                         ("legacy", "dx7", "dgVoodoo", "DX11"))
        self.assertTrue(row["protection"]["close_status_accepted"])
        self.assertNotIn(str(self.root), json.dumps(row))
        dump(self.root / "exit.json", dict(receipt, status=0))
        self.assertIn("legacy_incomplete", self.row()["issues"])
        dump(self.root / "exit.json", dict(receipt, sample_completed=False, close_status_accepted=False))
        dump(self.root / "artifact-lifecycle.json", dict(status="Failed"))
        self.assertFalse(self.row()["protection"]["exit_error"])
        self.assertEqual(self.row()["protection"]["lifecycle"], "Failed")
        adapter["sha256"] = "f" * 64
        dump(self.root / "startup.json", dict(window=source, modules=dict(loaded={"ddraw.dll": adapter})))
        self.assertIn("legacy_identity", self.row()["issues"])

    def test_processing_size_is_active_snapshot_not_client_or_swapchain(self):
        for field, n in (("dev_before", 5), ("dev_after", 17)):
            self.c[field]["video_sr"] = dict(state="active", input_width=640, input_height=480,
                                             output_width=3840, output_height=2160, before=1, after=2, accepted=n)
        dump(self.folder / "capture.json", self.c)
        row = self.row()
        self.assertEqual(row["issues"], [])
        self.assertEqual(row["route"]["output_width"], 1280)
        self.assertFalse(row["client_size"]["available"])
        self.assertEqual(row["accepted"]["vsr"], 12)
        self.assertEqual([s["accepted_total"] for s in row["processing_snapshots"]], [5, 17])
        md = summary.markdown([row])
        self.assertIn("Carrier 应用交换链", md)
        self.assertIn("VSR | 640×480 | 3840×2160 | 1 / 2 | 17", md)
        self.c["dev_after"]["video_sr"]["state"] = "busy"
        dump(self.folder / "capture.json", self.c)
        self.assertEqual([s["point"] for s in self.row()["processing_snapshots"]], ["dev_before"])
        self.c["dev_before"]["response"]["state"]["pid"] += 1
        dump(self.folder / "capture.json", self.c)
        self.assertEqual(self.row()["processing_snapshots"], [])

    def test_legacy_atomic_rebind_binds_client_segments_and_isolates_sr_readback(self):
        header = self.c["session"]
        edge = dict(HEADER, type="output", display_epoch=2, sequence=7, qpc=67, flags=3, hr=0)
        frames = [frame(n, display_epoch=1 if n < 7 else 2, client_height=1080,
                        client_width=1920 if n < 7 else 2048 if n < 12 else 2560)
                  for n in (5, 6, 10, 11, 12, 13, 14, 15)]
        data = session(frames, header=header)
        data.insert(3, edge)
        self.trace.write_text("".join(json.dumps(r) + "\n" for r in data), encoding="utf-8")
        self.npm.write_bytes(wire([packet(n, chain=7 if n < 7 else 8) for n in (5, 6, 10, 11, 14, 15)]).encode())
        status = dict(state="active", accepted=81, before=1, after=1, input_width=1920,
                      input_height=1080, output_width=3840, output_height=2160)
        event = dict(key="NRVideoSRPassesBefore", value=1, request_id="private", sent_qpc=119,
                     receipt_qpc=127, readback_qpc=139, readback=dict(method="sr", value=1),
                     runtime=dict(configuration_generation=7, config_epoch=10, present_sr=status),
                     receipt=dict(id="private", ok=True, status="applied", value=1))
        segments = [dict(display_epoch=1, start_qpc=50, end_qpc=67, available=True, chain=7),
                    dict(display_epoch=2, start_qpc=67, end_qpc=160, available=True, chain=8)]
        intervals = [dict(display_epoch=epoch, start_qpc=lo, end_qpc=hi, after_event=i,
                          source_frames=2, steady_state=False)
                     for epoch, lo, hi, i in ((1, 50, 67, None), (2, 67, 119, None), (2, 139, 160, 0))]
        self.c.update(steady_state=False, sample_kind="hot_transitions", hot_settings=[event],
                      output_rebinds=[edge], observe_rebind=True, final_display_epoch=2,
                      presentmon=dict(chain=None, segments=segments, sha256=hashlib.sha256(self.npm.read_bytes()).hexdigest()),
                      hot_intervals=intervals, start_qpc=50, end_qpc=160, source_frames=8)
        dump(self.folder / "capture.json", self.c)
        row = self.row()
        self.assertEqual(row["issues"], [])
        self.assertEqual([r["client_size"]["sizes"][0]["width"] for r in row["segments"]], [1920, 2048, 2560])
        self.assertTrue(all("processing_snapshots" not in r for r in row["segments"]))
        self.assertIsNone(row["accepted"]["sr_present"])
        snap, = row["processing_snapshots"]
        self.assertEqual((snap["point"], snap["after_event"], snap["accepted_total"]), ("hot_readback", 0, 81))
        self.assertEqual(row["segments"][-1]["setting"]["evidence"], "sr")
        self.assertIn("Present SR | 1920×1080 | 3840×2160 | 1 / 1 | 81", summary.markdown([row]))
        event["readback"]["value"] = 0
        dump(self.folder / "capture.json", self.c)
        mismatch = self.row()
        self.assertEqual(mismatch["processing_snapshots"], [])
        self.assertEqual(mismatch["segments"][-1]["setting"]["evidence"], "receipt")
        for key in ("qpc", "sequence", "source_pid", "output_window", "display_epoch", "flags"):
            with self.subTest(key=key):
                edge[key] += 1
                dump(self.folder / "capture.json", self.c)
                self.assertIn("hot_segments", self.row()["issues"])
                edge[key] -= 1

    def test_hud_command_receipt_and_sdk_observation_have_distinct_windows(self):
        key = "NRIndependentFGFrayxelHudProtection"
        event = dict(key=key, value=0, request_id="private-id", sent_qpc=400, receipt_qpc=430, readback_qpc=452,
                     receipt=dict(ok=True, id="private-id", status="applied", value=0, changes={key: 0}),
                     readback=dict(method="receipt", value=None), runtime=dict(streamline=dict(installed_model=3)))
        cuts = [dict(start_qpc=start, end_qpc=end, source_frames=n, after_event=i, steady_state=False)
                for start, end, n, i in ((20, 400, 38, None), (452, 1040, 58, 0))]
        switch = dict(requested=0, receipt_qpc=430, end_qpc=1036, model=3, observed_groups=59)
        data = dict(periods=dict(capture=dict(linked=0)), counts=dict(linked=0), receipt_mismatches=0,
                    frayxel=dict(available=True, verified_groups=98, hot_settings=[switch]))
        self.c.update(steady_state=False, sample_kind="hot_transitions", hot_settings=[event],
                      hot_intervals=cuts, reflex=data)
        identity = dict(source_pid=10, output_pid=20, source_window=41, output_window=42, generation=1, display_epoch=1)
        path = self.folder / "reflex.json"

        def replay():
            dump(self.folder / "capture.json", self.c)
            dump(path, dict(data, identity=identity, qpc_frequency=1000))
            return self.row()

        row = replay()
        self.assertEqual(row["issues"], [])
        hot = row["segments"][1]
        self.assertEqual(hot["setting"]["key"], key)
        self.assertEqual(hot["setting"]["evidence"], "receipt")
        self.assertEqual(hot["setting"]["frayxel_verified_groups"], 59)
        self.assertEqual(hot["setting"]["receipt_to_readback_ms"], 22)
        self.assertEqual(hot["display_trim_ms"], dict(start=11, end=4))
        self.assertIsNone(row["pcl"])
        report = summary.markdown([row])
        self.assertIn(f"E1 1. {key}=0", report)
        self.assertIn("仅回执", report)
        self.assertIn("11.00 / 4.00", report)
        self.assertNotIn("private-id", report)
        for item, name, value in ((identity, "display_epoch", 2), (switch, "requested", 1),
                                  (switch, "receipt_qpc", 431), (switch, "end_qpc", 1040),
                                  (switch, "observed_groups", -1), (switch, "model", 1)):
            with self.subTest(field=name):
                prior, item[name] = item[name], value
                rejected = replay()
                self.assertTrue(rejected["capture"])
                self.assertIn("frayxel_unverified", rejected["issues"])
                self.assertNotIn("frayxel_verified_groups", rejected["segments"][1]["setting"])
                item[name] = prior
        del self.c["reflex"]
        self.assertNotIn("frayxel_verified_groups", replay()["segments"][1]["setting"])
        event["receipt"].update(status="unchanged", changes={})
        self.assertEqual(replay()["segments"][1]["setting"]["status"], "unchanged")
        event["receipt"].update(status="applied", changes={key: 1})
        self.assertIn("hot_segments", replay()["issues"])
        event["key"] = "untrusted|private-name"
        del event["receipt"]["changes"]
        row = replay()
        self.assertNotIn("private-name", json.dumps(row) + summary.markdown([row]))

    def test_hot_cuts_follow_visible_output_and_command_gaps(self):
        rows = session([frame(5), frame(6), frame(9, display_epoch=3, visible=False),
                        *[frame(n, display_epoch=4) for n in range(10, 16)]], header=self.c["session"])
        rows[3:3] = handoff()
        self.trace.write_text("".join(json.dumps(x) + "\n" for x in rows), encoding="utf-8")
        packets = wire([packet(n, chain=7 if n < 10 else 8) for n in range(5, 17)])
        self.npm.write_bytes(packets.encode())
        event = dict(key="NRIndependentFG", value=1, request_id="private-id", sent_qpc=119,
                     receipt_qpc=127, readback_qpc=139,
                     receipt=dict(ok=True, id="private-id", status="applied", value=1))
        segments = [dict(display_epoch=1, start_qpc=50, end_qpc=67, available=True, chain=7),
                    dict(display_epoch=4, start_qpc=98, end_qpc=160, available=True, chain=8)]
        cuts = [dict(display_epoch=epoch, start_qpc=begin, end_qpc=end, after_event=after,
                     source_frames=2, steady_state=False)
                for epoch, begin, end, after in ((1, 50, 67, None), (4, 98, 119, None), (4, 139, 160, 0))]
        self.c.update(steady_state=False, sample_kind="hot_transitions", hot_settings=[event],
                      output_rebinds=handoff(), observe_rebind=True, final_display_epoch=4,
                      presentmon=dict(chain=None, segments=segments, sha256=hashlib.sha256(packets.encode()).hexdigest()),
                      hot_intervals=cuts, start_qpc=50, end_qpc=160, source_frames=8)
        dump(self.folder / "capture.json", self.c)
        row = self.row()
        self.assertEqual(row["issues"], [])
        self.assertTrue(row["capture"])
        self.assertNotIn("display", row)
        self.assertNotIn("source", row)
        self.assertIsNone(row["accepted"]["nr"])
        self.assertEqual([x["display_epoch"] for x in row["segments"]], [1, 4, 4])
        self.assertEqual([x["source"]["frames"] for x in row["segments"]], [2, 2, 2])
        self.assertEqual(sum(x["display"]["displayed"] for x in row["segments"]), 6)
        self.assertNotIn("private-id", json.dumps(row))
        self.assertIn("E4 1. NRIndependentFG=1", summary.markdown([row]))
        for obj, key, value in ((cuts[0], "end_qpc", 68), (cuts[1], "display_epoch", 3),
                                (cuts[2], "start_qpc", 120), (event["receipt"], "id", "wrong"),
                                (segments[1], "start_qpc", 81), (cuts[1], "source_frames", 3)):
            with self.subTest(key=key):
                original, obj[key] = obj[key], value
                dump(self.folder / "capture.json", self.c)
                self.assertIn("hot_segments", self.row()["issues"])
                obj[key] = original

    def test_wrong_epoch_wire_and_counters(self):
        self.c["display_epoch"] = 99
        dump(self.folder / "capture.json", self.c)
        self.assertIn("diagnostics", self.row()["issues"])
        self.c["display_epoch"] = 1
        self.c["dev_after"]["fg"]["nvidia_vfg"]["presenter_generation"] = 2
        self.c["dev_after"]["hdr"]["accepted"] = 19
        dump(self.folder / "capture.json", self.c)
        self.npm.write_bytes(b"another run")
        row = self.row()
        self.assertIn("missing_or_changed_wire", row["issues"])
        self.assertFalse(row["display"]["available"])
        self.assertIsNone(row["accepted"]["fg_generated_presents"])
        self.assertIsNone(row["accepted"]["hdr"])
        self.assertEqual(row["accepted"]["sr_present"], 50)
        self.c["dev_after"]["response"]["state"]["process_created"] = "323"
        self.assertIsNone(summary.accepted(self.c)["nr"])

    def test_pcl_bound_to_session(self):
        data = dict(periods=dict(capture=dict(linked=1, groups=3, input_to_base=dict(n=1, p50_ms=12, p95_ms=12))),
                    counts=dict(linked=1), receipt_mismatches=0)
        self.c["reflex"] = data
        dump(self.folder / "capture.json", self.c)
        identity = dict(source_pid=10, output_pid=20, source_window=41, output_window=42, generation=1, display_epoch=1)
        path = self.folder / "reflex.json"
        dump(path, dict(data, identity=identity, qpc_frequency=1000))
        self.assertEqual(self.row()["pcl"]["input_to_base"]["p50_ms"], 12)
        identity["source_pid"] = 11
        dump(path, dict(data, identity=identity, qpc_frequency=1000))
        self.assertIn("pcl_unverified", self.row()["issues"])

    def test_cli_writes_only_new_reports(self):
        md, js = self.root / "summary.md", self.root / "summary.json"
        with patch.object(sys, "argv", ["summary", "--run", f"trial={self.root}", "--markdown", str(md), "--json", str(js)]):
            summary.main()
            self.assertIn("P95", md.read_text(encoding="utf-8"))
            self.assertEqual(json.loads(js.read_text(encoding="utf-8"))["runs"][0]["label"], "trial")
            with self.assertRaises(FileExistsError):
                summary.main()


if __name__ == "__main__":
    unittest.main()
