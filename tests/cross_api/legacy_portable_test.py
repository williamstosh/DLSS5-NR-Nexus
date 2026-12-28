"""Offline portable fixture policy checks. No desktop or game launch."""
from contextlib import ExitStack
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/game-test"))
import legacy_portable as lp
from test_xonotic import fake_pe


class Portable(unittest.TestCase):
    def setUp(self):
        lp.GAMES.mkdir(parents=True, exist_ok=True)
        games = tempfile.TemporaryDirectory(dir=lp.GAMES)
        self.addCleanup(games.cleanup)
        self.root = Path(games.name)
        self.exe = self.root / "System/LFS.exe"
        self.exe.parent.mkdir()
        fake_pe(self.exe, 32)
        (self.root / "local.ini").write_text("initial")
        workspace = tempfile.TemporaryDirectory(dir=lp.GAMES.parent)
        self.addCleanup(workspace.cleanup)
        self.base = Path(workspace.name)
        self.dll = self.base / "d3d8.dll"
        fake_pe(self.dll, 32)
        self.out = self.base / "test"
        self.req = dict(exe=str(self.exe), root=str(self.root), arguments=[], mutable=[], legacy="dx8",
                        api="dx9", adapter="d3d8to9", adapter_files={"d3d8.dll": str(self.dll)}, require=[],
                        only=True, warmup=0, seconds=0, timeout=15, region="", output=str(self.out))

    def test_adapter_only_rejects_carrier_selection(self):
        with self.assertRaisesRegex(ValueError, "AdapterOnly"):
            lp.make_plan(dict(self.req, official_carrier=str(self.base)))

    def test_d3d9_upgrade_is_explicit_and_bound_to_bridge_route(self):
        self.assertNotIn("UpgradeD3D9=", lp.bridge.source_ini("follow"))
        ini = lp.bridge.source_ini("borderless", upgrade_d3d9=True)
        self.assertIn("[NR-Nexus-Bridge]\nEnabled=1\nUpgradeD3D9=1\n[RenoDX.DLSS5]", ini)
        self.assertIn("NRFullscreenMode=1", ini)
        for change in (dict(only=True), dict(only=False, api="vk"), dict(only=False, adapter="DXVK")):
            with self.assertRaisesRegex(ValueError, "UpgradeD3D9"):
                lp.make_plan(dict(self.req, upgrade_d3d9=True, **change))

    def test_dx9_depth_request_stays_source_side_and_preserves_sr_settings(self):
        ini = self.base / "carrier.ini"
        ini.write_text("[RenoDX.DLSS5]\nNRUnifiedDLSSSR=1\nNRPresentGuides=2\n", encoding="ascii")
        for change in (dict(source_depth_dx9=3), dict(source_depth_dx9=True),
                       dict(source_depth_dx9=1), dict(source_depth_dx9=1, only=False, api="vk")):
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, "SourceDepthDX9"):
                lp.make_plan(dict(self.req, **change))

        def settings(req, base, plan):
            plan["settings"] = lp.bridge.carrier_settings(Path(req["ini"]))
            return []

        req = dict(self.req, only=False, mode="borderless", source_depth_dx9=1,
                   upgrade_d3d9=True, ini=str(ini))
        with patch.object(lp, "bridge_inputs", side_effect=settings):
            plan = lp.make_plan(req)
        self.assertEqual(plan["request"]["source_depth_dx9"], 1)
        self.assertNotIn("SourceDepthDX9", plan["settings"])
        self.assertEqual(plan["settings"]["NRUnifiedDLSSSR"], "1")
        # Only exercise the actual two configuration writers in a synthetic
        # stage; the plan's real-game assets and candidate are checked separately.
        cwd = Path(plan["cwd"])
        (cwd / lp.bridge.PROCESSOR.parent).mkdir(parents=True)
        plan["links"] = []
        with (ExitStack() as stack,
              patch.object(lp.bridge, "carrier_config", return_value={"carrier": {}}),
              patch.object(lp.carrier_guard, "fixed_inputs", return_value=ExitStack())):
            lp.setup(plan, self.out, stack)
        source = (cwd / "ReShade.ini").read_text(encoding="ascii")
        carrier = (cwd / lp.bridge.PROCESSOR.parent / "ReShade.ini").read_text(encoding="ascii")
        self.assertIn("[NR-Nexus-Bridge]\nEnabled=1\nSourceDepthDX9=1\nUpgradeD3D9=1", source)
        self.assertIn("NRFullscreenMode=1", source)
        self.assertNotIn("NRUnifiedDLSSSR", source)
        self.assertNotIn("SourceDepthDX9", carrier)
        self.assertIn("NRUnifiedDLSSSR=1", carrier)
        self.assertIn("NRPresentGuides=2", carrier)
        self.assertIn("SourceDepthDX9=2", lp.bridge.source_ini("follow", depth_dx9=2))
        self.assertNotIn("SourceDepthDX9", lp.bridge.source_ini("follow"))
        self.assertIn("SourceDepthGL=2", lp.bridge.source_ini(None, depth_gl=2))

    def test_dxvk_seed_requires_the_same_restored_image_and_dlls(self):
        old = self.base / "previous"
        cache = old / "profile/Local/dxvk"
        cache.mkdir(parents=True)
        d3d9 = self.base / "d3d9.dll"
        fake_pe(d3d9, 32)
        req = dict(self.req, api="vk", adapter="DXVK", adapter_files={"d3d8.dll": str(self.dll), "d3d9.dll": str(d3d9)})
        plan = lp.make_plan(req)
        for name, data in (("inputs", plan), ("exit", {"status": 0}), ("restoration", {"inputs_unchanged": True}),
                           ("display-boundaries", {"restored": True})):
            (old / (name + ".json")).write_text(json.dumps(data))
        req["dxvk_cache_from"] = str(old)
        for ext in (".lut", ".bin"):
            (cache / ("0123456789abcdef.dxvk" + ext)).write_bytes(b"binary")
        staged = lp.make_plan(req)
        self.assertEqual(sum(i["role"] == "dxvk-cache" for i in staged["links"]), 2)
        (cache / "other.bin").touch()
        with self.assertRaisesRegex(ValueError, "cache"):
            lp.make_plan(req)
        (cache / "other.bin").unlink()
        with d3d9.open("ab") as stream:
            stream.write(b"changed")
        with self.assertRaisesRegex(ValueError, "matching game"):
            lp.make_plan(req)

    def test_scoped_inputs(self):
        plan = lp.make_plan(self.req)
        self.assertEqual(Path(plan["cwd"]), self.out / "game/System")
        self.assertCountEqual([row["role"] for row in plan["links"]], ["asset", "config", "adapter"])
        self.assertEqual(plan["required"], ["d3d8.dll"])
        for param in (dict(root=str(lp.GAMES)), dict(exe=str(self.root / "other.exe")), dict(legacy="ddraw"),
                      dict(require=["other.dll"]), dict(mutable=["System/LFS.exe"]), dict(output=str(self.root))):
            with self.subTest(param=param), self.assertRaises(ValueError):
                lp.make_plan(dict(self.req, **param))

    def test_relative_unreal_configs_and_status_input(self):
        self.exe = self.exe.rename(self.exe.with_name("UnrealTournament.exe"))
        (self.exe.parent / "UnrealTournament.ini").write_text("[Engine.Engine]")
        (self.exe.parent / "Options.dat").write_text("local settings")
        glide = self.base / "Glide2x.dll"
        fake_pe(glide, 32)
        req = dict(self.req, exe=str(self.exe), legacy="glide2", adapter="dgVoodoo", api="dx11",
                   arguments=["ini=UnrealTournament.ini"], adapter_files={"Glide2x.dll": str(glide)},
                   mutable=["System/Options.dat"], expected_close_status=1)
        plan = lp.make_plan(req)
        self.assertEqual(Path(plan["cwd"]), self.out / "game/System")
        self.assertEqual(plan["request"]["arguments"], ["ini=UnrealTournament.ini"])
        self.assertCountEqual([Path(item["relative"]) for item in plan["links"] if item["role"] == "config"],
                              map(Path, ["game/local.ini", "game/System/UnrealTournament.ini", "game/System/Options.dat"]))
        for status in (True, -1, 1.5, "1", 0xc0000005):
            with self.subTest(status=status), self.assertRaisesRegex(ValueError, "close status"):
                lp.make_plan(dict(req, expected_close_status=status))

    def test_no_overwrite_or_wrong_bitness(self):
        fake_pe(self.exe, 64)
        with self.assertRaisesRegex(ValueError, "32-bit"):
            lp.make_plan(self.req)
        fake_pe(self.exe, 32)
        (self.exe.parent / "DXGI.DLL").write_bytes(b"existing")
        with self.assertRaisesRegex(ValueError, "Existing proxy"):
            lp.make_plan(self.req)

    def test_module_binding(self):
        plan = lp.make_plan(self.req)
        system = Path(os.environ["WINDIR"]) / "SysWOW64/d3d9.dll"
        self.assertEqual(lp.adapter_modules(plan, [system, self.dll])["missing"], ["d3d8.dll"])
        with self.assertRaisesRegex(RuntimeError, "Unexpected add-on"):
            lp.adapter_modules(plan, [system, "ReShade32.dll"])
        target = Path(plan["cwd"]) / "d3d8.dll"
        target.parent.mkdir(parents=True)
        fake_pe(target, 32)
        self.assertFalse(lp.adapter_modules(plan, [system, target])["missing"])
        target.write_bytes(b"wrong")
        with self.assertRaisesRegex(RuntimeError, "changed"):
            lp.adapter_modules(plan, [system, target])

    def test_scoped_environment(self):
        plan = lp.make_plan(self.req)
        with patch.dict(os.environ, {"VK_LAYER_PATH": "old", "RESHADE_MODULE_PATH_OVERRIDE": "old"}):
            env = lp.child_env(plan, self.out)
            self.assertNotIn("VK_LAYER_PATH", env)
            self.assertNotIn("RESHADE_MODULE_PATH_OVERRIDE", env)
            self.assertEqual(os.environ["VK_LAYER_PATH"], "old")
        for var in ("TEMP", "TMP", "TMPDIR", "USERPROFILE", "APPDATA", "LOCALAPPDATA"):
            self.assertIn(self.out, Path(env[var]).parents)
        plan["request"].update(api="vk", only=False)
        env = lp.child_env(plan, self.out)
        self.assertEqual(env["VK_ADD_IMPLICIT_LAYER_PATH"], plan["cwd"])
        self.assertEqual(Path(env["DXVK_CONFIG_FILE"]), Path(plan["cwd"]) / "dxvk.conf")
        plan["request"]["process_dpi_aware"] = True
        with patch.object(lp.bridge, "check_dpi_compatibility") as check:
            env = lp.child_env(plan, self.out)
            check.assert_called_once_with([Path(plan["cwd"]) / self.exe.name, Path(plan["cwd"]) / lp.bridge.PROCESSOR])
            self.assertEqual(env["__COMPAT_LAYER"], "HIGHDPIAWARE")
        with patch.object(lp.bridge, "check_dpi_compatibility", side_effect=ValueError("previous profile")):
            with self.assertRaisesRegex(ValueError, "previous profile"):
                lp.child_env(plan, self.out)

    def test_explicit_wsi_separate_from_reshade_and_pinned_to_mapped_image(self):
        plan = lp.make_plan(self.req)
        directory = "VulkanWSI/x86"
        name = "nexus-vulkan-wsi32.dll"
        dll = Path(plan["cwd"]) / directory / name
        dll.parent.mkdir(parents=True)
        fake_pe(dll, 32)
        layer = dict(directory=directory, dll=name, enable="VK_LAYER_OTHER,VK_LAYER_NR_Nexus_WSI",
                     files={directory + "/" + name: lp.runner.sha(dll)})
        plan["request"].update(api="vk", only=False, vulkan_wsi=layer)
        plan["required"].append(name)
        env = lp.child_env(plan, self.out)
        self.assertEqual(env["VK_ADD_IMPLICIT_LAYER_PATH"], plan["cwd"])
        self.assertEqual(Path(env["VK_ADD_LAYER_PATH"]), dll.parent)
        self.assertEqual(env["VK_LOADER_LAYERS_ENABLE"], layer["enable"])
        self.assertIn(name, lp.adapter_modules(plan, [])["missing"])
        self.assertNotIn(name, lp.adapter_modules(plan, [dll])["missing"])
        with self.assertRaisesRegex(RuntimeError, "Wrong mapped"):
            lp.adapter_modules(plan, [dll, self.base / name])

    def test_identical_or_flat_frames_are_not_motion_evidence(self):
        a = dict(sha256="a", uniform=False)
        b = dict(sha256="b", uniform=False)
        self.assertFalse(lp.distinct_frames([a, a, dict(b, uniform=True)]))
        self.assertTrue(lp.distinct_frames([a, a, b]))

    def test_no_ambiguous_or_reused_window(self):
        owned = dict(pid=10, created=20, path=str(self.exe))
        original = dict(owned, hwnd=1)
        windows = [original, dict(owned, hwnd=2, created=30)]
        with patch.object(lp.desktop, "windows", return_value=windows), patch.object(lp.desktop, "window_alive", return_value=True):
            self.assertEqual(lp.unique_window(owned), original)
            windows.append(dict(owned, hwnd=3))
            self.assertIsNone(lp.unique_window(owned))

    def test_ut348_requires_only_one_viewport_and_its_optional_log(self):
        owned = dict(pid=10, created=20, path=str(self.exe.with_name("UnrealTournament.exe")))
        windows = [dict(owned, hwnd=10), dict(owned, hwnd=20)]
        names = {10: "UnrealTournamentUnrealWLog", 20: "UnrealTournamentUnrealWWindowsViewportWindow"}
        details = lambda w: dict(available=True, dialog=False, window_class=names[w["hwnd"]])
        with (patch.object(lp.desktop, "windows", return_value=windows),
              patch.object(lp.desktop, "window_alive", return_value=True),
              patch.object(lp.carrier_guard, "source_window_details", side_effect=details)):
            self.assertEqual(lp.unique_window(owned), windows[1])
            names[10] = names[20]
            self.assertIsNone(lp.unique_window(owned))
            names[10] = "#32770"
            self.assertIsNone(lp.unique_window(owned))
            windows.pop()
            names[10] = "UnrealTournamentUnrealWLog"
            self.assertIsNone(lp.unique_window(owned))

    def test_ut348_opt_in_requires_known_source_and_private_stock_config(self):
        game = self.exe.rename(self.exe.with_name("UnrealTournament.exe"))
        (self.root / "Maps").mkdir()
        (self.root / "Maps/UT-Logo-Map.unr").write_bytes(b"map")
        user = game.with_name("User.ini")
        original = b"[Engine.Input]\r\nF6=\r\nF7=\r\n"
        user.write_bytes(original)
        game.with_name("NRTest.ini").write_bytes(b"[FirstRun]\nFirstRun=348\n[Engine.Engine]\nInput=Engine.Input\n")
        glide = self.base / "Glide2x.dll"
        fake_pe(glide, 32)
        req = dict(self.req, exe=str(game), legacy="glide2", adapter="dgVoodoo", api="dx11",
                   arguments=["UT-Logo-Map.unr", "-nosound", "ini=NRTest.ini", "userini=User.ini", "log=NRLog.log"],
                   adapter_files={"Glide2x.dll": str(glide)}, unreal_tournament_demo=True)
        with self.assertRaisesRegex(ValueError, "reviewed UT 348"):
            lp.make_plan(req)
        with patch.object(lp, "UT348_EXE", lp.runner.sha(game)), patch.object(lp, "UT348_USER", lp.runner.sha(user)):
            plan = lp.make_plan(req)
            for param in (dict(expected_close_status=0), dict(arguments=req["arguments"] + ["exec=other.txt"]),
                          dict(arguments=req["arguments"][:3] + ["userini=../User.ini", "log=NRLog.log"])):
                with self.subTest(param=param), self.assertRaisesRegex(ValueError, "reviewed UT 348"):
                    lp.make_plan(dict(req, **param))
            cwd = Path(plan["cwd"])
            cwd.mkdir(parents=True)
            staged = cwd / "User.ini"
            staged.hardlink_to(user)
            with self.assertRaisesRegex(ValueError, "private stock"):
                lp.bind_ut348_exit(cwd, plan["ut348"])
            staged.unlink()
            staged.write_bytes(original)
            self.assertEqual(lp.bind_ut348_exit(cwd, plan["ut348"]), lp.runner.sha(staged))
            self.assertEqual(staged.read_bytes(), original.replace(b"F6=", b"F6=OnRelease Exit"))
            self.assertEqual(user.read_bytes(), original)
            with self.assertRaisesRegex(ValueError, "private stock"):
                lp.bind_ut348_exit(cwd, plan["ut348"])

    def test_stable_client_and_announcement_before_binding(self):
        self.out.mkdir()
        window = dict(pid=55, created=100, hwnd=44, path=str(self.exe))
        small, large = (0, 0, 640, 480), (0, 0, 3840, 2160)
        first, second = (66, 1), (77, 2)
        proc = Mock(pid=55, _handle=121)
        proc.poll.return_value = None
        carrier = Mock(source=window, identity=dict(pid=77, generation=2))
        tick = [0]
        rows = [(None, first), (small, first), (large, first), (large, second), (large, second), (large, second)]

        def rect(_):
            value = rows[tick[0]][0]
            if value is None:
                raise lp.desktop.ClientAreaUnavailable("initial resize")
            return value

        with (patch.object(lp.time, "monotonic", side_effect=lambda: tick[0]),
              patch.object(lp.time, "sleep", side_effect=lambda _: tick.__setitem__(0, tick[0] + 1)),
              patch.object(lp.desktop, "_same_handle", return_value=True),
              patch.object(lp.desktop, "require_foreground"),
              patch.object(lp.desktop, "client_screen_rect", side_effect=rect),
              patch.object(lp.carrier_guard, "source_marker", side_effect=lambda *_: rows[tick[0]][1]),
              patch.object(lp, "unique_window", return_value=window)):
            lp.bind_stable_carrier(proc, carrier, self.out, 2, 7)
            carrier.bind.assert_called_once_with()
            self.assertEqual(tick[0], 5)
            receipt = json.loads((self.out / "carrier-prebind.json").read_text("utf-8"))
            self.assertTrue(receipt["stable"])
            self.assertIsNone(receipt["changes"][0]["client_rect"])
            self.assertEqual([row["marker"] for row in receipt["changes"]], [None, [66, 1], [66, 1], [77, 2]])
            tick[0] = 0
            with self.assertRaises(TimeoutError):
                lp.bind_stable_carrier(proc, carrier, self.out, 2, 4)
            carrier.bind.assert_called_once_with()
            tick[0] = 1
            with self.assertRaisesRegex(RuntimeError, "announcement changed"):
                lp.require_bound_source(carrier)

    def test_engine_exit_requires_sample_identity_foreground_and_shutdown_log(self):
        for case in ("normal", "failed_sample", "changed_window", "lost_focus", "changed_binding", "timeout", "bad_log"):
            with self.subTest(case=case), ExitStack() as stack:
                out = self.base / case
                cwd = out / "game/System"
                cwd.mkdir(parents=True)
                source = cwd / "UnrealTournament.exe"
                window = dict(pid=55, created=100, hwnd=44, path=str(source))
                proc = Mock(pid=55, _handle=121, returncode=0)
                proc.poll.return_value = None
                plan = dict(request=self.req, cwd=str(cwd), source={"path": str(source)}, ut348={"key": "F6"})
                binding = "F6=OnRelease Exit" if case != "changed_binding" else "F6=Other"
                (cwd / "User.ini").write_text("[Engine.Input]\n" + binding + "\n")
                if case != "bad_log":
                    (cwd / "NRLog.log").write_text("Init: Version: 348\nExit: Game engine shut down\nExit: Exiting.\n")

                def fake(obj, name, **kwargs):
                    return stack.enter_context(patch.object(obj, name, **kwargs))

                fake(lp.runner, "query_processes", return_value=[])
                fake(lp.subprocess, "Popen", return_value=proc)
                fake(lp.desktop, "_process_times", side_effect=[(100, 0, 0, 0), (100, 200, 0, 0)])
                fake(lp.desktop, "_path", return_value=str(source))
                fake(lp.desktop, "_same_handle", return_value=True)
                fake(lp.desktop, "grant_foreground_permission", return_value={})
                fake(lp.desktop, "ensure_foreground", return_value={})
                fake(lp, "find_window", return_value=window)
                fake(lp, "unique_window", return_value=None if case == "changed_window" else window)
                fake(lp, "observe", side_effect=RuntimeError("failed sample") if case == "failed_sample" else None)
                fake(lp, "display_snapshot", return_value={})
                fake(lp, "display_restored", return_value=True)
                fake(lp.desktop, "_wait_exit", return_value=case != "timeout")
                key = fake(lp.desktop, "key", side_effect=RuntimeError("lost focus") if case == "lost_focus" else None)
                recovery = fake(lp, "close_source", return_value="normal_exit_confirmed")
                if case == "normal":
                    lp.execute(plan, out, None, stack, None)
                else:
                    with self.assertRaises(RuntimeError):
                        lp.execute(plan, out, None, stack, None)
                if case in ("changed_window", "failed_sample", "changed_binding"):
                    key.assert_not_called()
                else:
                    key.assert_called_once_with(window, "F6", .05, activate=False)
                self.assertEqual(recovery.called, case not in ("normal", "bad_log"))
                receipt = json.loads((out / "exit.json").read_text("utf-8"))
                self.assertEqual(receipt["close_status_accepted"], case == "normal")
                self.assertEqual(receipt["ut348_exit"]["confirmed"], case in ("normal", "bad_log"))

    def test_tr2_requires_real_shortcut_and_zero_exit_without_fallback(self):
        import tr2_demo
        for case in ("normal", "failed_sample", "changed_window", "wrong_image", "lost_focus",
                     "timeout", "forced", "wrong_status", "automatic", "unknown_notice"):
            with self.subTest(case=case), ExitStack() as stack:
                out = self.base / case
                cwd = out / "game"
                cwd.mkdir(parents=True)
                source = cwd / "TOMB2.EXE"
                window = dict(pid=55, created=100, hwnd=44, path=str(source))
                other = dict(window, hwnd=45, title="Unknown notice")
                status = 1 if case in ("forced", "wrong_status") else 0
                proc = Mock(pid=55, _handle=121, returncode=status)
                proc.poll.return_value = status if case == "automatic" else None
                req = dict(self.req, legacy="dx2", adapter="dgVoodoo", api="dx11")
                plan = dict(request=req, cwd=str(cwd), source={"path": str(source),
                            "sha256": "wrong" if case == "wrong_image" else tr2_demo.EXE_SHA256},
                            tr2_demo={})

                def fake(obj, name, **kwargs):
                    return stack.enter_context(patch.object(obj, name, **kwargs))

                fake(lp.runner, "query_processes", return_value=[])
                fake(lp.subprocess, "Popen", return_value=proc)
                fake(lp.desktop, "_process_times", side_effect=[(100, 0, 0, 0), (100, 200, 0, 0)])
                fake(lp.desktop, "_path", return_value=str(source))
                fake(lp.desktop, "_same_handle", return_value=True)
                fake(lp.desktop, "grant_foreground_permission", return_value={})
                fake(lp.desktop, "ensure_foreground", return_value={})
                fake(lp, "find_window", return_value=window)
                fake(lp, "unique_window", side_effect=[window, other] if case == "unknown_notice"
                     else [None] if case == "changed_window" else [window, None])
                fake(lp, "observe", side_effect=RuntimeError("failed sample") if case == "failed_sample" else None)
                fake(lp, "display_snapshot", return_value={})
                fake(lp, "display_restored", return_value=True)
                fake(lp.desktop, "_wait_exit", return_value=case not in ("timeout", "forced", "unknown_notice"))
                fake(lp.carrier_guard, "source_window_details", return_value=dict(available=True, dialog=True))
                fake(tr2_demo, "setup_controls", return_value=[dict(id=1, kind="Button", text="Unknown")])
                key = fake(tr2_demo, "quit_shortcut",
                           side_effect=RuntimeError("lost focus") if case == "lost_focus" else None)
                action = fake(tr2_demo, "configure_dialog")
                recovery = fake(lp, "close_source", return_value=(
                    "owned_process_terminated" if case == "forced" else "normal_exit_confirmed"))
                if case == "normal":
                    lp.execute(plan, out, None, stack, None)
                else:
                    with self.assertRaises(RuntimeError):
                        lp.execute(plan, out, None, stack, None)
                receipt = json.loads((out / "exit.json").read_text("utf-8"))
                self.assertEqual(receipt["status"], status)
                self.assertEqual(receipt["close_status_accepted"], case == "normal")
                shortcut = receipt["tr2_exit"]
                self.assertEqual(shortcut["confirmed"], case in ("normal", "wrong_status"))
                self.assertEqual(shortcut["sent"], case in ("normal", "timeout", "forced", "wrong_status",
                                                            "unknown_notice"))
                self.assertEqual(key.called, shortcut["sent"] or case == "lost_focus")
                self.assertEqual(recovery.called, case not in ("normal", "wrong_status", "automatic"))
                self.assertEqual("remaining_window" in shortcut, case == "unknown_notice")
                action.assert_not_called()

    def test_tr2_exit_advert_is_owned_exactly_once_and_waited(self):
        import tr2_demo
        for case in ("advert", "timeout", "old_renderer", "foreign_pid", "foreign_created",
                     "foreign_path", "other_dialog", "extra_button", "replaced", "click_failure"):
            with self.subTest(case=case), ExitStack() as stack:
                owned = dict(pid=55, created=100, path=str(self.exe))
                render = dict(owned, hwnd=44, title="Tomb Raider II")
                advert = dict(owned, hwnd=45, title="Tomb Raider II Demo")
                details = dict(available=True, dialog=True, window_class="#32770")
                controls = [dict(hwnd=46, id=1, kind="Button", text="OK", enabled=True),
                            dict(hwnd=47, id=1096, kind="Dude:TombRaiderII:DWWndClass", text="", enabled=True)]
                if case == "foreign_pid":
                    advert["pid"] += 1
                elif case == "foreign_created":
                    advert["created"] += 1
                elif case == "foreign_path":
                    advert["path"] += ".other"
                elif case == "other_dialog":
                    details["window_class"] = "unknown"
                elif case == "extra_button":
                    controls.append(dict(hwnd=48, id=2, kind="Button", text="Cancel", enabled=True))
                proc = Mock(pid=55, _handle=121, returncode=0)
                plan = dict(request=dict(self.req, legacy="dx2", adapter="dgVoodoo", api="dx11"),
                            source=dict(sha256=tr2_demo.EXE_SHA256))
                def fake(obj, name, **kwargs):
                    return stack.enter_context(patch.object(obj, name, **kwargs))
                fake(lp.desktop, "_same_handle", return_value=True)
                fake(lp, "unique_window", side_effect=[render, advert, None if case == "replaced" else advert])
                fake(lp.carrier_guard, "source_window_details", return_value=details)
                fake(tr2_demo, "setup_controls", return_value=controls)
                obsolete = fake(lp.desktop, "window_exists", return_value=case == "old_renderer")
                wait = fake(lp.desktop, "_wait_exit", side_effect=[False, case != "timeout"])
                def send(_, receipt):
                    receipt["events_inserted"] = 4
                shortcut = fake(tr2_demo, "quit_shortcut", side_effect=send)
                confirm = fake(tr2_demo, "configure_dialog",
                               side_effect=RuntimeError("lost focus before IDOK") if case == "click_failure" else None)
                receipt = dict(sent=False, confirmed=False)
                self.assertEqual(lp.tr2_exit(proc, owned, render, None, plan, receipt), case == "advert")
                shortcut.assert_called_once_with(render, receipt)
                self.assertTrue(receipt["sent"])
                self.assertEqual(receipt["remaining_window"]["window"], advert)
                attempted = case in ("advert", "timeout", "click_failure")
                if attempted:
                    confirm.assert_called_once_with(advert, "demo_notice")
                else:
                    confirm.assert_not_called()
                self.assertEqual(wait.call_count, 2 if case in ("advert", "timeout") else 1)
                if case in ("advert", "timeout", "click_failure", "replaced"):
                    notice = receipt["demo_notice"]
                    self.assertEqual(notice["resource"], 129)
                    self.assertEqual(notice["sent"], case in ("advert", "timeout"))
                    self.assertEqual(notice["confirmed"], case == "advert")
                else:
                    self.assertNotIn("demo_notice", receipt)
                if case in ("old_renderer", "advert", "timeout", "replaced", "click_failure"):
                    obsolete.assert_called_once_with(render["hwnd"])

    def test_changed_handle_prevents_termination(self):
        plan = lp.make_plan(self.req)
        fake = Mock(pid=55, _handle=121)
        fake.poll.return_value = None
        with ExitStack() as stack:
            stack.enter_context(patch.object(lp, "display_snapshot", return_value={}))
            stack.enter_context(patch.object(lp.runner, "query_processes", return_value=[]))
            stack.enter_context(patch.object(lp.subprocess, "Popen", return_value=fake))
            stack.enter_context(patch.object(lp.desktop, "_process_times", return_value=(100, 0, 0, 0)))
            stack.enter_context(patch.object(lp.desktop, "_path", return_value=str(Path(plan["cwd"]) / self.exe.name)))
            stack.enter_context(patch.object(lp.desktop, "grant_foreground_permission", return_value={"granted": False}))
            stack.enter_context(patch.object(lp, "find_window", side_effect=RuntimeError("no render window")))
            stack.enter_context(patch.object(lp.desktop, "_same_handle", return_value=False))
            close = stack.enter_context(patch.object(lp.desktop, "close_owned_or_terminate"))
            with self.assertRaisesRegex(RuntimeError, "changed source identity"):
                lp.execute(plan, self.out, None, stack, None)
            close.assert_not_called()
            self.assertFalse((self.out / "exit.json").exists())

    def test_display_boundary_modes_and_topology(self):
        self.assertEqual(lp.ct.sizeof(lp.DisplayMode), 220)
        self.assertEqual(lp.DisplayMode.frequency.offset, 184)

        def info(monitor, ptr):
            ptr._obj.szDevice = "MockDisplay"
            ptr._obj.rcMonitor = lp.wt.RECT(-1920, 0, 0, 1080)
            return True

        def read(device, selector, ptr):
            self.assertEqual((device, ptr._obj.size, ptr._obj.extra), ("MockDisplay", 220, 0))
            ptr._obj.width, ptr._obj.height = 1920, 1080
            ptr._obj.frequency = {0xffffffff: 120, 0xfffffffe: 60}[selector]
            return True

        with patch.object(lp.desktop, "u") as user:
            user.EnumDisplayMonitors.side_effect = lambda dc, rect, collect, data: collect(15, None, None, data)
            user.GetMonitorInfoW.side_effect = info
            user.GetDpiForSystem.return_value = 144
            user.EnumDisplaySettingsW.side_effect = read
            before, after = lp.display_snapshot(), lp.display_snapshot()
            self.assertTrue(lp.display_restored(before, after))
            display = after["monitors"]["MockDisplay"]
            self.assertEqual([display["current"]["hz"], display["registry"]["hz"]], [120, 60])
            self.assertEqual(display["rect"], [-1920, 0, 0, 1080])
            display["current"]["width"] = 1280
            self.assertFalse(lp.display_restored(before, after))
            display["registry"] = None
            self.assertIsNone(lp.display_restored(before, after))
            self.assertFalse(lp.display_restored(before, dict(before, monitors={})))
            self.assertFalse(lp.display_restored(before, dict(before, system_dpi=96)))

    def test_only_sampled_confirmed_close_accepts_nonzero(self):
        mode = dict(system_dpi=144, monitors={"MockDisplay": dict(current={"hz": 120}, registry={"hz": 60})})
        for case in ("normal", "missing_option", "automatic", "explicit_zero", "forced", "lost_window", "failed_post",
                     "sample_error", "wrong_status", "default_success", "display_changed"):
            with self.subTest(case=case), ExitStack() as stack:
                out = self.base / case
                req = dict(self.req, output=str(out))
                if case not in ("missing_option", "default_success"):
                    req["expected_close_status"] = 0 if case == "explicit_zero" else 1
                plan = lp.make_plan(req)
                path = str(Path(plan["cwd"]) / self.exe.name)
                window = dict(pid=55, created=100, hwnd=44, path=path)
                status = 0 if case in ("default_success", "wrong_status", "explicit_zero") else 1
                proc = Mock(pid=55, _handle=121, returncode=status)
                proc.poll.return_value = status if case in ("automatic", "explicit_zero") else None

                def fake(obj, name, **kwargs):
                    return stack.enter_context(patch.object(obj, name, **kwargs))

                fake(lp.runner, "query_processes", return_value=[])
                fake(lp.subprocess, "Popen", return_value=proc)
                fake(lp.desktop, "_process_times", side_effect=[(100, 0, 0, 0), (100, 200, 0, 0)])
                fake(lp.desktop, "_path", return_value=path)
                fake(lp.desktop, "_same_handle", return_value=True)
                fake(lp.desktop, "window_alive", return_value=case != "lost_window")
                fake(lp.desktop, "grant_foreground_permission", return_value={"granted": False})
                fake(lp.desktop, "ensure_foreground", return_value={"hwnd": 44})
                fake(lp, "find_window", return_value=window)
                fake(lp, "unique_window", return_value=dict(window, hwnd=45))
                user = fake(lp.desktop, "u")
                user.PostMessageW.return_value = case != "failed_post"
                wait = fake(lp.desktop, "_wait_exit", return_value=case != "forced")
                fallback = fake(lp.desktop, "close_owned_or_terminate", return_value=(
                    "owned_process_terminated" if case == "forced" else "normal_exit_confirmed"))
                fake(lp, "observe", side_effect=RuntimeError("sample failed") if case == "sample_error" else None)
                fake(lp, "display_snapshot", side_effect=[mode, dict(mode, system_dpi=96) if case == "display_changed" else mode])
                if case in ("normal", "default_success"):
                    lp.execute(plan, out, None, stack, None)
                    user.PostMessageW.assert_called_once_with(44, 0x10, 0, 0)
                    wait.assert_called_once_with(121, 8000)
                    fallback.assert_not_called()
                else:
                    with self.assertRaises(RuntimeError):
                        lp.execute(plan, out, None, stack, None)
                receipt = json.loads((out / "exit.json").read_text("utf-8"))
                self.assertEqual(receipt["status"], proc.returncode)
                self.assertEqual(receipt["sample_completed"], case != "sample_error")
                self.assertEqual(receipt["close_status_accepted"], case in ("normal", "default_success", "display_changed"))
                result = json.loads((out / "display-boundaries.json").read_text("utf-8"))
                self.assertEqual(result["restored"], case != "display_changed")

    def test_capture_binds_source_and_processor_windows(self):
        self.out.mkdir()
        source = dict(pid=15, hwnd=30, path="fixture.exe", created=40)
        proc = Mock(pid=15, _handle=11)
        proc.poll.return_value = None
        carrier = Mock(identity=dict(pid=16, path="carrier.exe", created=50, generation=1), source=source)
        first = dict(pid=15, hwnd=30, dpi=96, client_rect=[100, 200, 740, 680], window_rect=[98, 180, 742, 682])
        physical = dict(pid=16, hwnd=60, dpi=144, client_rect=[100, 200, 740, 680], window_rect=[100, 200, 740, 680])
        with (patch.object(lp, "display_snapshot", return_value=dict(system_dpi=144)),
              patch.object(lp.desktop, "_same_handle", return_value=True),
              patch.object(lp.desktop, "ensure_foreground", return_value={}),
              patch.object(lp.desktop, "require_foreground"),
              patch.object(lp.carrier_guard, "source_marker", return_value=(16, 1)),
              patch.object(lp.desktop, "modules", return_value=[]),
              patch.object(lp.desktop, "capture", return_value=dict(std_luma=8)),
              patch.object(lp.runner, "sha", side_effect=["frame-0", "frame-1"]),
              patch.object(lp, "adapter_modules", return_value=dict(missing=[], renderer=["mock"])),
              patch.object(lp.bridge, "window_geometry", side_effect=[first, first, physical]) as geometry,
              patch.object(lp.time, "sleep"), patch.object(lp, "sample_carrier", return_value=60)):
            lp.observe(proc, source, carrier, dict(request={"seconds": 1}), self.out,
                       lp.time.monotonic() + 5, None, {})
            geometry.assert_called_with(dict(carrier.identity, hwnd=60))
        evidence = json.loads((self.out / "display-boundaries.json").read_text("utf-8"))
        self.assertEqual(evidence["capture"]["source"], first)
        self.assertEqual(evidence["capture_end"]["carrier"], physical)


if __name__ == "__main__":
    unittest.main()
