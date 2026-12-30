"""Synthetic dual-process guard tests. No game launch, desktop interaction or driver changes."""
from contextlib import ExitStack
import ctypes
from datetime import datetime
import json
import os
from pathlib import Path
import subprocess
import sys
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

import carrier_guard
import desktop
import runner
import steam_game

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from project_temp import project_temporary_directory


class CarrierTests(unittest.TestCase):
    def setUp(self):
        stack = ExitStack()
        self.addCleanup(stack.close)
        self.base = Path(stack.enter_context(project_temporary_directory()))
        self.root = self.base / "Mock Game"
        self.output = self.root / "NR-Nexus-Carrier"
        self.build = self.base / "Release"
        self.out = self.base / "run"
        self.out.mkdir()
        self.exe = self.root / "game.exe"
        self.processor = self.output / "nexus-carrier.exe"
        self.front = self.root / carrier_guard.BRIDGE
        self.addon = self.output / steam_game.MODULES[0]
        self.host = self.root / "dxgi.dll"
        self.proxy = self.output / "dxgi.dll"
        self.source = dict(pid=104, created=120000000000000000, hwnd=46, path=str(self.exe))
        self.row = dict(ProcessId=308, ParentProcessId=104, ExecutablePath=str(self.processor),
                        CommandLine=f'"{self.processor}" --session 64')
        self.times = Mock(return_value=(self.source["created"] + 100, 0))
        self.layer = self.base / "Layer/ReShade64.dll"
        self.manifest = self.base / "appmanifest.acf"
        for path in (self.exe, self.processor, self.front, self.addon, self.host, self.proxy, self.layer,
                     self.output / steam_game.MODULES[1], self.manifest, self.base / "steam.exe"):
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(path.name.encode("utf8"))
        for path in (self.processor, self.front, self.addon, self.output / steam_game.MODULES[1]):
            relative = Path("bridge") / path.name if path in (self.processor, self.front) else path.relative_to(self.output)
            candidate = self.build / relative
            candidate.parent.mkdir(parents=True, exist_ok=True)
            candidate.write_bytes(path.read_bytes())
        for directory in (self.root, self.output):
            (directory / "ReShade.ini").write_text("[GENERAL]\n", encoding="utf8")
        self.log = self.root / "ReShade.log"
        self.header = f"Initializing crosire's ReShade loaded from '{self.host}' into '{self.exe}' (0)\n"
        self.marker = "NR-BRIDGE source_pid=104 source_hwnd=46 api=dx11 carrier_pid=308 generation=9\n"
        self.log.write_text(self.header + self.marker, encoding="utf8")
        self.args = SimpleNamespace(game="stray", scene="window", launch_arg=[], carrier=True,
                                    candidate_dir=self.build, capture_seconds=0, capture_script=None)
        stack.enter_context(patch.dict(os.environ, LOCALAPPDATA=str(self.base / "Local")))
        stack.enter_context(patch.object(steam_game.winreg, "OpenKey"))
        stack.enter_context(patch.object(steam_game.winreg, "QueryValueEx", return_value=(str(self.base), 1)))
        stack.enter_context(patch.object(steam_game, "discover_install",
                                         return_value=(self.base, self.exe, self.manifest, 1)))
        self.inventory = stack.enter_context(patch.object(runner, "process_inventory", return_value=[]))
        self.cfg = steam_game.resolve_target(self.args)
        self.inventory.return_value = [self.row]
        self.watch = carrier_guard.Carrier(self.cfg, self.source, self.out)
        stack.callback(self.watch.close)
        self.close_handle = Mock()

        def retain(lifetime, pid, path):
            self.assertEqual((pid, path), (308, self.processor))
            lifetime.callback(self.close_handle)
            return self.times

        stack.enter_context(patch.object(desktop, "retain_process_lifetime", side_effect=retain))
        stack.enter_context(patch.object(desktop, "window_alive", return_value=True))
        stack.enter_context(patch.object(desktop, "same_process", return_value=True))
        self.source_paths = [self.exe, self.front, self.host, Path(os.environ["WINDIR"]) / "System32/dxgi.dll"]
        self.child_paths = [self.processor, self.addon, self.proxy]
        stack.enter_context(patch.object(desktop, "modules", side_effect=lambda owner:
            self.source_paths if owner["pid"] == 104 else self.child_paths))

    def test_preflight_seals_both_installations_and_restore_waits_for_carrier(self):
        self.assertEqual(self.cfg["required_module"], carrier_guard.BRIDGE)
        self.assertEqual(self.cfg["restore_wait_executables"], [str(self.processor)])
        for path in (self.front, self.host, self.proxy, self.processor, self.addon, self.output / steam_game.MODULES[1]):
            self.assertIn(str(path), self.cfg["lock_files"])
            self.assertEqual(self.cfg["carrier"]["hashes"][str(path)], runner.sha(path))
        config = self.output / "ReShade.ini"
        preset = self.root / "ReShadePreset.ini"
        inventories = iter([[], [], [self.row], [], [], []])
        self.inventory.side_effect = lambda exe: next(inventories)
        with patch.object(runner.time, "sleep", side_effect=lambda delay:
                          self.assertEqual(config.read_bytes(), b"active")) as wait, patch("builtins.print"):
            with runner.protected_game_run(self.cfg, self.out, runner.protected_game_files(self.cfg)):
                runner.dump(self.out / "owned-process.json", self.source)
                config.write_bytes(b"active")
                preset.write_bytes(b"generated")
        wait.assert_called_once()
        self.assertTrue((self.out / "carrier-inventory-exit.json").is_file())
        self.assertEqual(config.read_text(encoding="utf8"), "[GENERAL]\n")
        self.assertFalse(preset.exists())

    def legacy_files(self):
        self.inventory.return_value = []
        self.args.game = "portal2"
        self.args.bridge_root = self.root
        runner.dump(self.root / "bridge-inputs.json", dict(portalBinProxy=False))
        self.args.windowed = True
        self.exe = self.base / "install/portal2.exe"
        self.exe.parent.mkdir()
        self.exe.write_bytes(b"game")
        self.host = self.exe.with_name("d3d9.dll")
        self.host.write_bytes(b"proxy")
        self.exe.with_name("dxgi.dll").write_bytes(b"proxy")
        self.front = self.root / carrier_guard.BRIDGE32
        self.front.write_bytes(b"frontend")
        (self.build / "bridge" / self.front.name).write_bytes(self.front.read_bytes())
        self.redirect = self.exe.with_name("ReShade.ini")
        self.redirect.write_text("[INSTALL]\nBasePath=" + str(self.root), encoding="utf8")
        self.location = (self.base, self.exe.parent, self.exe, self.manifest, 1)
        self.source["path"] = str(self.exe)
        self.header = f"ReShade loaded from '{self.host}' into '{self.exe}'\n"
        self.marker = self.marker.replace("dx11", "dx9").rstrip() + " route=9ex bits=32 size=1280x720\n"
        self.log.write_text(self.header + self.marker, encoding="utf8")

    def test_x86_source_base_and_wow64_modules_bind_the_real_proxy(self):
        self.legacy_files()
        cfg = steam_game.resolve_target(self.args, location=self.location)
        self.assertEqual(cfg["required_module"], carrier_guard.BRIDGE32)
        self.assertEqual(cfg["steam_args"], ["-game", "portal2", "-steam", "-novid", "-windowed", "-w", "1280", "-h", "720"])
        self.assertEqual(cfg["carrier"]["source_log"], str(self.log))
        self.assertNotIn(str(self.redirect), cfg["restorable_files"])
        self.assertFalse(set(cfg["carrier"]["hashes"]) & set(cfg["lock_files"]))
        system = Path(os.environ["WINDIR"])
        self.inventory.return_value = [self.row]
        self.source_paths[:] = [self.exe, self.front, self.host, system / "SysWOW64/d3d9.dll"]
        self.watch = carrier_guard.Carrier(cfg, self.source, self.out)
        self.addCleanup(self.watch.close)
        with runner.protected_game_run(cfg, self.out, runner.protected_game_files(cfg)):
            self.watch.bind()
            with self.assertRaises(PermissionError):
                self.addon.write_bytes(b"drift")
            self.assertEqual(self.watch.identity["api"], "dx9")
        self.log.write_text(self.header + self.marker.replace("bits=32", "bits=64"), encoding="utf8")
        with self.assertRaisesRegex(RuntimeError, "bitness"):
            carrier_guard.source_marker(cfg["carrier"], self.source)
        self.redirect.write_text("[INSTALL]\nBasePath=..", encoding="utf8")
        self.inventory.return_value = []
        with self.assertRaisesRegex(ValueError, "bridge root"):
            steam_game.resolve_target(self.args, location=self.location)

    def test_carrier_capture_hold_rejects_short_budget_without_other_script_restrictions(self):
        from static_capture import CARRIER_CAPTURE_MIN_HOLD

        self.args.capture_script = Path(steam_game.__file__).with_name("carrier_capture.py")
        for hold in (10, 25, CARRIER_CAPTURE_MIN_HOLD - 1):
            with self.subTest(hold=hold):
                self.args.capture_seconds = hold
                with self.assertRaisesRegex(ValueError, f"requires at least {CARRIER_CAPTURE_MIN_HOLD} seconds"):
                    steam_game.validate_target(self.args)
        for hold in (CARRIER_CAPTURE_MIN_HOLD, 65):
            self.args.capture_seconds = hold
            steam_game.validate_target(self.args)
        self.args.capture_seconds = 10
        self.args.capture_script = Path(steam_game.__file__).with_name("bridge_control_capture.py")
        steam_game.validate_target(self.args)
        same_name = self.base / "carrier_capture.py"
        same_name.write_text("# unrelated collector", encoding="utf8")
        self.args.capture_script = same_name
        steam_game.validate_target(self.args)
        self.args.capture_script, self.args.capture_seconds = None, 0
        steam_game.validate_target(self.args)

    def test_portal_no_msaa_preserves_video_configuration(self):
        self.legacy_files()
        self.args.portal_no_msaa = True
        self.args.width, self.args.height = 1920, 1080
        video = self.exe.parent / "portal2/cfg/video.txt"
        video.parent.mkdir(parents=True)
        video.write_bytes(b'"setting.mat_antialias" "4"\n')
        cfg = steam_game.resolve_target(self.args, location=self.location)
        self.assertEqual(cfg["steam_args"], [
            "-game", "portal2", "-steam", "-novid", "-windowed", "-w", "1920", "-h", "1080",
            "+mat_antialias", "1", "+mat_aaquality", "0"])
        self.assertIn(str(video), cfg["restorable_files"])
        self.assertNotIn(str(video), cfg["lock_files"])
        with runner.protected_game_run(cfg, self.out, runner.protected_game_files(cfg)):
            video.write_bytes(b'"setting.mat_antialias" "1"\n')
        self.assertEqual(video.read_bytes(), b'"setting.mat_antialias" "4"\n')
        self.args.game = "portal2-vulkan"
        with self.assertRaisesRegex(ValueError, "portal-no-msaa"):
            steam_game.validate_target(self.args)
        self.args.game, self.args.recover_bridge = "portal2", True
        with self.assertRaisesRegex(ValueError, "portal-no-msaa"):
            steam_game.validate_target(self.args)

    def test_4k_launch_modes_are_explicit_and_api_specific(self):
        self.legacy_files()
        self.args.width, self.args.height, self.args.windowed = 3840, 2160, False
        cases = {
            "portal2": ["-windowed", "-noborder", "-w", "3840", "-h", "2160"],
            "portal2-vulkan": ["-fullscreen", "-w", "3840", "-h", "2160"],
            "just-cause-2": ["/windowed", "/borderless", "/widthw=3840", "/heightw=2160"],
            "batman-dx11": ["-fullscreen", "-ResX=3840", "-ResY=2160"],
            "batman-dx9": ["-fullscreen", "-ResX=3840", "-ResY=2160"],
            "crysis64-dx10": ["+r_fullscreen", "1", "+r_width", "3840", "+r_height", "2160"],
        }
        for game, flags in cases.items():
            self.args.game = game
            self.args.borderless = game in ("portal2", "just-cause-2")
            self.args.fullscreen = not self.args.borderless
            cfg = dict(steam_build_id="251893")
            self.assertEqual(steam_game.display_arguments(cfg, steam_game.PROFILES[game], self.args), flags)
            self.assertEqual(cfg["display_request"]["height"], 2160)
        self.args.game = "just-cause-2"
        self.assertEqual(steam_game.resolve_target(self.args, location=(*self.location[:-1], 251893))["steam_args"],
                         ["/fullscreen", "/widthfs=3840", "/heightfs=2160"])
        with self.assertRaisesRegex(ValueError, "251893"):
            steam_game.resolve_target(self.args, location=self.location)
        self.args.windowed = True
        with self.assertRaisesRegex(ValueError, "only one"):
            steam_game.validate_target(self.args)
        self.args.fullscreen = False
        self.assertEqual(steam_game.resolve_target(self.args, location=(*self.location[:-1], 251893))["steam_args"],
                         ["/windowed", "/widthw=3840", "/heightw=2160"])
        self.args.height = 0
        with self.assertRaisesRegex(ValueError, "both"):
            steam_game.validate_target(self.args)

    def test_tomb_build_9573671_refuses_window_and_loop_before_launch(self):
        self.legacy_files()
        self.args.game, self.args.scene = "tomb-raider-2013", "benchmark"
        self.args.complete_benchmark = True
        location = (*self.location[:-1], "9573671")
        with self.assertRaisesRegex(ValueError, "-SourceWindowed"):
            steam_game.resolve_target(self.args, location=location)
        self.args.windowed = self.args.complete_benchmark = False
        with self.assertRaisesRegex(ValueError, "-CompleteBenchmark"):
            steam_game.resolve_target(self.args, location=location)
        self.args.complete_benchmark = True
        (self.exe.parent / "bigfile.000.tiger").write_bytes(b"graphics")
        cfg = steam_game.resolve_target(self.args, location=location)
        command = [str(self.exe), *cfg["steam_args"]]
        steam_game.prepare_benchmark(cfg, self.out, command)
        self.assertEqual(command, [str(self.exe), "-benchmark"])

    def test_jc2_size_syntax_changes_only_the_explicit_launch_dimensions(self):
        self.legacy_files()
        self.args.game = "just-cause-2"
        self.args.width, self.args.height = 1920, 1080
        location = (*self.location[:-1], 251893)
        for mode, flags in (("windowed", ["/windowed"]), ("fullscreen", ["/fullscreen"]),
                            ("borderless", ["/windowed", "/borderless"])):
            self.args.windowed = mode == "windowed"
            self.args.fullscreen = mode == "fullscreen"
            self.args.borderless = mode == "borderless"
            suffix = "fs" if self.args.fullscreen else "w"
            for syntax, keys in ((None, ("width" + suffix, "height" + suffix)),
                                 ("common", ("width", "height")),
                                 ("mixed", ("Width" + suffix.upper(), "Height" + suffix.upper()))):
                self.args.jc2_size_syntax = syntax
                cfg = steam_game.resolve_target(self.args, location=location)
                self.assertEqual(cfg["steam_args"], flags + [f"/{keys[0]}=1920", f"/{keys[1]}=1080"])
                self.assertEqual(cfg.get("jc2_size_syntax"), syntax)
                self.assertEqual(cfg["display_request"], dict(mode=mode, width=1920, height=1080))
        with self.assertRaisesRegex(ValueError, "251893"):
            steam_game.resolve_target(self.args, location=self.location)

    def test_jc2_size_syntax_requires_a_new_jc2_launch_with_a_mode_and_both_dimensions(self):
        self.legacy_files()
        self.args.game = "just-cause-2"
        self.args.width, self.args.height = 1920, 1080
        self.args.jc2_size_syntax = "common"
        for changes in (dict(game="portal2"), dict(recover_bridge=True), dict(windowed=False),
                        dict(width=0, height=0), dict(width=0), dict(height=0), dict(jc2_size_syntax="other")):
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                steam_game.validate_target(SimpleNamespace(**(vars(self.args) | changes)))

    def test_jc2_benchmark_uses_display_arguments_and_the_protected_menu_only(self):
        import hdr_region
        self.legacy_files()
        self.args.game, self.args.scene = "just-cause-2", "benchmark"
        self.args.width, self.args.height = 1280, 720
        with self.assertRaisesRegex(ValueError, "protected capture"):
            steam_game.validate_target(self.args)
        self.args.hdr_region_dll = self.root / "reader.dll"
        self.args.capture_seconds, self.args.capture_script = 65, self.root / "capture.py"
        self.args.capture_script.write_text("# mock", encoding="ascii")
        with (patch.object(hdr_region, "prepare", return_value=dict(verified=True)),
              patch.object(runner, "capture_script_path", return_value=self.args.capture_script)):
            cfg = steam_game.resolve_target(self.args, location=(*self.location[:-1], "251893"))
        self.assertEqual(cfg["steam_args"], ["/windowed", "/widthw=1280", "/heightw=720"])
        self.assertTrue(cfg["hdr_region"]["verified"])
        self.assertNotIn("benchmark_loop", cfg)
        self.assertNotIn("complete_benchmark", cfg)
        self.assertNotIn("jc2_benchmark", cfg)
        self.args.complete_benchmark = True
        with (patch.object(hdr_region, "prepare", return_value=dict(verified=True)),
              patch.object(runner, "capture_script_path", return_value=self.args.capture_script)):
            armed = steam_game.resolve_target(self.args, location=(*self.location[:-1], "251893"))
        self.assertEqual(armed["jc2_benchmark"], {"scene": "the dark tower"})
        self.assertEqual(armed["run_timeout"], cfg["run_timeout"] - self.args.capture_seconds
                         + steam_game.JC2_BENCHMARK_LIMIT)
        self.assertEqual(armed["steam_args"], cfg["steam_args"])
        self.assertNotIn("complete_benchmark", armed)
        self.args.capture_script = None
        with self.assertRaisesRegex(ValueError, "protected capture"):
            steam_game.validate_target(self.args)

    def test_x86_preview_uses_staged_input_and_cannot_be_launched(self):
        self.legacy_files()
        self.redirect.unlink()
        self.host.unlink()
        cfg = steam_game.resolve_target(self.args, location=self.location, preview_host=self.proxy)
        self.assertEqual(cfg["carrier"]["hashes"][str(self.host)], runner.sha(self.proxy))
        with self.assertRaisesRegex(ValueError, "preview cannot launch"):
            with carrier_guard.fixed_inputs(cfg):
                self.fail("An uninstalled fixture must not pass a launch check")
        self.assertFalse(self.redirect.exists() or self.host.exists())
        self.args.launch_arg = ["-other"]
        with self.assertRaisesRegex(ValueError, "fixed launch"):
            steam_game.validate_target(self.args)
        self.args.launch_arg = []
        self.args.bridge_root = Path("relative-path")
        with self.assertRaisesRegex(ValueError, "under project tmp"):
            steam_game.validate_target(self.args)

    def batman_templates(self):
        (self.exe.parent / "BmLauncher.exe").write_bytes(b"synthetic-launcher")
        folder = self.exe.parent / "BmGame/Config"
        folder.mkdir(parents=True, exist_ok=True)
        for name in ("Engine", "Game", "Input"):
            (folder / ("Default" + name + ".ini")).write_bytes(b"base")
            (folder / ("User" + name + ".ini")).write_text(
                "[Configuration]\nBasedOn=..\\BmGame\\Config\\Default" + name + ".ini\n[Ignored]\n", encoding="ascii")
        (folder / "Launcher.ini").write_text(
            "[Launcher.Settings]\nIniVersion=6.9\nUserConfigPath=\\WB Games\\Batman Arkham City GOTY\\BmGame\\Config\\\n"
            "[Engine.Engine]\nPhysXLevel=0\n[DevOptions.Shaders]\nbAllowMultiThreadedShaderCompile=False\n"
            "[SystemSettings_VeryHigh]\nEffectsLevel=3\n[DetailSettings_VeryHigh]\nDetailMode=2\n", encoding="ascii")
        engine = self.exe.parent / "Engine/Config/BaseEngine.ini"
        engine.parent.mkdir(parents=True, exist_ok=True)
        engine.write_text("[SystemSettings]\nFullscreen=False\nUseVsync=False\nAllowD3D10=False\nAllowD3D11=False\n"
                          "ResX=1280\nResY=1024\nMultisampleMode=1xMSAA\nTessellationAdaptivePixelsPerTriangle=512.0\n"
                          "DynamicLights=True\nLensFlares=True\nbAllowLightShafts=True\nDynamicShadows=True\n"
                          "MotionBlur=True\nDistortion=True\nReflections=True\nAmbientOcclusion=True\n"
                          "DetailMode=2\nMaxShadowResolution=1120\n", encoding="ascii")
        (folder / "DefaultEngine.ini").write_text("[SystemSettings]\nResY=720\n[Other]\nResY=120\n")
        return dict(executable=str(self.exe), install=str(self.exe.parent), lock_files=[],
                    batman=dict(api="dx9", vsync_requested=False))

    def test_batman_profiles_protect_cloud_and_request_stock_url_before_renderer_flags(self):
        self.legacy_files()
        self.batman_templates()
        self.args.scene, self.args.complete_benchmark = "benchmark", True
        (self.exe.parent / "steam_appid.txt").write_text("200260", encoding="ascii")
        game = self.exe.parent / "BmGame"
        route = game / "Config/DefaultGame.ini"
        save = self.base / "userdata/1234/200260/remote/save0.sgd"
        for path in (route, game / "CookedPCConsole/BatEntry.upk", game / "CookedPCConsole/Benchmark_01.upk", save):
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"fixture")
        route.write_text(f'.DebugLevelStarts=(Name="FE_Benchmark", LevelNames="start {steam_game.BATMAN_ROUTE}")\n')
        for api in ("dx9", "dx11"):
            self.args.game = "batman-" + api
            with self.subTest(api=api):
                cfg = steam_game.resolve_target(self.args, location=self.location)
                self.assertEqual(cfg["app_id"], "200260")
                self.assertEqual(cfg["carrier"]["api"], api)
                self.assertEqual(cfg["required_module"], carrier_guard.BRIDGE32)
                self.assertEqual(cfg["steam_args"][0], steam_game.BATMAN_ROUTE)
                self.assertIn("-d3d" + api[2:], cfg["steam_args"])
                self.assertIn("-NoVSync", cfg["steam_args"])
                self.assertIn("-NOINI", cfg["steam_args"])
                self.assertIn("-windowed", cfg["steam_args"])
                self.assertIn(str(save), cfg["lock_files"])
                self.assertIn(str(route), cfg["lock_files"])
                self.assertNotIn("complete_benchmark", cfg)
                self.assertTrue(cfg["batman"]["complete"])
                self.assertEqual({Path(p).name for p in cfg["restore_wait_executables"]},
                                 {"BatmanAC.com", "BmLauncher.exe"})
        route.write_text('.DebugLevelStarts=(Name="FE_Benchmark", LevelNames="start OtherMap")')
        with self.assertRaisesRegex(ValueError, "FE_Benchmark"):
            steam_game.resolve_target(self.args, location=self.location)
        self.args.scene, self.args.complete_benchmark = "window", False
        runner.dump(self.root / "bridge-inputs.json", dict(control="native"))
        cfg = steam_game.resolve_target(self.args, location=self.location)
        self.assertNotIn(steam_game.BATMAN_ROUTE, cfg["steam_args"])
        self.assertEqual(cfg["bridge_control"]["api"], "dx11")
        (self.exe.parent / "steam_appid.txt").write_text("57400")
        with self.assertRaisesRegex(ValueError, "application ID"):
            steam_game.resolve_target(self.args, location=self.location)

    def test_batman_only_confirmed_english_result_is_actionable(self):
        game = steam_game.batman_benchmark_screen
        self.assertEqual(game("Options - Benchmark"), ("unverified", []))
        self.assertEqual(game("Benchmark Active"), ("active", []))
        self.assertEqual(game("Benchmark complete - press ESC"), ("complete", []))
        state, rows = game("Benchmark complete - press ESC\nMinimum 80\nMaximum 330\nAverage 226")
        self.assertEqual((state, rows[0]["average"]), ("complete", 226))

    def test_batman_native_modules_are_not_treated_as_render_verdict(self):
        engine_log = self.out / "BatmanAC.log"
        cfg = dict(batman=dict(api="dx11", log=str(engine_log), vsync_requested=False))
        engine_log.write_text("Init: Loaded d3d9.dll and d3d11.dll")
        self.assertIsNone(steam_game.batman_api(cfg, self.source, None)["observed_api"])
        engine_log.write_text("Log: Initialized D3D11 device")
        self.assertEqual(steam_game.batman_api(cfg, self.source, None)["observed_api"], "dx11")
        bridge = Mock(identity=dict(api="dx9"))
        self.assertEqual(steam_game.batman_api(cfg, self.source, bridge)["observed_api"], "dx9")
        bridge.require_current.assert_called_once()
        engine_log.unlink()
        title = self.source | dict(title="Batman: Arkham City (32-bit, DX11)")
        self.assertEqual(steam_game.batman_api(cfg, title, None)["observed_api"], "dx11")
        with self.assertRaisesRegex(RuntimeError, "disagree"):
            steam_game.batman_api(cfg, title, bridge)

    def test_batman_fallback_hud_requires_the_exact_status_and_three_ordered_values(self):
        detect = steam_game.batman_benchmark_screen
        clipped = "nchm rk Active Minimum Maximum Average "
        self.assertEqual(detect(clipped + "64 119 110"), ("active", []))
        for bad in ("64 119", "0 119 110", "64 119 125", "64 119 45", "64 119 1D8", "64 119 110 Exit"):
            self.assertEqual(detect(clipped + bad), ("unverified", []))
        self.assertEqual(detect("Active Minimum Maximum Average 64 119 110"), ("unverified", []))
        self.assertEqual(detect("nchm rk Active Minimum Average Maximum 64 119 110"), ("unverified", []))
        self.assertEqual(detect("Benchma 「 k Rctive Minimum Maximum Rve 「 age 39 105 92"), ("active", []))
        self.assertEqual(detect("Benchma 「 k Rctive Options"), ("unverified", []))
        self.assertEqual(detect("Benchmä Minimum Maximum Rve 「 age 1D1 117 1D6"), ("unverified", []))
        self.assertEqual(detect("Benchmark Inactive"), ("unverified", []))
        caption = "Benchma 「 k complete - 卩 「 P55 ES C Minimum Maximum Rve 「 age "
        for average in ("104", "1D4", "1 囗 4"):
            state, rows = detect(caption + "41 177 " + average)
            self.assertEqual(state, "complete")
            self.assertEqual(rows, [dict(run=1, minimum=41, maximum=177, average=104)])
        for bad in ("41 1s7 104", "41 177 17", "41 177 104 9", "41 177", "41 177 1G4"):
            self.assertEqual(detect(caption + bad), ("complete", []))
        for bad in ("41 177 1D4", "41 177 1 囗 4"):
            self.assertEqual(detect("Benchmark complete - press ESC Minimum Maximum Average " + bad), ("complete", []))
        self.assertEqual(detect("Benchmark complete Minimum Maximum Average 41 177 104"), ("unverified", []))

    @staticmethod
    def batman_hud_reading(title="Benchmark Active", values=("42", "219", "127"), columns=True):
        def word(text, x, y, width=45):
            return dict(text=text, x=x, y=y, width=width, height=34)

        caption = [word(token, 60 + i * 120, 45) for i, token in enumerate(title.split())]
        names = [word(token, 59, 119 + i * 65, 180)
                 for i, token in enumerate(("Minimum", "Maximum", "Average"))]
        numbers = [word(token, 374 - 22 * len(token), 119 + i * 65, 22 * len(token))
                   for i, token in enumerate(values) if token]
        body = names + numbers if columns else [w for pair in zip(names, numbers) for w in pair]
        words = caption + body
        return dict(language="en-US", fallback=False, text=" ".join(w["text"] for w in words),
                    lines=[dict(words=words)])

    def test_batman_same_frame_hud_needs_the_title_and_three_intact_aligned_rows(self):
        from PIL import Image

        read = self.batman_hud_reading
        parse = steam_game.batman_hud_text
        panel = Image.new("L", (907, 316))
        self.assertTrue(steam_game.batman_running_hud(parse(read(), panel)))
        result = read("Benchmark complete - press ESC", columns=False)
        self.assertEqual(steam_game.batman_benchmark_screen(parse(result, panel)),
                         ("complete", [dict(run=1, minimum=42, maximum=219, average=127)]))
        for status in ("Benchmark", "Active", "Benc mark Active", "Benchmark complete", "Benchmark complete ESC"):
            self.assertIsNone(parse(read(status), panel))
        for values in (("42", "219"), ("42", "219", "12B"), ("42", "219", "1D7"), ("-42", "219", "127"),
                       ("42", "219", "0"), ("42", "219", "221"), ("42", "219", "127", "10")):
            self.assertIsNone(parse(read(values=values), panel))
        for override in (dict(language="zh-Hans", fallback=True), dict(text="Benchmark Active")):
            self.assertIsNone(parse(read() | override, panel))
        for index, change in ((-3, dict(y=184)), (-2, dict(x=258)), (-1, dict(width=12)), (0, dict(y=180))):
            misplaced = read()
            misplaced["lines"][0]["words"][index].update(change)
            self.assertIsNone(parse(misplaced, panel))
        panel.putpixel((300, 135), 230)  # A sign or omitted leading digit beside the OCR box.
        self.assertIsNone(parse(read(), panel))

    def test_batman_hud_activity_window_excludes_warmup_completion_and_menu_prompts(self):
        allowed = steam_game.batman_activity_candidate
        active = "Benchmark Active Minimum Maximum Average ss 120 10B"
        self.assertTrue(allowed("probe-75s", "YR.a8enc@nark Rctive Minimum Maximum Average 120 104"))
        self.assertTrue(allowed("probe-95s", active))
        self.assertTrue(allowed("probe-62s", "-Benchmark Active Minimum Maximum Average 49 120 105"))
        for label in ("first", "probe-37s", "probe-115s", "probe-135s", "close"):
            self.assertFalse(allowed(label, active))
        for text in ("", " ", "Benchmark complete - press ESC", "Benchmark Active Minimum Maximum Average 70 50 60",
                     "Benchmark Active Minimum Maximum Average 0 120 114", "Minimum -2147483648 Maximum Average",
                     "Menu", "Yes No", "Options", "Loading", "Press ESC", "Save", "Warming", "Inactive"):
            self.assertFalse(allowed("probe-75s", text))

    def test_batman_hud_activity_needs_two_complete_spatial_reads_and_three_intact_rows(self):
        from PIL import Image

        title, panel = Image.new("L", (875, 86)), Image.new("L", (825, 198))
        title.paste(230, (40, 30, 410, 65))
        words = []
        for i, token in enumerate(("Benchmark", "Active", "Minimum", "Maximum", "Average")):
            width = (230, 121, 187, 196, 168)[i]
            x, y = (287 if i == 1 else 43), (46, 46, 130, 194, 260)[i]
            words.append(dict(text=token, x=x, y=y-17, width=width, height=34))
            if i >= 2:
                panel.paste(233, (x-25, y-96-16, x-25+width, y-96+16))
                panel.paste(230, (750, y-96-16, 806, y-96+16))
        def caption(items):
            return dict(language="en-US", fallback=False, text=" ".join(w["text"] for w in items),
                        lines=[dict(words=items)])

        parse = steam_game.batman_active_caption
        known = caption(words)
        missed = caption(words[:4] + [words[-1] | dict(text="Rverage")])
        reader = Mock(side_effect=[known, missed, known])
        self.assertEqual(parse(title, panel, reader), known["text"])
        self.assertEqual(reader.call_count, 3)
        self.assertFalse(steam_game.batman_running_hud(known["text"]))
        for invalid in (missed, caption(words[:4]), caption(words[:4] + [words[-1] | dict(y=158)]),
                        caption(words[:1] + [words[1] | dict(text="complete")] + words[2:]),
                        known | dict(fallback=True), known | dict(language="zh-Hans")):
            self.assertIsNone(parse(title, panel, Mock(side_effect=[known, invalid, invalid, invalid])))
        for box, value in (((305, 30, 764, 40), 230), ((713, 96, 729, 102), 230),
                           ((729, 0, 820, 58), 0), ((760, 59, 773, 62), 230), ((806, 18, 825, 49), 233)):
            damaged = panel.copy()
            damaged.paste(value, box)
            reader = Mock(return_value=known)
            self.assertIsNone(parse(title, damaged, reader))
            reader.assert_not_called()

    def test_batman_packed_hud_rejects_content_cut_out_of_the_number_column(self):
        from PIL import Image

        session = steam_game.SteamSession.__new__(steam_game.SteamSession)
        session.out = self.out
        session.event = Mock()
        session.read_client_ocr = Mock(return_value=dict(language="en-US", fallback=False, text="", lines=[]))
        path = self.out / "batman-probe-62s.png"
        image = Image.new("L", (1920, 1080))
        image.paste(255, (575, 72, 614, 92))  # Long initial sentinel crossing the cut.
        image.save(path)
        self.assertIsNone(session.batman_hud_ocr(path, image.size))
        session.read_client_ocr.assert_not_called()
        image.paste(0, (575, 72, 614, 92))
        image.save(path)
        self.assertIsNone(session.batman_hud_ocr(path, image.size))
        prompt = session.read_client_ocr.call_args.args[0]
        self.assertEqual(prompt.parent, self.out / "capture-work/batman")
        with Image.open(prompt) as packed:
            self.assertEqual(packed.size, (907, 316))
        with self.assertRaisesRegex(RuntimeError, "size"):
            session.batman_hud_ocr(path, (3840, 2160))

    def test_batman_hud_contrast_retry_needs_the_same_status_and_two_matching_rows(self):
        from PIL import Image

        screen = self.batman_hud_reading
        session = steam_game.SteamSession.__new__(steam_game.SteamSession)
        session.out, session.event = self.out, Mock()
        observed = Image.new("L", (1920, 1080), 75)
        for i, (status, initial, retry, accept, passes) in enumerate((
                ("Benchmark Active", (None, "254", "183"), ("43", "254", "183"), True, 2),
                ("Benchmark complete - press ESC", ("43", None, "183"), ("43", "254", "183"), True, 2),
                ("Benchmark Active", ("43", "254", None), ("43", "254", "183"), True, 2),
                ("Benchmark Active", (None, "254", "183"), ("43", "255", "183"), False, 2),
                ("Benchmark Active", ("43", "183", None), ("43", "254", "183"), False, 2),
                ("Benchmark Active", ("43", None, "183"), ("43", "254", "1B3"), False, 2),
                ("Benchmark Active", ("43", "254", None), ("43", "254", None), False, 2),
                ("Benchmark Active", ("43", "254", "183"), (), True, 1),
                ("Benchmark Active", (None, None, "183"), (), False, 1),
                ("Benchmark Active", ("43", "25B", "183"), (), False, 1),
                ("Benchmark Active", ("43", "254", None), (), False, 2))):
            path = self.out / f"batman-probe-{i}s.png"
            observed.save(path)
            corrected = screen(status, retry) if retry else screen("Benchmark complete - press ESC", ("43", "254", "183"))
            session.read_client_ocr = Mock(side_effect=[screen(status, initial), corrected])
            hud = session.batman_hud_ocr(path, observed.size)
            self.assertEqual(hud, status + " Minimum Maximum Average 43 254 183" if accept else None)
            self.assertEqual(session.read_client_ocr.call_count, passes)
            if passes == 2:
                with Image.open(session.read_client_ocr.call_args.args[0]) as panel:
                    self.assertEqual(panel.getpixel((310, 135)), 0)

    def batman_numeric_column(self, values, size, *, source_height=198):
        words = [dict(text=w["text"], x=(w["x"] - 271) * size[0] / 121,
                      y=(w["y"] - 102) * size[1] / source_height, width=w["width"] * size[0] / 121,
                      height=w["height"] * size[1] / source_height)
                 for w in self.batman_hud_reading(values=values)["lines"][0]["words"] if w["x"] >= 271]
        return dict(language="en-US", fallback=False, text=" ".join(w["text"] for w in words),
                    lines=[dict(words=words)])

    def test_batman_hud_independent_numeric_reads_require_each_row_and_preserve_known_digits(self):
        from PIL import Image

        numbers = self.batman_numeric_column
        packed = Image.new("L", (907, 316))
        for y in (136, 200, 265):
            packed.paste(220, (355, y - 12, 370, y + 12))
        known = ("48", "287", "143")
        first = self.batman_hud_reading(values=(None, "287", "I4S"))
        read = Mock(side_effect=lambda image, suffix: numbers(known, image.size))
        parse = steam_game.batman_hud_column
        self.assertEqual(parse(first, packed, read), "Benchmark Active Minimum Maximum Average 48 287 143")
        self.assertEqual(read.call_count, 2)
        partial = iter([(None, "287", "I4S"), known, ("48", "287", None), known])
        read = Mock(side_effect=lambda image, suffix: numbers(next(partial), image.size))
        self.assertEqual(parse(first, packed, read), "Benchmark Active Minimum Maximum Average 48 287 143")
        self.assertEqual(read.call_count, 4)
        conflict = iter([("46", "287", None), known, known])
        read = Mock(side_effect=lambda image, suffix: numbers(next(conflict), image.size))
        self.assertIsNone(parse(first, packed, read))
        for changed in (("48", "287", "144"), ("48", "287", "I43"), (None, "287", "143"),
                        ("48", "287", "1.3"), ("48", "143", "287")):
            read = Mock(side_effect=lambda image, suffix: numbers(known if read.call_count == 1 else changed, image.size))
            self.assertIsNone(parse(first, packed, read))
        read = Mock(side_effect=lambda image, suffix: numbers(("48", "288", "143"), image.size))
        self.assertIsNone(parse(first, packed, read))
        damaged = self.batman_hud_reading(values=known)
        damaged["lines"][0]["words"][2]["text"] = "M!nimum"
        damaged["text"] = damaged["text"].replace("Minimum", "M!nimum")
        for status in ("Benchmark Active", "Benchmark complete - press ESC"):
            read = Mock(side_effect=lambda image, suffix: self.batman_hud_reading(status, values=())
                        if image.width > 400 else numbers(known, image.size))
            self.assertEqual(bool(parse(damaged, packed, read)), status == "Benchmark Active")
        for invalid in (self.batman_hud_reading("Active"), first | dict(text=first["text"] + " Exit"),
                        first | dict(language="zh-Hans", fallback=True)):
            read = Mock()
            self.assertIsNone(parse(invalid, packed, read))
            read.assert_not_called()

    def test_batman_completed_hud_keeps_weak_digit_strokes_and_requires_two_full_reads(self):
        from PIL import Image

        title = "Benchmark complete - press ESC"
        first = self.batman_hud_reading(title, ("5S", "120", None))
        panel = Image.new("L", (907, 316))
        for y in (136, 200, 265):
            panel.paste(225, (355, y - 12, 370, y + 12))
        # A weak upper-left stroke distinguishes a 9 from a 3 after scaling.
        panel.paste(170, (333, 250, 342, 265))

        def recognize(image, suffix):
            stroke = image.getpixel((round(66 * image.width / 121), round(155 * image.height / 198)))
            return self.batman_numeric_column(("59", "120", "91" if stroke > 200 else "31"), image.size)

        read = Mock(side_effect=recognize)
        parse = steam_game.batman_hud_column
        self.assertEqual(parse(first, panel, read), title + " Minimum Maximum Average 59 120 91")
        self.assertEqual(len({call.args[0].size for call in read.call_args_list}), 2)
        self.assertEqual(read.call_count, 2)
        for alternate in (("59", "120", None), ("59", "120", "31"), ("59", "120", "92"),
                          ("59", "120", "9I"), ("59", "121", "91")):
            read = Mock(side_effect=lambda image, suffix: recognize(image, suffix) if read.call_count == 1
                        else self.batman_numeric_column(alternate, image.size))
            self.assertIsNone(parse(first, panel, read))
        conflicting = self.batman_hud_reading(title, ("6S", "120", None))
        self.assertIsNone(parse(conflicting, panel, recognize))

    def test_batman_missing_average_requires_unique_same_frame_shapes_and_two_matching_anchors(self):
        from PIL import Image, ImageDraw

        title = "Benchmark complete - press ESC"
        panel = Image.new("L", (907, 316))
        draw = ImageDraw.Draw(panel)
        for text, center in (("59", 136), ("120", 200), ("91", 265)):
            for pos, digit in enumerate(text):
                x, y = 374 - 22 * (len(text) - pos), center - 17
                if digit == "1":
                    draw.rectangle((x + 8, y, x + 11, y + 33), fill=230)
                    draw.rectangle((x, y + 30, x + 19, y + 33), fill=230)
                    continue
                draw.rectangle((x, y, x + 19, y + 3), fill=230)
                draw.rectangle((x, y + 30, x + 19, y + 33), fill=230)
                if digit != "0":
                    draw.rectangle((x, y + 15, x + 19, y + 18), fill=230)
                for offset, left in ((0, digit in "059"), (15, digit in "02")):
                    xa = x if left else x + 16
                    draw.rectangle((xa, y + offset, xa + 3, y + offset + 18), fill=230)
                if digit in "09":
                    draw.rectangle((x + 16, y, x + 19, y + 33), fill=230)

        def parse(anchors, full=(None, "120", None), image=panel):
            first = self.batman_hud_reading(title, ("5S", "120", None))
            frame = self.batman_hud_reading(title, full)
            for word in frame["lines"][0]["words"][8:]:
                word["x"] += 948
                word["y"] += 26
            reads = iter(anchors)

            def read(sample, suffix):
                if "-anchors-" not in suffix:
                    return dict(text="", lines=[], language="en-US", fallback=False)
                return self.batman_numeric_column(next(reads), sample.size, source_height=132)

            result = steam_game.batman_hud_column(first, image, read, frame=frame)
            return result, frame.get("benchmark_glyphs")

        good = ("59", "120")
        self.assertEqual(parse([good, good]), (title + " Minimum Maximum Average 59 120 91",
                         dict(minimum="59", maximum="120", average="91", anchor_indices=[1, 2])))
        for changed in (("58", "120"), ("59", "121"), ("59",), ("5S", "120")):
            self.assertEqual(parse([good, changed]), (None, None))
        for full in (("58", "120", None), (None, "121", None), (None, "120", "31")):
            self.assertEqual(parse([good, good], full), (None, None))
        changed = panel.copy()
        changed.paste(panel.crop((330, 119, 350, 153)), (352, 248))
        self.assertEqual(parse([good, good], image=changed)[0], title + " Minimum Maximum Average 59 120 95")
        below_minimum = panel.copy()
        below_minimum.paste(panel.crop((352, 248, 372, 282)), (330, 248))
        self.assertEqual(parse([good, good], image=below_minimum), (None, None))
        # Opening the first loop makes a 3, closing the lower one makes an 8.
        for box, color in (((330, 252, 334, 263), 0), ((330, 267, 334, 278), 230),
                           ((350, 252, 352, 254), 230), ((294, 250, 320, 252), 230)):
            damaged = panel.copy()
            damaged.paste(color, box)
            self.assertEqual(parse([good, good], image=damaged), (None, None))
        ambiguous = panel.copy()
        ambiguous.paste(panel.crop((330, 248, 350, 282)), (330, 119))
        self.assertEqual(parse([good, good], image=ambiguous), (None, None))

    def test_batman_completed_rows_with_missing_first_score_and_same_frame_glyph_match(self):
        from PIL import Image, ImageDraw

        title = "Benchmark complete - press ESC"
        caption = title + " Minimum Maximum Average"
        panel = Image.new("L", (907, 316))
        draw = ImageDraw.Draw(panel)
        for count, y in zip((2, 3, 2), (136, 200, 265)):
            for pos in range(count):
                x = 374 - (count - pos) * 24
                draw.rectangle((x, y-17, x+20, y+16), fill=230)
        first = self.batman_hud_reading(title, (None, "120", None))
        frame = self.batman_hud_reading(title, ("5S", "120", None))
        for word in frame["lines"][0]["words"][8:]:
            word["x"] += 948
            word["y"] += 26
        def parse(values, *, source=first, glyph=None):
            evidence = dict(frame)
            def read(image, suffix):
                row, attempt = map(int, suffix.rsplit("-", 2)[1:])
                value = values[row][attempt]
                tokens = [dict(text=value, x=16, y=16, width=image.width-32,
                               height=image.height-32)] if value else []
                return dict(text=value, language="en-US", fallback=False, lines=[dict(words=tokens)])
            with patch.object(steam_game, "batman_average_glyphs", return_value=glyph):
                result = steam_game.batman_completed_rows(source, panel, read, evidence)
            return result, evidence
        good = (("59", "59", ""), ("120", "120", ""), ("89", "89", ""))
        read, proof = parse(good)
        self.assertEqual(read, caption + " 59 120 89")
        self.assertEqual(proof["benchmark_score_method"], "same_frame_independent_row_ocr")
        read, proof = parse(good[:2], glyph=([], [1, 2]))
        self.assertEqual(read, caption + " 59 120 91")
        self.assertEqual(proof["benchmark_glyphs"]["average"], "91")
        for bad in ((("59", "58", ""), *good[1:]), (good[0], ("12", "12", ""), good[2]),
                    (*good[:2], ("89", "85", "")), (*good[:2], ("31", "31", ""))):
            self.assertEqual(parse(bad)[0], caption)
        self.assertIsNone(parse(good, source=self.batman_hud_reading("Benchmark Active", (None, "120", None)))[0])
        # A sign or other bright component outside the expected three rows
        # must not become a plausible positive score.
        panel.paste(255, (282, 172, 295, 175))
        self.assertEqual(parse(good)[0], caption)

    def test_batman_only_fresh_completed_result_can_request_one_escape_before_close(self):
        for age in (1, 5):
            session = steam_game.SteamSession.__new__(steam_game.SteamSession)
            session.out, session.window, session.event, session.status = self.out, self.source, Mock(), dict(mod_load="verified")
            session.cfg, session.automation_input_blocked = dict(batman=dict(api="dx9")), False
            session.steam_game_child = Mock(pid=self.source["pid"], _handle=89)
            session.steam_game_child.poll.side_effect = [None, None, 0]
            session.steam_game_child.returncode = 0
            session.batman_completed_at = 100 - age
            session.verified_batman_window = Mock(return_value=True)
            session.carrier = Mock()
            with (patch.object(steam_game.time, "monotonic", return_value=100),
                  patch.object(desktop, "require_foreground") as foreground,
                  patch.object(desktop, "wait_exit", return_value=True),
                  patch.object(desktop, "key") as key,
                  patch.object(desktop, "close") as close,
                  patch.object(desktop, "click") as click):
                session.shutdown_game()
                close.assert_called_once_with(self.source)
                click.assert_not_called()
                if age == 1:
                    key.assert_called_once_with(self.source, "ESC", seconds=.12, activate=False)
                    foreground.assert_called_once()
                    session.carrier.require_current.assert_called_once()
                else:
                    key.assert_not_called()

    def test_batman_displaced_city_requires_same_frame_complete_title_and_prompt(self):
        from PIL import Image

        session = steam_game.SteamSession.__new__(steam_game.SteamSession)
        session.out, session.read_client_ocr = self.out, Mock()
        size = (3840, 2160)

        def result(words):
            return dict(language="en-US", fallback=False, text=" ".join(w["text"] for w in words),
                        lines=[dict(words=words)])

        def word(text, x, y, width, height):
            return dict(text=text, x=x, y=y, width=width, height=height)

        title = word("ARKHAM", 901, 785, 628, 101)
        city = word("CITY/", 1588, 784, 357, 159)
        click = [word("Click", 1269, 1671, 112, 41), word("to", 1394, 1671, 43, 41),
                 word("Start", 1453, 1671, 109, 41)]
        full = result([title, *click, city])
        for bad in (result([title, *click, city, word("Save", 250, 380, 60, 33)]),
                    result([title, *click, city | dict(text="CITYSAVE")]), result([title, *click]),
                    full | dict(fallback=True), full | dict(text=full["text"] + " Select")):
            self.assertFalse(session.batman_title_region(bad, None, size))
        session.read_client_ocr.assert_not_called()
        image = Image.new("L", size, 100)
        local = [w | dict(x=w["x"] - 820, y=w["y"] - 640)
                 for w in [title, city | dict(text="CITY", width=323, height=103), *click]]
        for i, reading in enumerate((result(local), result(local[:-1]), result(local) | dict(fallback=True),
                                     result([local[0], local[1] | dict(text="CITY/"), *local[2:]]),
                                     result([local[0], local[1] | dict(x=810), *local[2:]]))):
            path = self.out / f"title-{i}.png"
            image.save(path)
            session.read_client_ocr.return_value = reading
            self.assertEqual(session.batman_title_region(full, path, size), i == 0)

        marked = result([local[0], local[1] | dict(text="CITY-"), *local[2:]])
        image.paste(216, (820, 640, 2010, 1770))
        for i, (initial, retry, calls) in enumerate((
                (marked, result(local), 2), (marked, marked, 2), (marked, result(local[:-1]), 2),
                (marked, result(local) | dict(fallback=True), 2), (marked, result(local) | dict(language="fr-FR"), 2),
                (marked, result(local) | dict(text="ARKHAM CITY- Click to Start"), 2),
                (marked, result([local[0], local[1] | dict(x=810), *local[2:]]), 2),
                (result([local[0], local[1] | dict(text="CITYSAVE"), *local[2:]]), result(local), 1),
                (result([local[0], local[1] | dict(text="CITY-", y=185), *local[2:]]), result(local), 1),
                (result([*local[:-1], local[-1] | dict(text="Save")]), result(local), 1))):
            path = self.out / f"displaced-{i}.png"
            image.save(path)
            screen = result([title, *click, city | dict(text="CITY?")])
            session.read_client_ocr = Mock(side_effect=[initial, retry])
            self.assertEqual(session.batman_title_region(screen, path, size), i == 0)
            self.assertEqual(session.read_client_ocr.call_count, calls)
            self.assertEqual(screen.get("title_region_threshold"), 222 if i == 0 else None)
            if i == 0:
                for call, value in zip(session.read_client_ocr.call_args_list, (255, 0)):
                    with Image.open(call.args[0]) as panel:
                        self.assertEqual(panel.size, (1190, 1130))
                        self.assertEqual(panel.getpixel((1, 1)), value)

    @staticmethod
    def batman_selector_image(*rows):
        from PIL import Image, ImageDraw

        panel = Image.new("L", (230, 180))
        draw = ImageDraw.Draw(panel)
        for y in rows:
            draw.polygon([(8, y-18), (20, y-18), (20, y-25), (47, y), (20, y+25),
                          (20, y+18), (8, y+18)], fill=232)
        return panel

    def test_batman_selector_rejects_absent_duplicate_or_wrong_shape(self):
        arrow = steam_game.batman_exit_selector
        self.assertEqual(arrow(self.batman_selector_image(48)), "yes")
        self.assertEqual(arrow(self.batman_selector_image(138)), "no")
        self.assertIsNone(arrow(self.batman_selector_image()))
        self.assertIsNone(arrow(self.batman_selector_image(48, 138)))
        self.assertIsNone(arrow(self.batman_selector_image(68)))
        rectangle = self.batman_selector_image()
        rectangle.paste(255, (8, 23, 47, 75))
        self.assertIsNone(arrow(rectangle))

    def test_batman_confirm_button_retry_requires_exact_dialog_and_same_frame_yes_no(self):
        from PIL import Image

        def result(words):
            return dict(language="en-US", fallback=False, text=" ".join(w["text"] for w in words),
                        lines=[dict(words=words)])

        def word(text, x, y, width):
            return dict(text=text, x=x, y=y, width=width, height=39)

        question = "Are you sure you wish to exit to desktop?"
        words = [word("CONFIRM", 1110, 625, 430)]
        words += [word(token, 1115 + 104*i, 755, 85) for i, token in enumerate(question.split())]
        words += [word("Yes", 1138, 1089, 89)]
        words += [word(token, 1270 + 100*i, 1670, 80) for i, token in enumerate("Click to Start".split())]
        words += [word("Select", 845, 1931, 145), word("Enter", 723, 1937, 83)]
        screen = result(words)
        session = steam_game.SteamSession.__new__(steam_game.SteamSession)
        session.out, session.read_client_ocr = self.out, Mock()
        size = (3840, 2160)
        for missing in ("CONFIRM", "desktop?", "Yes", "Start", "Select", "Enter"):
            self.assertIsNone(session.batman_confirm_buttons(result([w for w in words if w["text"] != missing]),
                                                            None, size))
        session.read_client_ocr.assert_not_called()
        yes, no = word("Yes", 38, 29, 89), word("No", 63, 119, 62)
        image = Image.new("L", size, 100)
        image.paste(self.batman_selector_image(138), (1100, 1060))
        for i, local in enumerate(([yes, no], [yes], [no, yes], [yes, no, no], [yes, no | dict(y=28)],
                                   [yes | dict(x=52), no], [yes, no | dict(text="N0")])):
            path = self.out / f"dialog-{i}.png"
            image.save(path)
            session.read_client_ocr.return_value = result(local)
            self.assertEqual(session.batman_confirm_buttons(screen, path, size), "no" if i == 0 else None)
        image.paste(self.batman_selector_image(48), (1100, 1060))
        path = self.out / "yes-row.png"
        image.save(path)
        session.read_client_ocr.return_value = result([yes | dict(x=63), no | dict(x=38)])
        self.assertIsNone(session.batman_confirm_buttons(screen, path, size))
        moved = words[:10] + [word("No", 1138, 1179, 62)] + words[11:]
        self.assertEqual(session.batman_confirm_buttons(result(moved), path, size), "yes")
        self.assertIsNone(session.batman_confirm_buttons(result(moved + [word("Save", 350, 300, 120)]), None, size))

        # A corrupted letter in the full-frame question is not an answer.
        # Only a second, exact reading of all nine aligned words can resolve it.
        sentence = [dict(text=w["text"], x=round((w["x"]-1090)*1.5), y=round((w["y"]-735)*142/95),
                         width=round(w["width"]*1.5), height=round(w["height"]*142/95)) for w in words[1:10]]
        for i, (full, arrow, buttons, label) in enumerate((
                (words, 138, [yes, no], "no"), (moved, 48, [yes | dict(x=63), no | dict(x=38)], "yes"))):
            image.paste(self.batman_selector_image(arrow), (1100, 1060))
            path = self.out / f"retry-{i}.png"
            image.save(path)
            original = result([*full[:3], full[3] | dict(text="•ure"), *full[4:]])
            session.read_client_ocr = Mock(side_effect=[result(sentence), result(buttons)])
            self.assertEqual(session.batman_confirm_buttons(original, path, size), label)
            self.assertEqual(original["exit_question_region"], question)
            self.assertIn("•ure", original["text"])
            self.assertEqual([c.args[0].name for c in session.read_client_ocr.call_args_list],
                             [f"retry-{i}-question.png", f"retry-{i}-buttons.png"])
        for i, invalid in enumerate((
                result(sentence[:-1]), result(sentence) | dict(fallback=True), result(sentence) | dict(language="zh-Hans"),
                result(sentence) | dict(text=question[:-1]), result(sentence + [sentence[-1]]),
                result([*sentence[:2], sentence[2] | dict(text="•ure"), *sentence[3:]]),
                result([*sentence[:2], sentence[2] | dict(text="euro"), *sentence[3:]]),
                result([*sentence[:2], sentence[2] | dict(x=510), *sentence[3:]]),
                result([*sentence[:6], sentence[6] | dict(text="save"), *sentence[7:]]))):
            path = self.out / f"reject-{i}.png"
            image.save(path)
            original = result([*moved[:3], moved[3] | dict(text="•ure"), *moved[4:]])
            session.read_client_ocr = Mock(return_value=invalid)
            self.assertIsNone(session.batman_confirm_buttons(original, path, size))
            self.assertNotIn("exit_question_region", original)
            session.read_client_ocr.assert_called_once()
        session.read_client_ocr.reset_mock()
        for index, text in ((3, "euro"), (7, "save"), (9, "desktop")):
            other = result([*moved[:index], moved[index] | dict(text=text), *moved[index+1:]])
            self.assertIsNone(session.batman_confirm_buttons(other, None, size))
        session.read_client_ocr.assert_not_called()

    def test_batman_exit_ocr_rechecks_the_same_dda_image_receipt_and_output(self):
        import hdr_region

        session = steam_game.SteamSession.__new__(steam_game.SteamSession)
        session.out, session.window, session.event = self.out, self.source, Mock()
        session.cfg = dict(hdr_region=True)
        session.steam_game_child = Mock(pid=self.source["pid"], _handle=123)
        session.carrier = Mock(identity=dict(pid=308, created=500, generation=4))
        session.verified_batman_window = Mock(return_value=True)
        session.read_client_ocr = Mock(side_effect=lambda path: dict(text="Confirm", language="en-US", fallback=False))
        directory = self.out / "capture-review"
        directory.mkdir()
        image = directory / "batman-exit-choice.png"
        image.write_bytes(b"same frame")
        receipt = self.source | dict(width=3840, height=2160, output_pid=308, output_created=500, output_hwnd=90,
                                     generation=4, sha256=runner.sha(image))
        runner.dump(image.with_suffix(".json"), receipt)
        session.observe_region = Mock(return_value=receipt)
        session.batman_confirm_buttons = Mock(return_value="yes")
        with (patch.object(desktop, "_same_handle", return_value=True) as handle,
              patch.object(desktop, "require_foreground"), patch.object(desktop, "key") as key,
              patch.object(desktop, "client_screen_rect", return_value=(0, 0, 3840, 2160)),
              patch.object(hdr_region, "_output_window", return_value=90) as hwnd):
            screen, path = session.batman_screen("exit-choice")
            self.assertEqual((path, screen["exit_selection"], screen["exit_receipt"]), (image, "yes", receipt))
            retry_image = directory / "batman-exit-choice-retry.png"
            retry_image.write_bytes(image.read_bytes())
            runner.dump(retry_image.with_suffix(".json"), receipt)
            session.activate = Mock()
            screen, path = session.batman_screen("exit-choice-retry")
            self.assertEqual((path, screen["exit_selection"], screen["exit_receipt"]), (retry_image, "yes", receipt))
            session.activate.assert_not_called()
            hwnd.return_value = 91
            with self.assertRaisesRegex(RuntimeError, "Carrier"):
                session.batman_screen("exit-choice-retry")
            with self.assertRaisesRegex(RuntimeError, "Carrier"):
                session.batman_screen("exit-choice")
            hwnd.return_value = 90
            for field in ("pid", "created", "generation"):
                with patch.dict(session.carrier.identity, {field: 999}), self.assertRaisesRegex(RuntimeError, "Carrier"):
                    session.batman_screen("exit-choice")
            handle.side_effect = [True, False]
            with self.assertRaisesRegex(RuntimeError, "during button OCR"):
                session.batman_screen("exit-choice")
            handle.side_effect = None
            for change in (lambda: runner.dump(image.with_suffix(".json"), receipt | dict(generation=8)),
                           lambda: image.write_bytes(b"other frame")):
                runner.dump(image.with_suffix(".json"), receipt)
                session.batman_confirm_buttons.side_effect = lambda *args: (change(), "yes")[1]
                with self.assertRaisesRegex(RuntimeError, "during button OCR"):
                    session.batman_screen("exit-choice")
            title = directory / "batman-close.png"
            title.write_bytes(b"same frame")
            runner.dump(title.with_suffix(".json"), receipt)
            session.activate = Mock()
            session.batman_confirm_buttons = Mock(return_value=None)
            session.batman_title_region = Mock(side_effect=lambda screen, *_: bool(screen.setdefault("title_region_threshold", 222)))
            self.assertTrue(session.batman_screen("close")[0]["verified_title"])
            session.event.assert_any_call("batman_title_verified", sample="close", sha256=receipt["sha256"], threshold=222)
            hwnd.return_value = 91
            with self.assertRaisesRegex(RuntimeError, "during title OCR"):
                session.batman_screen("close")
            key.assert_not_called()

    def test_batman_title_close_is_bounded_and_only_confirms_explicit_exit(self):
        session = steam_game.SteamSession.__new__(steam_game.SteamSession)
        session.window, session.event, session.automation_input_blocked = self.source, Mock(), False
        session.cfg = dict(hdr_region=True, capture_hold_seconds=65)
        session.status = dict(capture_hold="completed_by_signal")
        session.carrier = Mock()
        session.steam_game_child = Mock()
        session.steam_game_child.poll.return_value = None
        session.verified_batman_window = Mock(return_value=True)
        session.batman_sample_path = Mock()
        title = dict(text="ARKHAM\nClick to Start")
        full_title = dict(text="ARKHAM CITY Click to Start")
        logo = dict(text="BATMAN\nARKHAM CITY\nClick to Start")
        split_logo = dict(text="BA T MAN ARKHAM Click to Start")
        other = dict(text="Select Saved Game")
        prompt = dict(text="Are you sure you wish to exit to desktop? Yes No",
                      lines=[dict(words=[dict(text="Yes", x=8, y=4, width=12, height=2), dict(text="No")])])
        reordered = dict(text="ARKHAM Click to Start CITY/")
        for frames, esc, system in (((title, prompt), 1, 0), ((title, title, prompt), 1, 1),
                                    ((reordered,), 0, 0), ((reordered | dict(verified_title=True), prompt), 1, 0),
                                    ((full_title, prompt), 1, 0), ((logo, full_title, other), 1, 1),
                                    ((split_logo, prompt), 1, 0), ((split_logo, logo, prompt), 1, 1),
                                    ((dict(text="BATMAN Click to Start"),), 0, 0),
                                    ((dict(text="BA T MAN ARKHAM Click to Start Save"),), 0, 0),
                                    ((dict(text="ARKHAM CITY Click to Start Select Saved Game"),), 0, 0),
                                    ((title, title, title), 1, 1), ((title, other), 1, 0),
                                    ((other,), 0, 0), ((prompt,), 0, 0)):
            session.batman_screen = Mock(side_effect=[(frame, self.out / str(i)) for i, frame in enumerate(frames)])
            session.batman_sample_path.reset_mock()
            with (self.subTest(frames=frames), patch.object(desktop, "require_foreground"),
                  patch.object(desktop, "wait_exit", return_value=False),
                  patch.object(desktop, "window_alive", return_value=True),
                  patch.object(desktop, "click") as click, patch.object(desktop, "key") as key,
                  patch.object(desktop.u, "PostMessageW", return_value=True) as post):
                session.batman_close_prompt(True)
                self.assertEqual(session.batman_screen.call_count, len(frames))
                self.assertEqual(session.batman_sample_path.call_count, len(frames) - 1)
                self.assertEqual((key.call_count, post.call_count), (esc, system))
                click.assert_not_called()
                if esc:
                    key.assert_called_once_with(self.source, "ESC", seconds=.12, activate=False)
                if system:
                    post.assert_called_once_with(self.source["hwnd"], 0x0112, 0xF060, 0)

    def test_batman_exit_requires_a_fresh_same_output_yes_after_at_most_one_up(self):
        session = steam_game.SteamSession.__new__(steam_game.SteamSession)
        session.window, session.event, session.automation_input_blocked = self.source, Mock(), False
        session.cfg, session.status = dict(hdr_region=True, capture_hold_seconds=65), dict(capture_hold="completed_by_signal")
        session.carrier = Mock()
        session.steam_game_child = Mock(pid=self.source["pid"], _handle=123)
        session.steam_game_child.poll.return_value = None
        session.verified_batman_window = Mock(return_value=True)
        session.batman_sample_path = Mock()
        bounds = (0, 0, 3840, 2160)
        receipt = dict(pid=self.source["pid"], created=self.source["created"], hwnd=self.source["hwnd"],
                       output_pid=308, output_created=500, output_hwnd=90, generation=4, frequency=10**7,
                       client_width=3840, client_height=2160, desktop_qpc=101, acquired_qpc=102, sha256="before")
        first = dict(text="Confirm", exit_selection="no", exit_receipt=receipt, exit_bounds=bounds)
        later = dict(receipt, desktop_qpc=201, acquired_qpc=202, sha256="after")
        second = dict(first, exit_receipt=later, exit_selection="yes")
        with (patch.object(desktop, "require_foreground") as focus, patch.object(desktop, "_same_handle", return_value=True) as handle,
              patch.object(desktop, "client_screen_rect", return_value=bounds), patch.object(desktop, "wait_exit", return_value=False),
              patch.object(desktop, "key") as key, patch.object(desktop, "click") as click,
              patch.object(desktop.u, "PostMessageW") as post):
            def observe(initial, final, retry=None):
                key.reset_mock()
                frames = [(initial, None), (final, None)]
                labels = ["close", "exit-choice"]
                if retry is not None:
                    frames.append((retry, None))
                    labels.append("exit-choice-retry")
                session.batman_screen = Mock(side_effect=frames)
                session.batman_close_prompt(True)
                self.assertEqual([c.args[0] for c in session.batman_screen.call_args_list], labels)
                self.assertTrue(all(c.kwargs == dict(seconds=.12, activate=False) for c in key.call_args_list))
                return [c.args[1] for c in key.call_args_list]

            self.assertEqual(observe(first, second), ["UP", "ENTER"])
            self.assertEqual(observe(first | dict(exit_selection="yes"), second), ["ENTER"])
            self.assertEqual(observe(first, dict(text="Save?")), ["UP"])
            self.assertEqual(observe(first, second | dict(exit_selection="no")), ["UP"])
            missing = dict(text="CONFIRM Are you you wish to exit to desktop? Yes No Click to Start Select Enter",
                           language="en-US", fallback=False)
            self.assertEqual(observe(first, missing, second), ["UP", "ENTER"])
            session.event.assert_any_call("batman_exit_selection_retry", sample="exit-choice", reason="missing_question_word")
            session.event.assert_any_call("batman_exit_requested", sample="exit-choice-retry", selected="yes", sha256="after")
            self.assertEqual(observe(first, missing, missing), ["UP"])
            self.assertEqual(observe(first, missing, second | dict(exit_selection="no")), ["UP"])
            self.assertEqual(observe(first, missing | dict(fallback=True)), ["UP"])
            self.assertEqual(observe(first, missing | dict(text=missing["text"].replace("exit", "save"))), ["UP"])
            with self.assertRaisesRegex(RuntimeError, "identity"):
                observe(first, missing, second | dict(exit_receipt=later | dict(generation=9)))
            self.assertEqual([c.args[1] for c in key.call_args_list], ["UP"])
            for change in (dict(output_pid=311), dict(hwnd=12), dict(output_hwnd=99), dict(generation=5),
                           dict(client_width=1920), dict(created=51), dict(output_created=88), dict(desktop_qpc=102)):
                with self.subTest(change=change), self.assertRaisesRegex(RuntimeError, "identity"):
                    observe(first, second | dict(exit_receipt=later | change))
                self.assertEqual([c.args[1] for c in key.call_args_list], ["UP"])
            with self.assertRaisesRegex(RuntimeError, "identity"):
                observe(first, second | dict(exit_bounds=(1, 0, 3841, 2160)))
            with patch.object(steam_game.time, "monotonic", side_effect=[0, .1, 1, 4.1]), self.assertRaises(RuntimeError):
                observe(first, second)
            self.assertEqual([c.args[1] for c in key.call_args_list], ["UP"])
            handle.side_effect = [True, False]
            with self.assertRaisesRegex(RuntimeError, "process"):
                observe(first, second)
            self.assertEqual([c.args[1] for c in key.call_args_list], ["UP"])
            handle.side_effect = None
            focus.side_effect = [None, None, None, RuntimeError("focus lost")]
            with self.assertRaisesRegex(RuntimeError, "focus lost"):
                observe(first, second)
            self.assertEqual([c.args[1] for c in key.call_args_list], ["UP"])
            click.assert_not_called()
            post.assert_not_called()

    def test_batman_title_exit_rejects_incomplete_capture_focus_or_stale_identity(self):
        session = steam_game.SteamSession.__new__(steam_game.SteamSession)
        session.window, session.automation_input_blocked = self.source, False
        session.cfg, session.status = dict(hdr_region=True, capture_hold_seconds=65), {}
        session.carrier, session.steam_game_child = Mock(), Mock()
        session.steam_game_child.poll.return_value = None
        session.verified_batman_window = Mock(return_value=False)
        session.batman_screen = Mock(return_value=(dict(text="ARKHAM Click to Start"), None))
        with (patch.object(desktop, "require_foreground") as focus, patch.object(desktop, "click") as click,
              patch.object(desktop, "key") as key, patch.object(desktop.u, "PostMessageW") as post):
            session.batman_close_prompt(True)
            session.status["capture_hold"] = "completed_by_signal"
            session.automation_input_blocked = True
            session.batman_close_prompt(True)
            session.batman_screen.assert_not_called()
            session.automation_input_blocked = False
            session.batman_close_prompt(False)
            session.cfg["hdr_region"] = False
            session.batman_close_prompt(True)
            session.cfg["hdr_region"] = True
            with self.assertRaisesRegex(RuntimeError, "no longer current"):
                session.batman_close_prompt(True)
            session.verified_batman_window.return_value = True
            with patch.object(steam_game.time, "monotonic", side_effect=[0, 4]), self.assertRaises(RuntimeError):
                session.batman_close_prompt(True)
            focus.side_effect = [None, RuntimeError("focus changed")]
            with self.assertRaisesRegex(RuntimeError, "focus changed"):
                session.batman_close_prompt(True)
            click.assert_not_called()
            key.assert_not_called()
            post.assert_not_called()

    def test_batman_stable_renderer_ignores_splash_foreign_process_wrong_api_and_small_clients(self):
        session = steam_game.SteamSession.__new__(steam_game.SteamSession)
        session.out, session.window, session.event = self.out, self.source | dict(hwnd=0), Mock()
        session.cfg = dict(batman=dict(api="dx9"), display_request=dict(width=3840, height=2160))
        session.steam_game_child = Mock(pid=self.source["pid"], _handle=89)
        final = self.source | dict(title="Batman: Arkham City (32-bit, DX9)")
        splash = final | dict(hwnd=70, title="Batman: Arkham City")
        wrong_api = final | dict(hwnd=71, title="Batman: Arkham City (32-bit, DX11)")
        self.assertTrue(steam_game.direct_window_matches(wrong_api["title"], dict(batman=dict(api="dx11"))))
        rows = [splash, wrong_api, final | dict(pid=99), final | dict(created=2),
                final | dict(hwnd=72), final | dict(hwnd=73), final | dict(hwnd=74), final]
        valid = dict(window_class="LaunchUnrealUWindowsClient", visible=True, width=3840, height=2160)
        details = {72: valid | dict(window_class="Splash"), 73: valid | dict(visible=False), 74: valid | dict(width=1)}
        with (patch.object(desktop, "_same_handle", return_value=True) as held,
              patch.object(desktop, "windows", return_value=rows) as windows,
              patch.object(steam_game, "batman_window_details", side_effect=lambda w: details.get(w["hwnd"], valid))):
            self.assertIsNone(session.batman_renderer())
            self.assertEqual(session.batman_renderer(), final)
            session.window = session.window | final
            self.assertTrue(session.refresh_startup_window(require_title=True))
            windows.return_value = [final, final | dict(hwnd=98)]
            self.assertIsNone(session.batman_renderer())
            self.assertFalse(session.verified_batman_window())
            windows.return_value = [final]
            self.assertIsNone(session.batman_renderer())
            self.assertEqual(session.batman_renderer(), final)
            held.return_value = False
            with self.assertRaisesRegex(RuntimeError, "original game"):
                session.batman_renderer()
        report = json.loads((self.out / "batman-windows.json").read_text())
        self.assertEqual([row["observation"]["candidates"] for row in report["history"]], [1, 2, 1])
        self.assertEqual(report["history"][-1]["observation"]["windows"][0]["width"], 3840)

    def test_batman_first_observation_can_settle_only_the_bound_clients_resize(self):
        session = steam_game.SteamSession.__new__(steam_game.SteamSession)
        window = self.source | dict(title="Batman: Arkham City (32-bit, DX11)")
        session.out, session.window, session.event = self.out, window, Mock()
        session.cfg = dict(batman=dict(api="dx11"), hdr_region=True)
        session.steam_game_child = Mock(pid=window["pid"], _handle=89)
        session.activate, session.observe_region = Mock(), Mock(return_value={})
        session.carrier, session.read_client_ocr = Mock(), Mock()
        expected = dict(output_pid=308, output_created=500, output_hwnd=90, generation=4)
        session.batman_startup_output = Mock(return_value=expected)
        initial = (window["hwnd"], window["title"], 1920, 1080)
        final = dict(window_class="LaunchUnrealUWindowsClient", visible=True, width=2560, height=1440)
        bounds = (-2560, 40, 0, 1480)
        moved = (-2560, 60, 0, 1500)
        with (patch.object(desktop, "_same_handle", return_value=True),
              patch.object(desktop, "windows", return_value=[window]) as windows,
              patch.object(desktop, "client_screen_rect", return_value=bounds) as rect,
              patch.object(desktop, "require_foreground") as foreground,
              patch.object(steam_game, "batman_window_details", return_value=final) as details,
              patch.object(steam_game.time, "sleep") as wait):
            for label, candidates in (("first", [window | dict(hwnd=301)]), ("first", []),
                                      ("first", [window, window | dict(hwnd=301)]),
                                      ("first", [window | dict(title=window["title"].lower())]),
                                      ("probe-15s", [window]), ("close", [window])):
                session._batman_pending, windows.return_value = initial, candidates
                with self.assertRaisesRegex(RuntimeError, "before observation"):
                    session.batman_screen(label)
            wait.assert_not_called()
            session._batman_pending, windows.return_value = initial, [window]
            windows.side_effect = [[window], [window | dict(hwnd=301)]]
            with self.assertRaisesRegex(RuntimeError, "before observation"):
                session.batman_screen("first")
            windows.side_effect = None
            session._batman_pending = initial
            details.side_effect = [final | dict(width=final["width"] + i) for i in range(15)]
            with self.assertRaisesRegex(RuntimeError, "before observation"):
                session.batman_screen("first")
            session.activate.assert_not_called()
            session.observe_region.assert_not_called()
            details.side_effect = None
            session._batman_pending = initial
            rect.side_effect = [bounds, bounds, moved]
            with self.assertRaisesRegex(RuntimeError, "changed"):
                session.batman_screen("first")
            session.observe_region.assert_not_called()
            session._batman_pending = initial
            rect.side_effect = [bounds, bounds, bounds, moved]
            with self.assertRaisesRegex(RuntimeError, "DDA observation"):
                session.batman_screen("first")
            session.observe_region.assert_called_once_with("batman-first", roi=(0, 0, 2560, 1440))
            foreground.assert_called_with(window, "Batman observation")
            session.carrier.require_current.assert_called()
            session.read_client_ocr.assert_not_called()
            session._batman_pending = initial
            rect.side_effect = None
            session.read_client_ocr.return_value = dict(text="", language="en-US", fallback=False)
            image = self.out / "capture-review/batman-first.png"
            image.write_bytes(b"synthetic")
            receipt = dict(width=2560, height=1440, sha256=runner.sha(image), **expected)
            runner.dump(image.with_suffix(".json"), receipt)
            session.observe_region.return_value = receipt
            self.assertEqual(session.batman_screen("first")[1], image)
            session.read_client_ocr.assert_called_once_with(image)
            session.event.assert_any_call("batman_startup_resized", hwnd=window["hwnd"],
                                          initial=(1920, 1080), settled=(2560, 1440))
            session.batman_startup_output.assert_called_with(bounds)
            session.observe_region.return_value = receipt | dict(output_hwnd=91)
            with self.assertRaisesRegex(RuntimeError, "DDA observation"):
                session.batman_screen("first")
            session.read_client_ocr.assert_called_once()

    def test_batman_startup_waits_only_for_same_hidden_output_without_capture_or_input(self):
        import hdr_region

        session = steam_game.SteamSession.__new__(steam_game.SteamSession)
        session.window, session.event, session.automation_input_blocked = self.source, Mock(), False
        session.steam_game_child = Mock(pid=self.source["pid"], _handle=89)
        session.steam_game_child.poll.return_value = None
        session.carrier = Mock(identity=dict(pid=308, created=500, generation=4, source_pid=self.source["pid"],
                                             source_hwnd=self.source["hwnd"]))
        session.verified_batman_window = Mock(return_value=True)
        session.activate, session.observe_region = Mock(), Mock()
        bounds = (10, 20, 3850, 2180)
        clock = [0.]

        def advance(delay):
            clock[0] += delay

        with (patch.object(steam_game.time, "monotonic", side_effect=lambda: clock[0]),
              patch.object(steam_game.time, "sleep", side_effect=advance),
              patch.object(desktop, "_same_handle", return_value=True) as handle,
              patch.object(desktop, "require_foreground") as foreground,
              patch.object(desktop, "client_screen_rect", return_value=bounds) as rect,
              patch.object(desktop.u, "IsIconic", return_value=False) as iconic,
              patch.object(desktop.u, "IsWindowVisible", return_value=True) as visible,
              patch.object(hdr_region, "_output_window", return_value=90) as output,
              patch.object(carrier_guard, "source_marker", return_value=(308, 4)) as marker):
            expected = dict(output_pid=308, output_created=500, output_hwnd=90, generation=4)
            self.assertEqual(session.batman_startup_output(bounds), expected)
            self.assertEqual(clock[0], 0)
            visible.side_effect = lambda hwnd: 1.6 <= clock[0] < 1.67 or clock[0] >= 3.2
            self.assertEqual(session.batman_startup_output(bounds), expected)
            self.assertGreaterEqual(clock[0], 3.45)
            self.assertEqual(session.event.call_args.kwargs["interrupted_visibility"], 1)
            visible.side_effect = None
            visible.return_value = False
            with self.assertRaisesRegex(TimeoutError, "stably visible"):
                session.batman_startup_output(bounds)
            for method, values in ((foreground, [None, RuntimeError("focus lost")]),
                                   (output, [90, 90, 91]), (marker, [(308, 4), (308, 5)]),
                                   (handle, [True, False]), (session.steam_game_child.poll, [None, 0]),
                                   (session.verified_batman_window, [True, False]),
                                   (iconic, [False, False, True]), (iconic, [False, False, False, True]),
                                   (rect, [bounds, (20, 40, 3860, 2200)])):
                method.side_effect = values
                with self.subTest(method=method), self.assertRaises(RuntimeError):
                    session.batman_startup_output(bounds)
                method.side_effect = None
            visible.return_value = True
            rect.side_effect = [bounds, (0, 0, 1920, 1080)]
            with self.assertRaisesRegex(RuntimeError, "output client"):
                session.batman_startup_output(bounds)
            session.activate.assert_not_called()
            session.observe_region.assert_not_called()

    def test_batman_changed_renderer_cannot_receive_exit_or_capture_actions(self):
        session = steam_game.SteamSession.__new__(steam_game.SteamSession)
        session.out, session.window, session.event, session.status = self.out, self.source, Mock(), dict(mod_load="verified")
        session.cfg, session.automation_input_blocked = dict(batman=dict(api="dx9")), False
        session.steam_game_child = Mock(pid=self.source["pid"], _handle=89)
        session.activate = Mock()
        with (patch.object(desktop, "_same_handle", return_value=True),
              patch.object(desktop, "windows", return_value=[]),
              patch.object(desktop, "close") as close,
              patch.object(desktop, "click") as click,
              patch.object(desktop, "close_owned_or_terminate", return_value="owned_process_terminated") as release):
            with self.assertRaisesRegex(RuntimeError, "before observation"):
                session.batman_screen("no_capture")
            with self.assertRaisesRegex(RuntimeError, "owned_process_terminated"):
                session.shutdown_game()
            session.activate.assert_not_called()
            close.assert_not_called()
            click.assert_not_called()
            release.assert_called_once_with(self.source, window=None, timeout=15)

    def test_batman_only_restores_absence_for_attributed_first_run_files(self):
        docs = self.base / "user/BmGame"
        existing = docs / "Config/BmGame.ini"
        existing.parent.mkdir(parents=True)
        existing.write_bytes(b"player")
        fresh = docs / "Config/BmEngine.ini"
        unrelated = docs / "Config/Extra.ini"
        cfg = self.batman_templates()
        steam_game.batman_settings(cfg, docs)
        self.assertNotIn(str(existing), cfg["batman"]["absent_settings"])
        runner.dump(self.out / "owned-process.json", self.source)
        runner.dump(self.out / "steam-direct-exit.json", dict(identity=self.source, exited=2 ** 63, exit_code=0))
        with steam_game.protected_batman_settings(cfg, self.out, Mock()):
            for filename in cfg["batman"]["seeds"]:
                current = Path(filename)
                sections = cfg["batman"]["seeds"][filename]["sections"]
                self.assertEqual(current.read_bytes(), steam_game.batman_seed(
                    self.exe.parent / "BmGame/Config" / current.name, sections))
                self.assertNotIn(b"[Ignored]", current.read_bytes())
                with current.open("ab") as stream:
                    stream.write(b"GeneratedByLauncher=True\r\n")
            fresh.write_bytes(b"[SystemSettings]\nUseVSync=False")
            unrelated.write_bytes(b"unrelated")
        self.assertEqual(len(cfg["batman"]["seeds"]), 3)
        self.assertFalse(any(Path(filename).exists() for filename in cfg["batman"]["seeds"]))
        self.assertFalse(fresh.exists())
        self.assertEqual(existing.read_bytes(), b"player")
        self.assertEqual(unrelated.read_bytes(), b"unrelated")
        self.assertTrue(any(p.read_bytes().startswith(b"[SystemSettings]") for p in
                            (self.out / "batman-settings/after-backup").glob("*.bin")))

    def test_batman_configuration_rejects_template_drift_and_never_adopts_existing_user_ini(self):
        cfg = self.batman_templates()
        docs = self.base / "player"
        player = docs / "Config/UserEngine.ini"
        player.parent.mkdir(parents=True)
        player.write_bytes(b"custom")
        steam_game.batman_settings(cfg, docs)
        self.assertEqual(cfg["batman"]["seeds"], {})
        with steam_game.protected_batman_settings(cfg, self.out, Mock()):
            self.assertFalse((player.parent / "UserInput.ini").exists())
        self.assertEqual(player.read_bytes(), b"custom")
        docs = self.base / "clean"
        steam_game.batman_settings(cfg, docs)
        (self.exe.parent / "BmGame/Config/UserGame.ini").write_bytes(b"unknown")
        with self.assertRaisesRegex(ValueError, "Unrecognized"):
            with steam_game.protected_batman_settings(cfg, self.out / "clean", Mock()):
                self.fail("Changed first-run input was accepted")
        self.assertEqual(player.read_bytes(), b"custom")
        self.assertFalse((docs / "Config/UserInput.ini").exists())

    def test_batman_stock_engine_first_run_honors_4k_and_matching_renderer_only(self):
        for api in ("dx9", "dx11"):
            cfg = self.batman_templates()
            cfg["batman"]["api"] = api
            docs = self.base / ("profile-" + api)
            if api == "dx11":
                cfg["display_request"] = dict(width=3840, height=2160, mode="fullscreen")
            steam_game.batman_settings(cfg, docs)
            self.assertFalse(cfg["batman"]["config_directory_present"])
            with steam_game.protected_batman_settings(cfg, self.out / api, Mock()):
                engine = docs / "Config/UserEngine.ini"
                values = steam_game.batman_section(engine, "SystemSettings")
                self.assertEqual(values["IniVersion"], "6.9")
                self.assertEqual(values["AllowD3D11"], str(api == "dx11"))
                self.assertEqual(values["Fullscreen"], str(api == "dx11"))
                self.assertEqual(values["UseVsync"], "False")
                self.assertEqual((values["ResX"], values["ResY"]),
                                 ("3840", "2160") if api == "dx11" else ("1280", "720"))
                self.assertEqual(values["TessellationAdaptivePixelsPerTriangle"], "512.0" if api == "dx11" else "0")
                self.assertEqual(steam_game.batman_section(engine, "Engine.Engine"), {"PhysXLevel": "0"})
                self.assertNotIn("SystemSettings", (docs / "Config/UserInput.ini").read_text())
            self.assertFalse(engine.exists())

    def test_batman_launcher_only_closes_bound_direct_child_while_original_handle_is_held(self):
        self.batman_templates()
        launcher = self.exe.with_name("BmLauncher.exe")
        spec = dict(path=str(launcher), sha256=runner.sha(launcher))
        parent = dict(identity=self.source, exited=self.source["created"] + 200, exit_code=0)
        row = dict(ProcessId=99, ParentProcessId=self.source["pid"], ExecutablePath=str(launcher))
        self.inventory.return_value = [row]
        child = dict(pid=99, created=self.source["created"] + 100, path=str(launcher), hwnd=12, title="Batman Launcher")
        with (patch.object(desktop.k, "OpenProcess", return_value=81),
              patch.object(desktop.k, "CloseHandle") as release,
              patch.object(runner, "steam_launch_parent", return_value=(row, child)) as recheck,
              patch.object(desktop, "_path", return_value=str(launcher)),
              patch.object(desktop, "_same_handle", return_value=True),
              patch.object(desktop, "windows", return_value=[child]) as windows,
              patch.object(desktop, "close") as close,
              patch.object(desktop, "_wait_exit", return_value=True) as wait,
              patch.object(desktop, "_process_times", return_value=(child["created"], parent["exited"] + 100, 0, 0)),
              patch.object(steam_game._winapi, "GetExitCodeProcess", return_value=0)):
            self.assertTrue(steam_game.close_batman_launcher(spec, parent, self.out))
            close.assert_called_once_with(child)
            release.assert_called_once_with(81)
            self.assertEqual(json.loads((self.out / "launcher-exit.json").read_text())["window"], child)
            close.reset_mock()
            recheck.return_value = (row, child | dict(created=parent["exited"] + 1))
            with self.assertRaisesRegex(RuntimeError, "creation time"):
                steam_game.close_batman_launcher(spec, parent, self.out)
            recheck.return_value = (row | dict(ParentProcessId=555), child)
            with self.assertRaisesRegex(RuntimeError, "parent"):
                steam_game.close_batman_launcher(spec, parent, self.out)
            close.assert_not_called()
            recheck.return_value = (row, child)
            wait.return_value = False
            with self.assertRaisesRegex(TimeoutError, "no forced"):
                steam_game.close_batman_launcher(spec, parent, self.out)
            self.assertEqual(release.call_count, 4)
            wait.return_value = True
            close.reset_mock()
            modal = child | dict(title="Microsoft .NET Framework", hwnd=13)
            windows.return_value = [child, modal]
            with patch.object(steam_game.subprocess, "run", return_value=Mock(returncode=1, stdout=b"")) as probe:
                with self.assertRaisesRegex(RuntimeError, "Unrecognized Batman"):
                    steam_game.close_batman_launcher(spec, parent, self.out)
                close.assert_not_called()
                self.assertIn("DetermineDefaultSystemSettings()", probe.call_args.args[0][-1])
                self.assertIn("Version=1.0.2902.0", probe.call_args.args[0][-1])
                self.assertIn("StaticInitialise(IniFile iniFile", probe.call_args.args[0][-1])
                self.assertFalse((self.out / "redirect-dialog-bound.json").exists())
                probe.return_value = Mock(returncode=0, stdout=b"matched")
                windows.side_effect = [[modal, child], [modal, child], [modal], [child]]
                with patch.object(steam_game.time, "sleep"):
                    steam_game.close_batman_launcher(spec, parent, self.out)
                self.assertEqual([item.args[0] for item in close.call_args_list], [modal, child])
                self.assertEqual(json.loads((self.out / "redirect-dialog-bound.json").read_text())["child"], modal)

    def test_batman_seed_replaced_after_unlock_retains_new_file_even_with_identical_contents(self):
        import guard

        cfg = self.batman_templates()
        docs = self.base / "player"
        steam_game.batman_settings(cfg, docs)
        target = docs / "Config/UserEngine.ini"
        acquire = guard._config_handle

        def concurrent_edit(path, access, disposition):
            if path == target and access & guard.DELETE:
                replacement = self.base / "unrelated.ini"
                replacement.write_bytes(target.read_bytes())
                replacement.replace(target)
            return acquire(path, access, disposition)

        with patch.object(guard, "_config_handle", side_effect=concurrent_edit):
            with self.assertRaisesRegex(RuntimeError, "recovery incomplete"):
                with steam_game.protected_batman_settings(cfg, self.out, Mock()):
                    self.assertTrue(target.is_file())
        self.assertTrue(target.is_file())
        self.assertFalse((target.parent / "UserInput.ini").exists())

    def test_batman_setup_and_game_have_separate_checked_write_intervals(self):
        cfg = self.batman_templates()
        docs = self.base / "player"
        steam_game.batman_settings(cfg, docs)
        launcher = self.exe.with_name("BmLauncher.exe")
        cfg["batman"]["launcher"] = dict(path=str(launcher), sha256=runner.sha(launcher))
        cfg["restore_wait_executables"] = [str(launcher)]
        seed = docs / "Config/UserEngine.ini"
        new_file = docs / "Config/BmGame.ini"
        root = dict(pid=655, created=self.source["created"] - 50, path=sys.executable)
        runner.dump(self.out / "foreground-grant.json", dict(process_id=655, requested_pid=655,
                    caller_pid=654, worker_root=root, granted=False))
        row = dict(ProcessId=99, ParentProcessId=os.getpid(), ExecutablePath=str(launcher))
        process = Mock(pid=99, _handle=81)
        process.wait.return_value = 0
        self.inventory.side_effect = [[row], [], []]
        self.inventory.return_value = []
        now = lambda: steam_game.FILETIME_EPOCH + steam_game.time.time_ns() // 100
        observed = dict(pid=99, path=str(launcher), title="Batman Launcher", hwnd=12)

        def spawn(*args, **kwargs):
            observed["created"] = now()
            with seed.open("ab") as stream:
                stream.write(b"SetupOnly=1\r\n")
            new_file.write_bytes(b"FirstRun=True")
            return process

        with (patch.object(steam_game.subprocess, "Popen", side_effect=spawn) as start,
              patch.object(steam_game.os, "getppid", return_value=655),
              patch.object(runner, "query_processes", return_value=[
                  dict(ProcessId=655, ParentProcessId=654, ExecutablePath=sys.executable)]),
              patch.object(desktop, "process_path", return_value=sys._base_executable),
              patch.object(desktop, "process_metrics", return_value=self.source),
              patch.object(desktop.k, "OpenProcess", side_effect=AssertionError("retain original handle")),
              patch.object(runner, "steam_launch_parent", return_value=(row, observed)),
              patch.object(desktop, "_path", return_value=str(launcher)),
              patch.object(desktop, "_same_handle", return_value=True),
              patch.object(desktop, "windows", return_value=[observed]),
              patch.object(desktop, "close") as close,
              patch.object(desktop, "_wait_exit", return_value=True),
              patch.object(desktop, "_process_times", side_effect=lambda h: (observed["created"], now(), 0, 0)),
              patch.object(steam_game._winapi, "GetExitCodeProcess", return_value=0),
              steam_game.protected_batman_settings(cfg, self.out, Mock())):
            steam_game.prepare_batman_launcher(cfg, self.out, {})
            with self.assertRaises(FileExistsError):
                steam_game.prepare_batman_launcher(cfg, self.out, {})
            start.assert_called_once()
            close.assert_called_once_with(observed)
            self.assertEqual(start.call_args.args[0], [str(launcher)])
            self.assertEqual(start.call_args.kwargs["cwd"], launcher.parent)
            before = self.out / "batman-preset/after"
            files = json.loads((before / "settings.json").read_text())
            self.assertIn("SetupOnly", files[str(seed)]["fields"])
            self.assertEqual(runner.sha(before / seed.name), files[str(seed)]["sha256"])
            owner = self.source | dict(created=now())
            runner.dump(self.out / "owned-process.json", owner)
            new_file.write_bytes(b"AfterPreset=True")
            seed.write_bytes(b"FirstRun=False")
            runner.dump(self.out / "steam-direct-exit.json", dict(identity=owner, exit_code=0, exited=now()))
        self.assertFalse(new_file.exists())
        self.assertFalse(seed.exists())

    def test_batman_worker_requires_the_original_direct_process_or_exact_one_hop_venv(self):
        root = dict(pid=10, path=sys.executable, created=33)
        grant = dict(worker_root=root, process_id=10, requested_pid=10, caller_pid=5)
        runner.dump(self.out / "foreground-grant.json", grant)
        with (patch.object(steam_game.os, "getpid", return_value=10),
              patch.object(steam_game.os, "getppid", return_value=5),
              patch.object(desktop, "process_path", return_value=sys.executable),
              patch.object(desktop, "process_metrics", return_value=root)):
            parent = steam_game.batman_worker_identity(self.out)
        self.assertEqual(parent["identity"], root)
        with self.assertRaisesRegex(RuntimeError, "original process handle"):
            steam_game.validate_batman_worker(grant, parent | dict(identity=root | dict(created=34)))
        redirected = parent | dict(identity=dict(pid=12, path=sys._base_executable, created=40), worker_parent_pid=10)
        steam_game.validate_batman_worker(grant, redirected)
        with self.assertRaisesRegex(RuntimeError, "direct child"):
            steam_game.validate_batman_worker(grant, redirected | dict(worker_parent_pid=13))
        with self.assertRaisesRegex(RuntimeError, "image or creation"):
            steam_game.validate_batman_worker(grant, redirected | dict(identity=root | dict(path="unrelated.exe")))
        with (patch.object(steam_game.os, "getppid", return_value=10),
              patch.object(desktop, "process_path", return_value=sys._base_executable),
              patch.object(desktop, "process_metrics", return_value=dict(created=40)),
              patch.object(runner, "query_processes", return_value=[
                  dict(ProcessId=10, ParentProcessId=777, ExecutablePath=sys.executable)])):
            with self.assertRaisesRegex(RuntimeError, "parent chain"):
                steam_game.batman_worker_identity(self.out)

    def test_batman_staged_files_reject_unauthorized_writes_before_and_after_owned_process(self):
        initial = dict(identity=[1, 2, 3], created=9, written=12, sha256="A")
        periods = [(22, 35), (40, 50)]
        for written in (12, 20, 37, 51):
            with self.assertRaisesRegex(RuntimeError, "Unattributed"):
                steam_game.check_batman_file(initial, initial | dict(written=written, sha256="B"), periods)
        for written in (23, 45):
            steam_game.check_batman_file(initial, initial | dict(written=written, sha256="C"), periods)

    def test_batman_fallback_excludes_a_later_configuration_unless_both_receipts_match(self):
        for related in (False, True):
            cfg = self.batman_templates()
            launcher = self.exe.with_name("BmLauncher.exe")
            cfg["batman"]["launcher"] = dict(path=str(launcher), sha256=runner.sha(launcher))
            out = self.out / str(related)
            out.mkdir()
            docs = out / "player"
            steam_game.batman_settings(cfg, docs)
            receipt = dict(identity=self.source, exited=self.source["created"] + 200, exit_code=0)
            window = dict(path=str(launcher), pid=81, hwnd=9, created=self.source["created"] + 100)
            runner.dump(out / "owned-process.json", self.source)
            runner.dump(out / "steam-direct-exit.json", receipt)
            runner.dump(out / "launcher-bound.json", dict(parent=receipt, child=window, sha256=runner.sha(launcher),
                        parent_pid=self.source["pid"] if related else 999))
            runner.dump(out / "launcher-exit.json", dict(window=window, exited=2 ** 63))
            target = docs / "Config/BmGame.ini"
            with ExitStack() as checks:
                if not related:
                    checks.enter_context(self.assertRaisesRegex(RuntimeError, "recovery incomplete"))
                with steam_game.protected_batman_settings(cfg, out, Mock()):
                    target.write_bytes(b"generated")
            self.assertEqual(target.exists(), not related)

    def test_batman_complete_requires_live_scene_capture_and_displayed_results(self):
        session = steam_game.SteamSession.__new__(steam_game.SteamSession)
        session.out, session.window, session.event, session.status = self.out, self.source, Mock(), {}
        session.cfg = dict(steam_scene="benchmark", capture_hold_seconds=30,
                           batman=dict(api="dx9", complete=True, vsync_requested=False))
        session.carrier = Mock(identity=dict(api="dx9"))
        session.launch_started = 100
        order = []
        final = "Benchmark complete - press ESC\nMinimum 86\nMaximum 355\nAverage 201"
        frames = iter(["Startup", "Benchmark Active", final])

        def next_frame(label):
            path = self.out / (label + ".png")
            path.write_bytes(b"observed")
            text = next(frames)
            order.append(text)
            return dict(text=text), path

        session.batman_screen = next_frame
        session.capture_hold = lambda: order.append("capture")
        with (patch.object(steam_game.time, "monotonic", return_value=110),
              patch.object(steam_game.time, "sleep")):
            session.batman_scene()
            self.assertEqual(order, ["Startup", "Benchmark Active", "capture", final])
            self.assertEqual(session.status["benchmark_game_fps"][0]["average"], 201)
            self.assertEqual(json.loads((self.out / "batman-result.json").read_text())["renderer"]["observed_api"], "dx9")
            frames = iter(["Benchmark Active"])
            session.carrier.identity["api"] = "dx11"
            with self.assertRaisesRegex(RuntimeError, "renderer disagrees"):
                session.batman_scene()
            self.assertEqual(order.count("capture"), 1)

    def test_batman_region_preflight_accepts_both_renderers_and_native_or_carrier(self):
        import hdr_region

        self.legacy_files()
        self.batman_templates()
        (self.exe.parent / "steam_appid.txt").write_text("200260")
        self.args.hdr_region_dll = self.root / "reader.dll"
        with patch.object(hdr_region, "prepare", return_value=dict(verified=True)) as prepare:
            for game, mode in (("batman-dx9", "bridge"), ("batman-dx11", "native")):
                self.args.game = game
                runner.dump(self.root / "bridge-inputs.json", dict(control=mode))
                cfg = steam_game.resolve_target(self.args, location=self.location)
                self.assertTrue(cfg["hdr_region"]["verified"])
                self.assertEqual(bool(cfg.get("carrier")), mode == "bridge")
            self.assertEqual(prepare.call_count, 2)

    def test_batman_steady_diagnostic_replaces_warmup_with_first_failed_hud_until_success(self):
        for success in (False, True):
            session = steam_game.SteamSession.__new__(steam_game.SteamSession)
            session.out = runner.output_lifecycle.open_game_capture(runner.ROOT, self.base / f"hud-{success}")
            session.cfg = dict(steam_scene="benchmark", capture_hold_seconds=10, hdr_region=True,
                               batman=dict(api="dx11", complete=True, vsync_requested=False))
            session.carrier = Mock(identity=dict(api="dx11"))
            session.window, session.status, session.event = self.source, {}, Mock()
            session.capture_hold, session.launch_started = Mock(), 100
            review, work = session.out / "capture-review", session.out / "capture-work/batman"
            review.mkdir(exist_ok=True)
            clock = [101]
            complete = "Benchmark complete - press ESC Minimum Maximum Average 52 321 135"
            valid = "Benchmark Active Minimum Maximum Average 52 321 135"
            incomplete = "Benchmark Active Minimum Maximum Average SS 321 135"
            samples = {"probe-37s": valid, "probe-62s": "", "probe-75s": incomplete,
                       "probe-95s": valid if success else incomplete, "probe-115s": complete}

            def observe(label):
                path = review / ("batman-" + label + ".png")
                path.write_bytes(label.encode("ascii"))
                runner.dump(path.with_suffix(".json"), dict(label=label))
                return dict(text=samples.get(label, "")), path

            session.batman_screen = observe
            with (patch.object(steam_game.time, "monotonic", side_effect=lambda: clock[0]),
                  patch.object(steam_game.time, "sleep", side_effect=lambda d: clock.__setitem__(0, clock[0] + d))):
                if success:
                    session.batman_scene()
                    session.capture_hold.assert_called_once()
                else:
                    with self.assertRaisesRegex(RuntimeError, "ended before the requested capture"):
                        session.batman_scene()
                    session.capture_hold.assert_not_called()
            self.assertEqual((work / "batman-hud-diagnostic.png").read_bytes(), b"probe-37s")
            failure = "batman-steady-hud-diagnostic.png"
            evidence = (work if success else review) / failure
            self.assertEqual(evidence.read_bytes(), b"probe-75s")
            self.assertEqual(json.loads(evidence.with_suffix(".json").read_text())["label"], "probe-75s")
            self.assertTrue(runner.output_lifecycle.finish_game_capture(
                session.out, "Passed" if success else "Failed", collectors_stopped=True,
                game_exited=True, originals_restored=True))
            self.assertEqual((review / failure).exists(), not success)

    def test_batman_activity_only_starts_capture_once_and_never_supplies_fps_or_reopens_a_completed_scene(self):
        for already_finished in (False, True):
            session = steam_game.SteamSession.__new__(steam_game.SteamSession)
            session.out = self.out
            session.window, session.event, session.status = self.source, Mock(), {}
            session.carrier = Mock(identity=dict(api="dx11"))
            session.cfg = dict(steam_scene="benchmark", capture_hold_seconds=65, hdr_region=True,
                               batman=dict(api="dx11", complete=True, vsync_requested=False))
            session.batman_sample_path = Mock(side_effect=lambda path, role: path)
            session.launch_started, clock = 100, [100]
            session.capture_hold = Mock(side_effect=lambda: self.assertEqual(clock[0], 195))
            activity = dict(text="Benchmark Active Minimum Maximum Average ss 120 10B",
                            benchmark_hud="Benchmark Active Minimum Maximum Average", benchmark_activity=True)
            complete = "Benchmark complete - press ESC Minimum Maximum Average "
            def observe(label):
                frame = {"probe-37s": activity, "probe-75s": dict(text=complete + "120 IOS") if already_finished else
                         dict(text="YR.a8enc@nark Rctive Minimum Maximum Average 120 104"),
                         "probe-95s": activity, "probe-115s": dict(text=complete + "120 IOS"),
                         "probe-result-retry": dict(text=complete + "47 182 113")}.get(label, dict(text=""))
                path = self.out / f"{already_finished}-{label}.png"
                path.write_bytes(label.encode("ascii"))
                return frame, path
            session.batman_screen = observe
            with (patch.object(steam_game.time, "monotonic", side_effect=lambda: clock[0]),
                  patch.object(steam_game.time, "sleep", side_effect=lambda d: clock.__setitem__(0, clock[0] + d))):
                if already_finished:
                    with self.assertRaisesRegex(RuntimeError, "ended before the requested capture"):
                        session.batman_scene()
                    session.capture_hold.assert_not_called()
                else:
                    session.batman_scene()
                    session.capture_hold.assert_called_once()
                    self.assertEqual(session.status["benchmark_game_fps"],
                                     [dict(run=1, minimum=47, maximum=182, average=113)])

    def test_batman_unreadable_score_preserves_completion_capture_and_fresh_escape(self):
        session = steam_game.SteamSession.__new__(steam_game.SteamSession)
        session.out, session.window, session.event, session.status = self.out, self.source, Mock(), {}
        session.cfg = dict(steam_scene="benchmark", capture_hold_seconds=10,
                           hdr_region=True, batman=dict(api="dx11", complete=True, vsync_requested=False))
        session.carrier = Mock(identity=dict(api="dx11"))
        session.launch_started, clock = 100, [100]
        session.capture_hold = Mock()
        session.batman_sample_path = Mock(side_effect=lambda path, role: path)
        caption = "Benchmark complete - press ESC Minimum Maximum Average 120"
        frames = []
        def observe(label):
            frames.append(label)
            data = {"probe-62s": "Benchmark Active Minimum Maximum Average 59 120 80",
                    "probe-75s": caption, "probe-result-retry": caption}.get(label, "")
            path = self.out / (label + ".png")
            path.write_bytes(label.encode("ascii"))
            return dict(text=data), path
        session.batman_screen = observe
        with (patch.object(steam_game.time, "monotonic", side_effect=lambda: clock[0]),
              patch.object(steam_game.time, "sleep", side_effect=lambda d: clock.__setitem__(0, clock[0] + d))):
            with self.assertRaisesRegex(RuntimeError, "FPS values could not be verified"):
                session.batman_scene()
        session.capture_hold.assert_called_once()
        self.assertEqual(frames[-2:], ["probe-75s", "probe-result-retry"])
        self.assertEqual(session.status["functionality"], "engine_benchmark_completion_observed")
        self.assertEqual(session.status["benchmark_score_status"], "unreadable")
        self.assertIsNone(session.status["benchmark_game_fps"])
        self.assertEqual(session.batman_completed_at, clock[0])
        result = json.loads((self.out / "batman-result.json").read_text("utf-8"))
        self.assertTrue(result["completion_observed"])
        self.assertTrue(result["capture_completed"])
        self.assertEqual(result["runs"], [])
        self.assertEqual(result["score_status"], "unreadable")
        self.assertEqual(result["image_sha256"], runner.sha(self.out / "probe-result-retry.png"))

    def test_batman_region_uses_full_verified_client_and_paired_review_lifecycle(self):
        import hdr_region

        session = steam_game.SteamSession.__new__(steam_game.SteamSession)
        session.out = runner.output_lifecycle.open_game_capture(runner.ROOT, self.base / "dda-capture")
        session.window = self.source | dict(title="Batman: Arkham City (32-bit, DX9)")
        session.cfg = dict(steam_scene="benchmark", capture_hold_seconds=20, hdr_region=dict(reader=True),
                           ocr_executable="mock-only", batman=dict(api="dx9", complete=True, vsync_requested=False))
        session.carrier = Mock(identity=dict(api="dx9", pid=308, generation=4))
        session.batman_startup_output = Mock(return_value=dict(output_pid=308, output_hwnd=90))
        session.steam_game_child = Mock(pid=self.source["pid"], _handle=88)
        session.steam_game_child.poll.return_value = None
        session.verified_batman_window, session.activate, session.event = Mock(return_value=True), Mock(), Mock()
        session.launch_started, session.status = 100, {}
        clock = [102]
        labels = []
        valid = "Benchmark Active Minimum Maximum Average 63 349 183"
        screens = iter(["Startup", "", "", valid, "Benchmark Active Minimum Maximum Average -214748364",
                        "Benchmark Active Minimum Maximum Average 349 183",
                        "Benchmark complete - press ESC Minimum Maximum Average 63 34B", "Quit?"])
        session.batman_hud_ocr = Mock(side_effect=[valid, "Benchmark complete - press ESC Minimum Maximum Average 63 349 183"])
        review = session.out / "capture-review"
        transient = session.out / "capture-work/batman"

        def capture(out, window, settings, *, label, roi, carrier):
            labels.append(label)
            self.assertEqual((window, roi), (session.window, (0, 0, 3840, 2160)))
            self.assertEqual(carrier, session.carrier.identity if session.carrier else None)
            path = review / (label + ".png")
            path.write_bytes(label.encode("ascii"))
            receipt = dict(width=3840, height=2160, output_pid=(carrier or window)["pid"], output_hwnd=90,
                           sha256=runner.sha(path))
            runner.dump(path.with_suffix(".json"), receipt)
            return receipt

        def wait(seconds):
            clock[0] += seconds

        capture_times = []
        session.capture_hold = Mock(side_effect=lambda: (capture_times.append(clock[0]), wait(20)))
        with (patch.object(steam_game.time, "monotonic", side_effect=lambda: clock[0]),
              patch.object(steam_game.time, "sleep", side_effect=wait),
              patch.object(desktop, "_same_handle", return_value=True),
              patch.object(desktop, "require_foreground"),
              patch.object(desktop, "client_screen_rect", return_value=(10, 20, 3850, 2180)),
              patch.object(desktop.ImageGrab, "grab", side_effect=AssertionError("PIL fallback")),
              patch.object(hdr_region, "capture", side_effect=capture) as probe,
              patch.object(steam_game.subprocess, "run", side_effect=lambda *a, **kw:
                           Mock(stdout=json.dumps(dict(text=next(screens), language="en-US", fallback=False))
                                .encode("utf8"))) as ocr):
            session.batman_scene()
            self.assertTrue(all(call.args[0][-1] == "--prefer-en-US" for call in ocr.call_args_list))
            self.assertEqual(labels, ["batman-first", "batman-probe-15s", "batman-probe-25s", "batman-probe-37s",
                                      "batman-probe-62s", "batman-probe-75s", "batman-probe-115s"])
            self.assertEqual(capture_times, [175])
            session.capture_hold.assert_called_once()
            self.assertEqual(session.status["benchmark_game_fps"][0]["average"], 183)
            session.carrier = None
            session.batman_screen("close")
            session.batman_startup_output.assert_called_once_with((10, 20, 3850, 2180))
            self.assertEqual([call.args[0].name for call in session.batman_hud_ocr.call_args_list],
                             ["batman-probe-75s.png", "batman-probe-115s.png"])
            probe.side_effect = RuntimeError("capture region obscured")
            with self.assertRaisesRegex(RuntimeError, "obscured"):
                session.batman_screen("blocked")
        for directory, roles in ((review, ("first", "active", "result", "close")),
                                 (transient, ("probe-15s", "probe-25s", "hud-diagnostic", "probe-62s"))):
            self.assertEqual({p.name for p in directory.iterdir()},
                             {f"batman-{role}.{ext}" for role in roles for ext in ("png", "json")})
        self.assertTrue(runner.output_lifecycle.finish_game_capture(session.out, "Passed", collectors_stopped=True,
                                                                  game_exited=True, originals_restored=True))
        self.assertFalse((transient / "batman-hud-diagnostic.png").exists())
        self.assertTrue((review / "batman-result.png").is_file())

    def test_tomb_complete_benchmark_runs_once_and_only_collects_the_games_new_report(self):
        self.legacy_files()
        self.args.game, self.args.scene = "tomb-raider-2013", "benchmark"
        self.args.complete_benchmark = True
        previous = self.exe.parent / "benchmarkresults 2000-01-01 12-00-00.txt"
        previous.write_bytes(b"player")
        (self.exe.parent / "bigfile.000.tiger").write_bytes(b"graphics")
        cfg = steam_game.resolve_target(self.args, location=self.location)
        self.assertIn(str(previous), cfg["lock_files"])
        argv = [str(self.exe), *cfg["steam_args"]]
        self.assertEqual(steam_game.prepare_benchmark(cfg, self.out, argv), self.exe.parent)
        directory = self.out / "benchmark"
        ini = self.root / "tr.ini"
        self.assertEqual(argv[1:], ["-benchmark", "-benchmarkini", str(ini)])
        self.assertEqual(steam_game.tomb_command_line(argv),
                         subprocess.list2cmdline([str(self.exe)]) +
                         f' -benchmark -benchmarkini "{ini}"')
        self.assertEqual(ini.read_text(encoding="ascii"), "Fullscreen=0\nExclusiveFullscreen=0\nVSyncMode=0\n")
        self.assertEqual(json.loads((directory / "start.json").read_text())["ini_sha256"], runner.sha(ini))
        with self.assertRaisesRegex(ValueError, "one new Tomb Raider"):
            steam_game.collect_benchmark(cfg, self.out, self.source)
        score = self.exe.parent / datetime.now().strftime("benchmarkresults %Y-%m-%d %H-%M-%S.txt")
        score.write_bytes(b"Min FPS: 74.2\nMax FPS: 253.6\nAverage FPS: 165.1\n")
        with self.assertRaisesRegex(ValueError, "Stale"):
            steam_game.collect_benchmark(cfg, self.out, dict(self.source, created=2 ** 63), exited=2 ** 63)
        self.assertTrue(score.exists())
        session = steam_game.SteamSession.__new__(steam_game.SteamSession)
        session.out, session.window, session.cfg = self.out, self.source, cfg
        session.status, session.event = {}, Mock()
        session.steam_game_child = Mock(pid=self.source["pid"], _handle=1234)
        session.steam_game_child.wait.return_value = session.steam_game_child.poll.return_value = 0
        with (patch.object(desktop, "same_process", return_value=False),
              patch.object(desktop, "_process_times", return_value=(self.source["created"], 2 ** 63, 0, 0)),
              patch.object(desktop, "close_owned_or_terminate") as close):
            session.wait_benchmark()
            session.shutdown_game()
            close.assert_not_called()
        self.assertEqual(session.status["safe_exit"], "benchmark_self_exit_confirmed")
        self.assertEqual(session.status["benchmark_game_fps"][0]["average"], 165.1)
        data = json.loads((directory / "result.json").read_text(encoding="utf8"))
        self.assertFalse(score.exists())
        self.assertEqual(previous.read_bytes(), b"player")
        self.assertEqual(data["source_sha256"], runner.sha(directory / score.name))
        self.assertEqual(data["identity"], self.source)
        self.assertTrue(data["restored"])

    def test_tomb_fullscreen_single_and_loop_launch_use_only_stock_arguments(self):
        self.legacy_files()
        self.args.game, self.args.scene = "tomb-raider-2013", "benchmark"
        self.args.windowed = False
        (self.exe.parent / "bigfile.000.tiger").write_bytes(b"graphics")
        for single in (True, False):
            self.args.complete_benchmark = single
            cfg = steam_game.resolve_target(self.args, location=self.location)
            folder = self.out / str(single)
            folder.mkdir()
            command = [str(self.exe), *cfg["steam_args"]]
            self.assertEqual(steam_game.prepare_benchmark(cfg, folder, command), self.exe.parent)
            self.assertEqual(command[1:], ["-benchmark"] if single else ["-benchmark", "-loop"])
            self.assertFalse((self.root / "tr.ini").exists())
            self.assertEqual("complete_benchmark" in cfg, single)

    def test_tomb_windowed_loop_observes_before_collection_and_never_claims_scene(self):
        self.legacy_files()
        self.args.game, self.args.scene = "tomb-raider-2013", "benchmark"
        self.args.complete_benchmark = False
        (self.exe.parent / "bigfile.000.tiger").write_bytes(b"graphics")
        cfg = steam_game.resolve_target(self.args, location=self.location)
        command = [str(self.exe), *cfg["steam_args"]]
        steam_game.prepare_benchmark(cfg, self.out, command)
        self.assertEqual(command[1:], ["-benchmark", "-benchmarkini", str(self.root / "tr.ini"), "-loop"])
        self.assertTrue(steam_game.tomb_command_line(command).endswith(f' -benchmarkini "{self.root / "tr.ini"}" -loop'))
        session = steam_game.SteamSession.__new__(steam_game.SteamSession)
        session.cfg, session.out, session.window, session.status = cfg, self.out, self.source, {}
        session.launch_started, session.carrier, session.event = 100, Mock(), Mock()
        session.steam_game_child = Mock(pid=self.source["pid"])
        session.steam_game_child.wait.side_effect = subprocess.TimeoutExpired("mock", 40)
        session.activate, session.refresh_startup_window = Mock(), Mock(return_value=True)
        sequence = []
        session.observe_tomb_benchmark = lambda: sequence.append("probe")
        session.capture_hold = lambda: sequence.append("capture")
        with patch.object(steam_game.time, "monotonic", return_value=105):
            session.smoke()
        session.steam_game_child.wait.assert_called_once_with(timeout=40)
        session.carrier.require_current.assert_called_once()
        self.assertEqual(sequence, ["probe", "capture"])
        self.assertEqual(session.status["functionality"], "benchmark_loop_requested_scene_unverified")
        session.steam_game_child.wait.side_effect = None
        session.steam_game_child.wait.return_value = 0
        with self.assertRaisesRegex(RuntimeError, "before loop capture"):
            session.stage_tomb_benchmark()
        self.assertEqual(sequence, ["probe", "capture"])

    def test_tomb_probe_grabs_only_original_foreground_hwnd_once_within_deadline(self):
        from PIL import Image

        session = steam_game.SteamSession.__new__(steam_game.SteamSession)
        session.out, session.window, session.event, session.status = self.out, self.source, Mock(), {}
        session.cfg = dict(complete_benchmark=dict(kind="tomb-raider", windowed=True, timeout_seconds=180))
        session.launch_started = 100
        child = session.steam_game_child = Mock(pid=self.source["pid"], _handle=1234)
        child.wait.side_effect = [subprocess.TimeoutExpired("mock", 45), 0]
        child.poll.return_value = None
        with (patch.object(desktop, "_same_handle", return_value=True) as verify,
              patch.object(desktop, "require_foreground") as foreground,
              patch.object(desktop.u, "IsIconic", return_value=False),
              patch.object(desktop, "client_screen_rect", return_value=(50, 90, 178, 162)),
              patch.object(desktop.ImageGrab, "grab", return_value=Image.new("RGB", (128, 72))) as grab,
              patch.object(desktop, "same_process", return_value=False),
              patch.object(desktop, "_process_times", return_value=(self.source["created"], 2 ** 63, 0, 0)),
              patch.object(steam_game, "collect_benchmark", return_value=[]),
              patch.object(steam_game.time, "monotonic", side_effect=[100, 146])):
            session.stage_tomb_benchmark()
            session.wait_benchmark()
            grab.assert_called_once_with(window=self.source["hwnd"])
            self.assertEqual(verify.call_count, 2)
            self.assertEqual(foreground.call_count, 2)
            self.assertEqual([call.kwargs["timeout"] for call in child.wait.call_args_list], [45, 134])
        path = self.out / runner.output_lifecycle.CAPTURE_REVIEW / "tomb-benchmark-45s.png"
        self.assertTrue(path.is_file())
        self.assertEqual([event.args[0] for event in session.event.call_args_list],
                         ["benchmark_probe_wait", "benchmark_client_observed", "benchmark_wait"])

    def test_tomb_probe_rejects_foreground_loss_without_desktop_fallback(self):
        from PIL import Image

        session = steam_game.SteamSession.__new__(steam_game.SteamSession)
        session.cfg = {}
        session.out, session.window, session.event = self.out, self.source, Mock()
        child = session.steam_game_child = Mock(pid=self.source["pid"], _handle=1234)
        child.poll.return_value = None
        with (patch.object(desktop, "_same_handle", side_effect=[False, True, True]),
              patch.object(desktop, "require_foreground", side_effect=[None, RuntimeError("focus")]),
              patch.object(desktop.u, "IsIconic", return_value=False),
              patch.object(desktop, "client_screen_rect", return_value=(50, 90, 178, 162)),
              patch.object(desktop.ImageGrab, "grab", return_value=Image.new("RGB", (128, 72))) as grab):
            session.observe_tomb_benchmark()
            grab.assert_not_called()
            session.observe_tomb_benchmark()
            grab.assert_called_once_with(window=self.source["hwnd"])
            self.assertEqual(session.event.call_args.args[0], "benchmark_client_unobserved")
        self.assertFalse((self.out / runner.output_lifecycle.CAPTURE_REVIEW).exists())

    def test_unrecognized_or_concurrent_tomb_reports_are_never_removed(self):
        self.legacy_files()
        score = self.exe.parent / datetime.now().strftime("benchmarkresults %Y-%m-%d %H-%M-%S.txt")
        score.write_bytes(b"unverified text")
        other = self.exe.parent / "benchmarkresults unknown.txt"
        other.write_bytes(b"unrelated")
        plan = dict(kind="tomb-raider", existing_reports=[])
        with self.assertRaisesRegex(ValueError, "one new"):
            steam_game.collect_tomb_report(plan, self.out, self.exe.parent, self.source, 2 ** 63)
        self.assertEqual(other.read_bytes(), b"unrelated")
        plan["existing_reports"] = [other.name]
        with self.assertRaisesRegex(ValueError, "ambiguous"):
            steam_game.collect_tomb_report(plan, self.out, self.exe.parent, self.source, 2 ** 63)
        self.assertEqual((self.out / score.name).read_bytes(), score.read_bytes())

    def test_tomb_window_reads_only_owned_static_controls_with_bounded_wait(self):
        user = Mock()
        def read_label(hwnd, message, size, pointer, flags, timeout, count):
            self.assertEqual((hwnd, message, flags, timeout), (111, 13, 2, 100))
            buffer = (ctypes.c_wchar * size).from_address(pointer)
            buffer.value = "Failed to open BIGFILE.000"
            count._obj.value = len(buffer.value)
            return 1
        def read_class(hwnd, buffer, size):
            buffer.value = {46: "#32770", 111: "Static", 112: "Edit", 113: "Static"}[hwnd]
            return len(buffer.value)
        def read_pid(hwnd, pid):
            pid._obj.value = 9 if hwnd == 113 else self.source["pid"]
            return 1
        user.SendMessageTimeoutW.side_effect = read_label
        user.GetClassNameW.side_effect = read_class
        user.GetWindowThreadProcessId.side_effect = read_pid
        user.EnumChildWindows.side_effect = lambda parent, callback, _: [callback(h, 0) for h in (111, 112, 113)]
        with patch.object(desktop, "u", user):
            details = carrier_guard.source_window_details(self.source)
            self.assertEqual(details["controls"], [dict(kind="Static", text="Failed to open BIGFILE.000")])
            self.assertTrue(details["dialog"])
            user.SendMessageTimeoutW.assert_called_once()
            with patch.object(desktop, "window_alive", side_effect=[True, False]):
                self.assertFalse(carrier_guard.source_window_details(self.source)["available"])

    def test_native_tomb_diagnosis_rejects_breakpoint_despite_zero_exit_and_ignores_prior_dumps(self):
        log = self.base / "Tomb Raider.log"
        old = self.base / "Tomb Raider-old.mdmp"
        old.write_bytes(b"prior")
        cfg = dict(tomb_native=dict(log=str(log), prior_dumps=[old.name], prefix=dict(exists=False)))
        log.write_bytes(b"[Main] Current directory: wrong\n[ASSERT] Fatal error: Failed to open BIGFILE.000\n")
        self.assertTrue(steam_game.tomb_native_diagnostics(cfg, self.out, self.source, 2 ** 63))
        details = json.loads((self.out / "tomb-native.json").read_text(encoding="utf8"))
        self.assertTrue(details["missing_bigfile"])
        self.assertFalse(details["cwd_matches_exe"])
        self.assertEqual(details["dumps"], [])
        log.write_bytes(b"[Render] Using DirectX 11\n")
        self.assertFalse(steam_game.tomb_native_diagnostics(cfg, self.out, self.source, 2 ** 63))
        fresh = self.base / "Tomb Raider-new.mdmp"
        fresh.write_bytes(b"crash")
        self.assertTrue(steam_game.tomb_native_diagnostics(cfg, self.out, self.source, 2 ** 63))
        self.assertEqual(fresh.read_bytes(), b"crash")

    def test_crysis_full_demo_extracts_only_four_fresh_runs_then_restores_log(self):
        self.legacy_files()
        from test_bridge_deploy import image
        image(self.exe.with_name("Crysis.exe"), x86=True, dll=False)
        self.args.game, self.args.scene = "crysis64-dx10", "gpu-benchmark"
        self.args.complete_benchmark = True
        demo = self.exe.parent / "Game/Config/benchmark_gpu.cfg"
        level = self.exe.parent / "Game/Levels/island/benchmark_gpu.tmd"
        log = level.with_suffix(".log")
        for path in (demo, level):
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"demo_file = benchmark_gpu\ndemo_num_runs = 4\ndemo_quit = 1\ndemo\n")
        log.write_bytes(b"original\n")
        cfg = steam_game.resolve_target(self.args, location=self.location)
        with runner.protected_game_run(cfg, self.out, runner.protected_game_files(cfg)):
            self.assertEqual(steam_game.prepare_benchmark(cfg, self.out, []), self.exe.parent)
            with self.assertRaisesRegex(ValueError, "did not update"):
                steam_game.collect_benchmark(cfg, self.out, self.source)
            sample = (b"Play Time: 1.2s, Average FPS: 188.32\n"
                      b"Min FPS: 120.4 at frame 18, Max FPS: 300.21 at frame 33\n")
            delta = sample * 4 + b"TimeDemo Play Ended, (4 Runs Performed)\n"
            log.write_bytes(b"original\n" + delta)
            rows = steam_game.collect_benchmark(cfg, self.out, self.source)
            self.assertEqual(len(rows), 4)
            self.assertEqual(rows[1]["maximum"], 300.21)
            self.assertEqual((self.out / "benchmark/benchmark_gpu.log").read_bytes(), delta)
            with self.assertRaisesRegex(ValueError, "completed run count"):
                steam_game.benchmark_metrics(sample, cfg["complete_benchmark"])
        self.assertEqual(log.read_bytes(), b"original\n")

    def test_carrier_recovery_requires_collector_exit_and_its_verified_sessions(self):
        stop = Mock()
        final = {}
        with patch.dict(sys.modules, carrier_capture=SimpleNamespace(ensure_runner_stopped=stop)):
            self.assertTrue(runner.confirm_capture_shutdown(self.out, self.source, True, final))
            (self.out / "carrier-capture").mkdir()
            self.assertFalse(runner.confirm_capture_shutdown(self.out, self.source, False, final))
            stop.assert_not_called()
            self.assertTrue(runner.confirm_capture_shutdown(self.out, self.source, True, final))
            stop.assert_called_once_with(self.out, self.source)
            stop.side_effect = RuntimeError("unconfirmed session")
            self.assertFalse(runner.confirm_capture_shutdown(self.out, self.source, True, final))
            self.assertIn("unconfirmed session", final["trace_stop_error"])

    def test_private_vulkan_layer_is_restricted_to_owned_source_environment(self):
        self.legacy_files()
        self.args.game = "portal2-vulkan"
        layer = self.root / "layer"
        layer.mkdir()
        for path in (layer / "ReShade32.dll", layer / "ReShade32.json",
                     self.exe.parent / "bin/shaderapivk.dll", self.exe.parent / "bin/dxvk_d3d9.dll"):
            path.parent.mkdir(exist_ok=True)
            path.write_bytes(b"fixture")
        with patch.dict(os.environ, VK_IMPLICIT_LAYER_PATH="", VK_ADD_IMPLICIT_LAYER_PATH="",
                        DISABLE_VK_LAYER_reshade_1="0"):
            cfg = steam_game.resolve_target(self.args, location=self.location)
            self.assertEqual(cfg["carrier"]["api"], "vulkan")
            self.assertEqual(Path(cfg["carrier"]["source_host"]), layer / "ReShade32.dll")
            self.assertEqual(len(cfg["carrier"]["source_runtime"]), 2)
            self.assertIn("-vulkan", cfg["steam_args"])
            env = steam_game.child_environment(cfg)
            self.assertEqual(env["VK_ADD_IMPLICIT_LAYER_PATH"], str(layer))
            for key in ("DXVK_LOG_PATH", "DXVK_STATE_CACHE_PATH"):
                self.assertEqual(Path(env[key]), layer.parent)
            self.assertEqual(os.environ["VK_ADD_IMPLICIT_LAYER_PATH"], "")
            os.environ["VK_IMPLICIT_LAYER_PATH"] = "other"
            with self.assertRaisesRegex(ValueError, "isolated"):
                steam_game.child_environment(cfg)

    def test_portal_map_binds_active_slot_locks_config_and_respects_existing_keys(self):
        self.legacy_files()
        self.args.scene = "laser-intro"
        profile = self.base / "userdata/1234/620/remote/cfg/config.cfg"
        slot = self.exe.parent / "portal2/SAVE" / str(76561197960265728 + 1234)
        level = self.exe.parent / "portal2/maps/sp_a2_laser_intro.bsp"
        for path in (profile, slot / "steam_autocloud.vdf", slot / "autosave.sav", level):
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"unbindall\r\n")
        with patch.object(steam_game.winreg, "QueryValueEx", return_value=(1234, 4)):
            cfg = steam_game.resolve_target(self.args, location=self.location)
            self.assertIn(str(profile), cfg["lock_files"])
            self.assertNotIn(str(profile), cfg["restorable_files"])
            self.assertIn(str(slot / "autosave.sav"), cfg["lock_files"])
            self.assertNotIn(str(slot / "autosave.sav"), cfg["restorable_files"])
            self.assertIn(str(slot / "autosave01.sav"), cfg["restorable_files"])
            self.assertEqual(cfg["steam_args"][-2:], ["+map", "sp_a2_laser_intro"])
            self.assertNotIn("+bind", cfg["steam_args"])
            self.assertIn("+save_disable", cfg["steam_args"])
            profile.write_bytes(b'unbindall\r\nbind "F8" "save quick"\r\n')
            cfg = steam_game.resolve_target(self.args, location=self.location)
            self.assertIn(str(profile), cfg["lock_files"])
            self.assertEqual(profile.read_bytes(), b'unbindall\r\nbind "F8" "save quick"\r\n')
            self.assertNotIn("+bind", cfg["steam_args"])
            (slot / "steam_autocloud.vdf").unlink()
            with self.assertRaises(FileNotFoundError):
                steam_game.resolve_target(self.args, location=self.location)

    def test_portal_active_cloud_and_both_defaults_remain_locked_and_backed_up(self):
        import guard

        self.legacy_files()
        profile = self.base / "userdata/1234/620/remote/cfg/config.cfg"
        base = self.exe.parent / "portal2/cfg/config_default.cfg"
        dlc = self.exe.parent / "portal2_dlc2/cfg/config_default.cfg"
        for path in (profile, base, dlc):
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b'unbindall\r\nbind "F8" "load quick"\r\nbind "ESCAPE" "cancelselect"\r\n')
        with patch.object(steam_game.winreg, "QueryValueEx", return_value=(1234, 4)):
            cfg = steam_game.resolve_target(self.args, location=self.location)
            self.assertNotIn("+bind", cfg["steam_args"])
            self.assertEqual(set(cfg["portal_configs"]), set(map(str, [profile, base, dlc])))
            with self.assertRaises(FileNotFoundError):
                steam_game.verify_portal_configs(cfg, self.out)
            with guard.ProtectedFiles(cfg["lock_files"], self.out / "protected"):
                steam_game.verify_portal_configs(cfg, self.out, for_pause=True)
                with self.assertRaises(PermissionError):
                    profile.write_bytes(b"changed")
                local = base.with_name("config.cfg")
                local.write_bytes(b'unbindall\nbind "f8" "save quick"\n')
                with self.assertRaisesRegex(RuntimeError, "configuration"):
                    steam_game.verify_portal_configs(cfg, self.out)
                local.unlink()
                with patch.object(steam_game, "portal_profile", return_value=None):
                    with self.assertRaisesRegex(RuntimeError, "account"):
                        steam_game.verify_portal_configs(cfg, self.out)
            dlc.write_bytes(b'unbindall\nbind "ESCAPE" "save quick"\n')
            cfg = steam_game.resolve_target(self.args, location=self.location)
            other = self.base / "custom"
            other.mkdir()
            with guard.ProtectedFiles(cfg["lock_files"], other / "protected"):
                steam_game.verify_portal_configs(cfg, other)
                with self.assertRaisesRegex(RuntimeError, "nonstandard Escape"):
                    steam_game.verify_portal_configs(cfg, other, for_pause=True)
            for content in (b'exec custom.cfg', b'alias force "quit"'):
                dlc.write_bytes(b"unbindall\r\n" + content + b"\r\n")
                cfg = steam_game.resolve_target(self.args, location=self.location)
                self.assertNotIn("portal_configs", cfg)
                self.assertNotIn("+bind", cfg["steam_args"])
            dlc.write_bytes(b"unbindall\r\n")
            profile.with_name("autoexec.cfg").write_bytes(b"// custom")
            cfg = steam_game.resolve_target(self.args, location=self.location)
            self.assertNotIn("portal_configs", cfg)
            self.assertNotIn("+bind", cfg["steam_args"])

    @staticmethod
    def jc2_screen(*lines):
        def row(text, y):
            return dict(text=text, words=[dict(text=word, x=100 + k * 50, y=y, width=40, height=20)
                                          for k, word in enumerate(text.split())])
        return dict(text="\n".join(lines), language="en-US", fallback=False,
                    lines=[row(text, 100 + i * 40) for i, text in enumerate(lines)])

    def test_jc2_requires_unique_title_menu_or_confirmation_text(self):
        decide = lambda screen: steam_game.just_cause_exit_target(screen, (1280, 720))
        menu = ("New Game", "Options", "Benchmark", "Exit to Windows")
        confirm = ("ATTENTION", "Are you sure you want to exit the game?", "Yes", "No")
        start = "Press ENTER to start"
        self.assertEqual(decide(self.jc2_screen(start)), ("start", None))
        self.assertEqual(decide(self.jc2_screen("MAIN MENU", *menu)), ("menu", None))
        self.assertEqual(decide(self.jc2_screen(*menu)), (None, None))
        self.assertEqual(decide(self.jc2_screen(*confirm)), ("confirm", None))
        for labels in (("JUST CAUSE 2",), ("Press Enter",), (start, start), (start, "New Game"),
                       ("Exit to Windows",), (*menu, "Exit to Windows"), (*menu, "Cancel"), (*menu, "Yes", "No"),
                       ("ATTENTION", "Are you sure you want to load the game?", "Yes", "No"),
                       (*confirm, "New Game"), (*confirm, "Save"), (*confirm, "MAIN MENU"), (*confirm, "Benchmark"),
                       (*confirm, *confirm), confirm[1:], ("ATTENTION", "Are you sure you want to exit?", "Yes", "No"),
                       ("ATTENTION", "Are you sure you want to overwrite the game?", "Yes", "No")):
            self.assertEqual(decide(self.jc2_screen(*labels)), (None, None))
        screen = self.jc2_screen(*confirm)
        self.assertEqual(decide(screen | dict(fallback=True)), (None, None))
        screen["lines"][1]["words"][0]["x"] = 1270
        self.assertEqual(decide(screen), (None, None))

    def jc2_session(self):
        session = steam_game.SteamSession.__new__(steam_game.SteamSession)
        helper = self.base / ".local/game-test/xinput-readback.exe"
        helper.parent.mkdir(parents=True, exist_ok=True)
        helper.write_bytes(b"synthetic controller fixture")
        self.enterContext(patch.object(steam_game.virtual_controller, "VERIFIED_SHA256", runner.sha(helper)))
        session.cfg = dict(game="just-cause-2", executable=self.source["path"], hdr_region=dict(root=str(self.base)),
                           controller_path=str(helper), capture_hold_seconds=65, ocr_executable="mock-only")
        session.out, session.window, session.automation_input_blocked = self.out, self.source, False
        session.event, session.carrier = Mock(), Mock()
        session.status = dict(capture_hold="completed_by_signal")
        session.steam_game_child = Mock(pid=self.source["pid"], _handle=123)
        session.steam_game_child.poll.return_value = None
        review = self.out / runner.output_lifecycle.CAPTURE_REVIEW
        review.mkdir(exist_ok=True)

        def capture(label, *, roi):
            self.assertEqual(roi, (0, 0, 3840, 2160))
            path = review / (label + ".png")
            path.write_bytes(label.encode("ascii"))
            receipt = dict(width=3840, height=2160, sha256=runner.sha(path))
            runner.dump(path.with_suffix(".json"), receipt)
            return receipt

        session.observe_region = Mock(side_effect=capture)
        self.enterContext(patch.object(desktop, "_same_handle", return_value=True))
        self.enterContext(patch.object(desktop, "require_foreground"))
        self.enterContext(patch.object(desktop, "client_screen_rect", return_value=(-3840, 0, 0, 2160)))
        self.enterContext(patch.object(desktop, "wait_exit", return_value=False))
        self.enterContext(patch.object(desktop, "close"))
        self.enterContext(patch.object(desktop, "close_owned_or_terminate", return_value="normal_exit_confirmed"))
        self.enterContext(patch.object(desktop, "key"))
        self.enterContext(patch.object(desktop, "click"))
        return session

    def test_jc2_full_client_title_to_exit_and_verified_confirmation(self):
        session = self.jc2_session()
        confirm = self.jc2_screen("O ATTENTION", "Are you sure you want to exit the game?", "Yes", "> No")
        menu = self.jc2_screen("MAIN MENU", *steam_game.JC2_MAIN_ROWS)
        session.just_cause_region = Mock(return_value=(menu, (0, 0, 480, 720)))
        screens = [self.jc2_screen("Press ENTER to start"), *([menu] * 6),
                   confirm, self.jc2_screen("ATTENTION", "Are you sure you want to exit the game?", "> Yes", "No"),
                   self.jc2_screen("Unknown")]
        with (patch.object(steam_game.subprocess, "run", side_effect=[
                SimpleNamespace(stdout=json.dumps(screen).encode()) for screen in screens]) as ocr,
              patch.object(steam_game, "just_cause_main_selection", side_effect=range(6)),
              patch.object(steam_game, "just_cause_selection", side_effect=["no", "yes"]),
              patch.object(steam_game.virtual_controller, "BoundController") as pad):
            session.shutdown_game()
        self.assertEqual(ocr.call_count, 10)
        self.assertTrue(all(req.args[0][-1] == "--prefer-en-US" for req in ocr.call_args_list))
        desktop.key.assert_called_once_with(self.source, "ENTER", seconds=.12, activate=False)
        desktop.click.assert_not_called()
        self.assertEqual([c.args[0] for c in pad.return_value.press.call_args_list], ["DOWN"] * 5 + ["A", "UP", "A"])
        pad.return_value.attach.assert_called_once_with()
        pad.return_value.close.assert_called_once_with()
        self.assertEqual(session.observe_region.call_args.args[0], "jc2-confirm-up-result")
        desktop.close.assert_not_called()
        desktop.close_owned_or_terminate.assert_called_once_with(self.source, window=None, timeout=14)

    def test_jc2_menu_requires_all_eight_rows_and_matching_arrow_and_stripe(self):
        from PIL import Image, ImageDraw
        path, size = self.base / "menu.png", (1280, 900)
        box = (90, 0, 1100, 600)
        menu = self.jc2_screen("MAIN MENU", *steam_game.JC2_MAIN_ROWS)
        def detect(screen):
            return steam_game.just_cause_main_selection(path, size, screen, box)
        for selected in range(8):
            frame = Image.new("RGB", size, (20, 31, 36))
            draw = ImageDraw.Draw(frame)
            y = 150 + selected * 40
            draw.rectangle((425, y - 15, 550, y + 15), fill=(22, 138, 147))
            frame.save(path)
            self.assertIsNone(detect(menu))
            draw.polygon([(170, y - 7), (188, y), (170, y + 7)], fill="white")
            frame.save(path)
            self.assertEqual(detect(menu), selected)
        self.assertIsNone(detect(menu | dict(fallback=True)))
        self.assertIsNone(detect(self.jc2_screen("MAIN MENU", *steam_game.JC2_MAIN_ROWS[1:])))
        menu["lines"][6]["text"] = "Load Game"
        self.assertIsNone(detect(menu))

    def test_jc2_moving_menu_highlight_requires_a_cyan_center_and_one_bright_row(self):
        from PIL import Image, ImageDraw

        path, size = self.base / "moving-menu.png", (1280, 900)
        box = (90, 0, 1100, 600)
        menu = self.jc2_screen("MAIN MENU", *steam_game.JC2_MAIN_ROWS)
        frame = Image.new("RGB", size, (20, 31, 36))
        draw = ImageDraw.Draw(frame)

        def detect():
            frame.save(path)
            return steam_game.just_cause_main_selection(path, size, menu, box)

        # The arrow points at New Game. The inner band alone is too dark.
        draw.polygon([(170, 183), (188, 190), (170, 197)], fill="white")
        draw.rectangle((425, 174, 550, 205), fill=(17, 72, 76))
        self.assertIsNone(detect())
        draw.rectangle((425, 202, 550, 205), fill=(18, 145, 152))
        self.assertEqual(detect(), 1)
        # A bright edge alone cannot supply the cyan center.
        draw.rectangle((425, 178, 550, 201), fill=(34, 72, 76))
        self.assertIsNone(detect())
        draw.rectangle((425, 178, 550, 201), fill=(17, 72, 76))
        # A second stripe, even without a pointer, invalidates this frame.
        draw.rectangle((425, 214, 550, 245), fill=(17, 72, 76))
        draw.rectangle((425, 242, 550, 245), fill=(18, 145, 152))
        self.assertIsNone(detect())

    def test_jc2_only_the_oversize_right_hand_logo_can_explain_a_spurious_question(self):
        from PIL import Image
        path, size = self.base / "art.png", (1280, 720)
        frame = Image.new("RGB", size, "black")
        screen = self.jc2_screen("MAIN MENU", *steam_game.JC2_MAIN_ROWS, "Chose i?")
        words = screen["lines"][-1]["words"]
        words[0].update(x=829, y=370, width=282, height=74)
        words[1].update(x=1130, y=356, width=74, height=107)

        def candidate(value):
            return steam_game.just_cause_exit_target(value, size, path=path)[0]

        frame.paste("red", (805, 300, 974, 350))
        frame.paste("white", (830, 360, 1074, 418))
        frame.save(path)
        self.assertIsNone(candidate(screen))
        frame.paste("red", (1085, 360, 1142, 418))
        frame.save(path)
        self.assertEqual(candidate(screen), "menu")
        self.assertIsNone(steam_game.just_cause_exit_target(screen, size)[0])
        for label in ("Yes", "ATTENTION", "Delete?", "Are you sure?"):
            extra = self.jc2_screen(label)
            self.assertIsNone(candidate(screen | dict(text=screen["text"] + " " + label,
                                                      lines=screen["lines"] + extra["lines"])))
        words[1].update(height=18)
        self.assertIsNone(candidate(screen))
        words[1].update(height=107, x=245)
        self.assertIsNone(candidate(screen))

    def test_jc2_lost_menu_records_full_screen_rejection_and_never_confirms(self):
        session = self.jc2_session()
        menu = self.jc2_screen("MAIN MENU", *steam_game.JC2_MAIN_ROWS)
        session.read_client_ocr = Mock(side_effect=[menu, self.jc2_screen("MAIN MENU", "Exit?")])
        session.just_cause_region = Mock(return_value=(menu, (0, 0, 480, 720)))
        with (patch.object(steam_game, "just_cause_main_selection", return_value=0),
              patch.object(steam_game.virtual_controller, "BoundController") as pad):
            self.assertFalse(session.just_cause_exit())
        pad.return_value.press.assert_called_once_with("DOWN")
        last = session.event.call_args
        self.assertEqual(last.args, ("jc2_main_rejected",))
        self.assertEqual(last.kwargs["expected"], 1)
        self.assertEqual(last.kwargs["reason"], "full_screen_not_menu")
        self.assertIn("Exit?", last.kwargs["text"])

    def test_jc2_benchmark_requires_every_step_without_sending_gameplay_keys(self):
        session = self.jc2_session()
        session.cfg.update(steam_scene="benchmark")
        session.status.clear()
        menu = self.jc2_screen("MAIN MENU", *steam_game.JC2_MAIN_ROWS)
        options = self.jc2_screen("BENCHMARK", "Desert Sunrise", "The Dark Tower", "Concrete Jungle")
        session.read_client_ocr = Mock(side_effect=[menu] * 5 + [options])
        session.just_cause_region = Mock(return_value=(menu, (0, 0, 480, 720)))
        with (ExitStack() as scope, patch.object(steam_game, "just_cause_main_selection", side_effect=range(5)),
              patch.object(steam_game.virtual_controller, "BoundController") as pad):
            self.assertTrue(session.just_cause_menu(scope, after_close=False, benchmark=True))
        self.assertEqual([c.args[0] for c in pad.return_value.press.call_args_list], ["DOWN"] * 4 + ["A"])
        self.assertEqual(session.observe_region.call_args.args[0], "jc2-benchmark-options")
        self.assertFalse(steam_game.just_cause_benchmark_options(menu))
        session.status["capture_hold"] = "waiting"
        with ExitStack() as scope, self.assertRaisesRegex(RuntimeError, "identity"):
            session.just_cause_menu(scope, after_close=False, benchmark=True)
        desktop.key.assert_not_called()
        desktop.click.assert_not_called()

    def test_jc2_idle_artwork_is_independent_of_the_ticker_and_never_authorizes_start(self):
        from PIL import Image
        size = (1280, 720)
        path = self.out / "title.png"
        image = Image.new("RGB", size, "white")
        image.paste("red", (220, 160, 670, 241))
        image.paste("black", (116, 591, 246, 605))
        image.paste("green", (748, 578, 766, 587))
        image.paste("black", (0, 660, 1280, 720))
        for i in range(7):
            x = 613 + i * 9
            image.paste("white", (x, 705 if i % 2 else 695, x + 4, 708))
        image.save(path)
        for ticker in ("", "Welcome", "Welcome to Just Cau", "Welcome to Just Cause", "Welcome to Just Cause 20"):
            intro = self.jc2_screen("START", "SQUARE ENIX", "1.0.0.2", ticker)
            self.assertTrue(steam_game.just_cause_idle_title(path, size, intro))
            self.assertFalse(steam_game.just_cause_title(intro))
        for bad in (intro | dict(fallback=True), intro | dict(language="fr-FR"),
                    intro | dict(text=intro["text"] + " Exit to Windows")):
            self.assertFalse(steam_game.just_cause_idle_title(path, size, bad))
        for area in ((0, 660, 1280, 720), (740, 575, 770, 590), (95, 580, 252, 610), (200, 150, 685, 260)):
            missing = image.copy()
            missing.paste("white", area)
            missing.save(path)
            self.assertFalse(steam_game.just_cause_idle_title(path, size, intro))

    def test_jc2_static_title_requires_both_full_logo_words_on_the_same_frame(self):
        session = self.jc2_session()
        path, size = self.out / "sr-title.png", (3840, 2160)
        ticker = self.jc2_screen("Welcome to Just Cause")
        for i, word in enumerate(ticker["lines"][0]["words"]):
            word.update(x=800 + i * 140, y=19, width=120, height=40)
        top, bottom = self.jc2_screen("JUST"), self.jc2_screen("CAUSE2")
        top["lines"][0]["words"][0].update(x=68, y=75, width=885, height=258)
        bottom["lines"][0]["words"][0].update(x=40, y=18, width=1860, height=355)
        regions = {"ticker": (ticker, (0, 1914, 3840, 1998)),
                   "title-top": (top, (730, 410, 2031, 858)),
                   "title-bottom": (bottom, (1056, 838, 2968, 1216))}

        def read(source, client, name):
            self.assertEqual((source, client), (path, size))
            return regions[name]

        session.just_cause_region = Mock(side_effect=read)
        self.assertFalse(session.just_cause_ticker(path, size))
        self.assertTrue(session.just_cause_title_logo(path, size))
        for bad in (self.jc2_screen("CAUSE"), self.jc2_screen("CAUSE20"), bottom | dict(fallback=True),
                    bottom | dict(lines=bottom["lines"] * 2), bottom | dict(language="fr-FR")):
            regions["title-bottom"] = bad, regions["title-bottom"][1]
            self.assertFalse(session.just_cause_title_logo(path, size))
        regions["title-bottom"] = bottom, regions["title-bottom"][1]
        top["lines"][0]["words"][0]["width"] = 120
        self.assertFalse(session.just_cause_title_logo(path, size))

    def test_jc2_title_logo_color_masks_preserve_both_words_and_reject_the_wrong_client(self):
        from PIL import Image
        session = self.jc2_session()
        path, size = self.out / "logo.png", (1280, 720)
        image = Image.new("RGB", size, "black")
        image.paste("red", (300, 180, 400, 210))
        image.paste("white", (450, 320, 550, 360))
        image.paste("red", (880, 320, 940, 360))
        image.save(path)
        session.read_client_ocr = Mock(return_value=self.jc2_screen("unknown"))
        for name, expected, scale, margin in (("title-top", 3000, .75, 4), ("title-bottom", 6400, 1, 5)):
            _, box = session.just_cause_region(path, size, name)
            with Image.open(session.read_client_ocr.call_args.args[0]) as isolated:
                ink = sum(value * n for value, n in enumerate(isolated.histogram())) / 255
                self.assertAlmostEqual(ink, expected * scale ** 2, delta=expected * .02)
                self.assertEqual(isolated.size, tuple(round((box[i + 2] - box[i]) * scale) + 2 * margin
                                                      for i in (0, 1)))
        with self.assertRaisesRegex(RuntimeError, "client size"):
            session.just_cause_region(path, (1920, 1080), "title-bottom")

    def test_jc2_broken_full_ocr_requires_exact_isolated_ticker_and_same_frame_start(self):
        session = self.jc2_session()
        session.cfg.update(steam_scene="benchmark")
        session.status.clear()
        broken = self.jc2_screen("SQUARE ENIX", "Welco e to Just Cause 2, check here for updates!")
        ticker = self.jc2_screen("Welcome to Just Cause 2, check here for updates!")
        box = (0, 1914, 3840, 1998)
        for i, word in enumerate(ticker["lines"][0]["words"]):
            word.update(x=1200 + i * 130, width=110, height=40, y=19)
        session.just_cause_region = Mock(return_value=(ticker, box))
        session.read_client_ocr = Mock(side_effect=[broken, self.jc2_screen("New Game")])
        session.just_cause_title_word = Mock(return_value=True)
        with (ExitStack() as scope, patch.object(steam_game, "just_cause_idle_title", return_value=True),
              patch.object(steam_game.virtual_controller, "BoundController") as pad):
            self.assertFalse(session.just_cause_menu(scope, after_close=False, benchmark=True))
        pad.return_value.press.assert_called_once_with("START")
        path, size, anchor = session.just_cause_region.call_args.args
        self.assertEqual(anchor, "ticker")
        session.just_cause_title_word.assert_called_once_with(path, size)
        for bad in (self.jc2_screen("Welcome to Just Cause"), ticker | dict(fallback=True),
                    ticker | dict(lines=ticker["lines"] * 2)):
            session.just_cause_region.return_value = bad, box
            self.assertFalse(session.just_cause_ticker(path, size))
        session.just_cause_region.return_value = ticker, box
        ticker["lines"][0]["words"][0]["x"] = 2800
        self.assertFalse(session.just_cause_ticker(path, size))
        for text in ("ATTENTION", "Load", "Welcome to Just Cause 20", "Yes No"):
            self.assertFalse(steam_game.just_cause_title(self.jc2_screen("Square Enix", text),
                                                         read_ticker=lambda: True))

    def test_jc2_repeated_idle_frames_can_only_request_bounded_passive_benchmark_rechecks(self):
        session = self.jc2_session()
        session.just_cause_ticker = Mock(return_value=False)
        session.just_cause_title_logo = Mock(return_value=False)
        session.cfg.update(steam_scene="benchmark")
        session.status.clear()
        session.read_client_ocr = Mock(return_value=self.jc2_screen("SQUARE ENIX", "START", "Welcome to Just Cau"))
        session.just_cause_prompt_phase = Mock(return_value=True)
        with (ExitStack() as scope, patch.object(steam_game, "just_cause_idle_title", return_value=True),
              patch.object(steam_game.virtual_controller, "BoundController") as pad):
            self.assertFalse(session.just_cause_menu(scope, after_close=False, benchmark=True))
        self.assertEqual([c.args[0] for c in session.observe_region.call_args_list],
                         ["jc2-benchmark-screen", "jc2-benchmark-startup-recheck", "jc2-benchmark-title-recheck"])
        self.assertEqual(session.just_cause_prompt_phase.call_count, 2)
        pad.assert_not_called()
        session.status.update(capture_hold="completed_by_signal")
        self.assertFalse(session.just_cause_exit())
        self.assertEqual(session.observe_region.call_count, 4)
        desktop.key.assert_not_called()
        desktop.click.assert_not_called()

    def test_jc2_static_logo_can_identify_the_benchmark_title_without_a_ticker(self):
        session = self.jc2_session()
        session.cfg.update(steam_scene="benchmark")
        session.status.clear()
        session.just_cause_ticker = Mock(return_value=False)
        session.just_cause_title_logo = Mock(return_value=True)
        session.just_cause_title_word = Mock(return_value=True)
        session.read_client_ocr = Mock(side_effect=[self.jc2_screen("LONDON STUDIOS", "1.0.0.2"),
                                                     self.jc2_screen("New Game")])
        with (ExitStack() as scope, patch.object(steam_game, "just_cause_idle_title", return_value=True),
              patch.object(steam_game.virtual_controller, "BoundController") as pad):
            self.assertFalse(session.just_cause_menu(scope, after_close=False, benchmark=True))
        path = self.out / runner.output_lifecycle.CAPTURE_REVIEW / "jc2-benchmark-screen.png"
        session.just_cause_title_logo.assert_called_once_with(path, (3840, 2160))
        self.assertEqual([(c.args[0], c.kwargs.get("publisher", False))
                          for c in session.just_cause_title_word.call_args_list], [(path, True), (path, False)])
        pad.return_value.press.assert_called_once_with("START")
        desktop.key.assert_not_called()
        desktop.click.assert_not_called()

    def test_jc2_benchmark_rechecks_the_whole_title_after_the_credits(self):
        session = self.jc2_session()
        session.just_cause_ticker = Mock(return_value=False)
        session.just_cause_title_logo = Mock(return_value=False)
        session.cfg.update(steam_scene="benchmark")
        session.status.clear()
        title = self.jc2_screen("SQUARE ENIX", "Welcome to Just Cause 2")
        session.read_client_ocr = Mock(side_effect=[self.jc2_screen("SQUARE ENIX", "1.0.0.2"), title, title,
                                                   self.jc2_screen("New Game")])
        session.just_cause_prompt_phase = Mock(return_value=True)
        session.just_cause_title_word = Mock(side_effect=[False, True])
        with (ExitStack() as scope, patch.object(steam_game, "just_cause_idle_title", return_value=True),
              patch.object(steam_game.virtual_controller, "BoundController") as pad):
            self.assertFalse(session.just_cause_menu(scope, after_close=False, benchmark=True))
        self.assertEqual([c.args[0].stem for c in session.just_cause_title_word.call_args_list],
                         ["jc2-benchmark-startup-recheck", "jc2-benchmark-title-recheck"])
        pad.return_value.press.assert_called_once_with("START")
        desktop.key.assert_not_called()
        desktop.click.assert_not_called()

    def test_jc2_pulse_only_schedules_new_full_title_frames_before_a_single_start(self):
        from PIL import Image
        session = self.jc2_session()
        session.cfg.update(steam_scene="benchmark")
        session.status.clear()
        full = session.observe_region.side_effect
        title = self.jc2_screen("SQUARE ENIX", "Welcome to Just Cause 2")
        session.read_client_ocr = Mock(side_effect=[title, title, title, self.jc2_screen("New Game")])
        session.just_cause_title_word = Mock(side_effect=[False, False, True])
        clock = Mock(return_value=100.)

        def advance(seconds):
            clock.return_value += seconds

        def capture(label, *, roi):
            if "phase-" not in label:
                advance(1.47 if label.endswith("screen") else 1.63)
                return full(label, roi=roi)
            x, y, width, height = roi
            self.assertEqual(roi, (1801, 1361, 169, 65))
            path = self.out / runner.output_lifecycle.CAPTURE_REVIEW / (label + ".png")
            word = Image.new("L", (width, height), 50)
            # The first bright observation is fading. The second follows
            # a dim sample and may schedule a new independent full frame.
            if label.endswith(("-0", "-2")):
                for left in range(0, width, 18):
                    word.paste(230, (left, 8, left + 9, height - 8))
            word.save(path)
            receipt = dict(x=x, y=y, width=width, height=height, client_width=3840, client_height=2160,
                           sha256=runner.sha(path))
            runner.dump(path.with_suffix(".json"), receipt)
            advance(.16 if label.endswith("-0") else .20)
            return receipt

        session.observe_region.side_effect = capture
        with (ExitStack() as scope, patch.object(steam_game.time, "monotonic", clock),
              patch.object(steam_game.time, "sleep", side_effect=advance),
              patch.object(steam_game.virtual_controller, "BoundController") as pad):
            self.assertFalse(session.just_cause_menu(scope, after_close=False, benchmark=True))
        self.assertEqual([c.args[0].stem for c in session.read_client_ocr.call_args_list],
                         ["jc2-benchmark-screen", "jc2-benchmark-title-recheck",
                          "jc2-benchmark-title-recheck-2", "jc2-benchmark-next"])
        phases = [c.kwargs for c in session.event.call_args_list if c.args[0] == "jc2_title_phase"]
        self.assertEqual([round(p["elapsed"], 2) for p in phases], [0., .23, .49, 0., .27, .56])
        self.assertEqual([p["rising"] for p in phases], [False, False, True] * 2)
        pad.return_value.press.assert_called_once_with("START")
        desktop.key.assert_not_called()
        desktop.click.assert_not_called()

    def test_jc2_stale_bright_edge_does_not_schedule_an_immediate_capture(self):
        from PIL import Image
        session = self.jc2_session()
        clock = Mock(return_value=20.)
        path = self.out / "phase.png"

        def advance(seconds):
            clock.return_value += seconds

        def capture(label, roi):
            image = Image.new("L", roi[2:], 50)
            if not label.endswith("-0"):
                for left in range(0, image.width, 18):
                    image.paste(230, (left, 8, left + 9, image.height - 8))
            image.save(path)
            advance(.55 if label.endswith("-1") else .18)
            return path, (3840, 2160), Mock()

        with (patch.object(steam_game.time, "monotonic", clock),
              patch.object(steam_game.time, "sleep", side_effect=advance)):
            self.assertFalse(session.just_cause_prompt_phase(capture, (3840, 2160), 0))
        samples = [round(c.kwargs["elapsed"], 2) for c in session.event.call_args_list]
        self.assertEqual(samples, [0., .23, .78, .98, 1.27, 1.54])
        self.assertLessEqual(clock.return_value, 21.8)
        desktop.key.assert_not_called()
        desktop.click.assert_not_called()

    def test_jc2_dark_pulse_is_bounded_and_cannot_authorize_input(self):
        session = self.jc2_session()
        session.read_client_ocr = Mock(return_value=self.jc2_screen("SQUARE ENIX", "Welcome to Just Cause 2"))
        session.just_cause_title_word = Mock(return_value=False)
        session.just_cause_prompt_phase = Mock(return_value=False)
        with patch.object(steam_game.virtual_controller, "BoundController") as pad:
            self.assertFalse(session.just_cause_exit())
        self.assertEqual(session.observe_region.call_count, 2)
        self.assertEqual(session.just_cause_prompt_phase.call_count, 2)
        pad.assert_not_called()

    def test_jc2_benchmark_scene_requires_all_rows_and_a_single_highlight(self):
        from PIL import Image, ImageDraw
        path, size = self.base / "options.png", (1280, 900)
        box = (90, 0, 1100, 600)
        options = self.jc2_screen("BENCHMARK", *steam_game.JC2_BENCHMARK_ROWS)
        screen = self.jc2_screen("BENCHMARK The Dax Desert Sunrise Concrete Jungle Select B Back")
        read = Mock(return_value=(options, box))
        def select():
            return steam_game.just_cause_benchmark_selection(path, size, screen, read)
        frame = Image.new("RGB", size, (20, 31, 36))
        draw = ImageDraw.Draw(frame)
        for index in (0, 1):
            y = 150 + index * 40
            draw.rectangle((425, y - 15, 550, y + 15), fill=(22, 138, 147))
            frame.save(path)
            self.assertIsNone(select())
            draw.polygon([(170, y - 7), (188, y), (170, y + 7)], fill="white")
            frame.save(path)
            if not index:
                self.assertEqual(select(), "the dark tower")
                partial = self.jc2_screen("TJI[J BENCHMARK Concrete Jungle Selecte B Back")

                def footer(action):
                    value = self.jc2_screen(action)
                    value["lines"][0]["words"][0].update(x=4, y=10)
                    return value, (190, 230, 245, 270)

                for reason, first, second, expected in (
                        ("two cropped labels", "Select", "Back", "the dark tower"),
                        ("truncated", "Selec", "Back", None),
                        ("wrong order", "Back", "Select", None),
                        ("missing", "Select", "Load", None)):
                    with self.subTest(reason=reason):
                        lookup = Mock(side_effect=[(options, box), footer(first), footer(second)])
                        self.assertEqual(steam_game.just_cause_benchmark_selection(path, size, partial, lookup),
                                         expected)
                        if expected:
                            self.assertEqual([c.args[-1] for c in lookup.call_args_list],
                                             ["benchmark", "benchmark-select", "benchmark-back"])
                missing = self.jc2_screen(screen["text"].replace("Back", ""))
                self.assertIsNone(steam_game.just_cause_benchmark_selection(path, size, missing, read))
                moved_title = self.jc2_screen("BENCHMARK", *steam_game.JC2_BENCHMARK_ROWS)
                moved_title["lines"][0]["words"][0]["y"] += 30
                moved_word = self.jc2_screen("BENCHMARK", *steam_game.JC2_BENCHMARK_ROWS)
                moved_word["lines"][2]["words"][1]["y"] += 40
                for invalid in (options | dict(fallback=True), self.jc2_screen("BENCHMARK", "The Dax",
                                "Desert Sunrise", "Concrete Jungle"), self.jc2_screen("BENCHMARK",
                                "Desert Sunrise", "The Dark Tower", "Concrete Jungle"), moved_title, moved_word):
                    self.assertIsNone(steam_game.just_cause_benchmark_selection(path, size, screen,
                                                                              Mock(return_value=(invalid, box))))
            else:
                self.assertIsNone(select())
        for invalid in (screen["text"] + " New Game", screen["text"] + "?", screen["text"] + " Main Menu"):
            read.reset_mock()
            self.assertIsNone(steam_game.just_cause_benchmark_selection(path, size, self.jc2_screen(invalid), read))
            read.assert_not_called()

    def test_jc2_complete_benchmark_starts_once_and_never_captures_on_unverified_frames(self):
        session = self.jc2_session()
        session.cfg.update(steam_scene="benchmark", jc2_benchmark=dict(scene="the dark tower"))
        session.status.clear()
        menu = self.jc2_screen("MAIN MENU", *steam_game.JC2_MAIN_ROWS)
        options = self.jc2_screen("TJI[J BENCHMARK Concrete Jungle Selecte B Back")
        session.read_client_ocr = Mock(side_effect=[menu, options, self.jc2_screen("Loading"),
                                                    self.jc2_screen("120 FPS"), self.jc2_screen(""),
                                                    self.jc2_screen("Benchmark Complete Average framerate")])
        session.just_cause_region = Mock(return_value=(menu, (0, 0, 480, 720)))
        session.capture_hold = Mock()
        with (ExitStack() as scope, patch.object(steam_game, "just_cause_main_selection", return_value=4),
              patch.object(steam_game, "just_cause_benchmark_selection", return_value="the dark tower"),
              patch.object(steam_game.virtual_controller, "BoundController") as pad):
            with self.assertRaisesRegex(RuntimeError, "scene not verified"):
                session.just_cause_menu(scope, after_close=False, benchmark=True)
        self.assertEqual([c.args[0] for c in pad.return_value.press.call_args_list], ["A", "A"])
        self.assertEqual(session.status["jc2_benchmark_start"], "button_readback")
        self.assertEqual(session.status["functionality"], "jc2_benchmark_transition_unverified")
        self.assertEqual([c.kwargs["stage"] for c in session.event.call_args_list
                          if c.args[0] == "jc2_benchmark_probe"],
                         ["loading", "unverified", "unverified", "result_without_verified_capture"])
        session.capture_hold.assert_not_called()
        self.assertFalse((self.out / "capture-ready.json").exists())
        desktop.key.assert_not_called()
        desktop.click.assert_not_called()

    @staticmethod
    def jc2_hud(seconds):
        def row(name, value, y, x):
            return dict(text=name + " " + value, words=[
                dict(text=name, x=67, y=y, width=x - 88, height=35),
                dict(text=value, x=x, y=y + 1, width=128, height=36)])
        lines = [row("FPS", "120.70", 1993, 168), row("Time", seconds, 2049, 197)]
        return dict(text=" ".join(line["text"] for line in lines), language="en-US", fallback=False, lines=lines)

    def test_jc2_benchmark_isolates_a_top_driver_overlay_without_accepting_other_prompts(self):
        for text, y, valid in (("FPS 120 CPU 37", 26, True), ("120 GPU 68", 26, True),
                               ("FPS 120 CPU 37", 207, False), ("FPS 120", 26, False),
                               ("GPU 120 Exit", 26, False), ("GPU 120 Settings", 26, False)):
            scene = self.jc2_hud("4.88")
            row = self.jc2_screen(text)["lines"][0]
            for word in row["words"]:
                word.update(y=y, height=24)
            scene["lines"].append(row)
            scene["text"] += " " + text
            self.assertEqual(bool(steam_game.just_cause_separate_counters(scene, (3840, 2160))), valid, text)

    def test_jc2_benchmark_entry_requires_matching_same_image_counters_away_from_signs(self):
        session = self.jc2_session()
        clock = Mock(return_value=100.)
        size, box = (3840, 2160), (38, 1970, 430, 2104)
        scene = self.jc2_hud("4.88")
        noise = dict(text="4", words=[dict(text="4", x=2571, y=171, width=17, height=19)])
        scene["lines"].insert(0, noise)
        scene["text"] = "4 " + scene["text"]
        cropped = self.jc2_hud("4.88")
        for row in cropped["lines"]:
            for word in row["words"]:
                word["x"] -= box[0]
                word["y"] -= box[1]

        def wait(window, seconds):
            clock.return_value += seconds
            return False

        def observe(label):
            frame = {"scene-8s": self.jc2_hud("1.88"), "scene-11s": scene}.get(label, self.jc2_screen("Loading"))
            return Path(label + ".png"), size, frame, Mock()

        session.just_cause_region = Mock(return_value=(cropped, box))
        with (patch.object(steam_game.time, "monotonic", clock), patch.object(desktop, "wait_exit", side_effect=wait)):
            session.just_cause_benchmark_probe(observe)
            self.assertEqual([s["seconds"] for s in session.status["jc2_benchmark_hud"]], [1.88, 4.88])
            session.just_cause_region.assert_called_once_with(Path("scene-11s.png"), size, "hud")
            session.status.clear()
            cropped["lines"][1]["words"][1]["text"] = "4.87"
            cropped["lines"][1]["text"] = "Time 4.87"
            cropped["text"] = "FPS 120.70 Time 4.87"
            with self.assertRaisesRegex(RuntimeError, "scene not verified"):
                session.just_cause_benchmark_probe(observe)
        scene = self.jc2_hud("16.87")
        scene["lines"].append(noise)
        for token, x, valid in (("CHUSE", 3225, True), ("CHUSE", 5, False), ("Exit", 3225, False),
                                ("Benchmark", 3225, False), ("FPS", 3225, False)):
            noise["text"] = token
            noise["words"][0].update(text=token, x=x, y=1988, width=458, height=110)
            scene["text"] = "FPS 120.70 Time 16.87 " + token
            self.assertEqual(bool(steam_game.just_cause_separate_counters(scene, size)), valid)
        desktop.key.assert_not_called()
        desktop.click.assert_not_called()

    def test_jc2_requires_real_lower_left_counters_and_a_distinct_score(self):
        def hud(frame):
            return steam_game.just_cause_benchmark_hud(frame, (3840, 2160))
        frame = self.jc2_hud("1.79")
        self.assertEqual(hud(frame), dict(fps=120.70, seconds=1.79))
        self.assertIsNone(steam_game.just_cause_benchmark_score(frame, (3840, 2160), (0, 0, 3840, 2160), {}, 0, 120))
        for bad in (dict(fallback=True), dict(language="de-DE"), dict(text="FPS 120.70 Time 1.79 Load Game"),
                    dict(lines=frame["lines"] * 2)):
            self.assertIsNone(hud(frame | bad))
        for bad in ("00.00", "1.7g", "1.0.1", "2", "-1.79"):
            self.assertIsNone(hud(self.jc2_hud(bad)))
        frame["lines"][0]["words"][0]["y"] = 28
        self.assertIsNone(hud(frame))
        for bad in ("Benchmark Complete", "Average framerate 120.1", "Benchmark Complete Average framerate 1.7g",
                    "Benchmark Complete Average framerate 119.9 Yes No"):
            self.assertIsNone(steam_game.just_cause_benchmark_score(self.jc2_screen(bad), (3840, 2160),
                                                                   (0, 0, 3840, 2160), {}, 0, 120))

    @staticmethod
    def jc2_result_panel(seconds="120.01", resolution="3840x2160", prompt="Press ESCAPE to exit"):
        box = (745, 41, 1786, 2128)
        lines = []
        # Windows OCR emits the left column and prompt before the value column.
        for label, x, y in (("Benchmark Complete", 765, 74), ("Time", 779, 176), ("Average framerate", 779, 243),
                            ("DISPLAY SETTINGS", 765, 341), ("Screen Resolution", 779, 662), (prompt, 765, 2066),
                            (seconds, 1494, 176), ("119.99", 1494, 243), (resolution, 1489, 662)):
            words = []
            for word in label.split():
                width = len(word) * 23
                words.append(dict(text=word, x=x - box[0], y=y - box[1], width=width, height=37))
                x += width + 15
            lines.append(dict(text=label, words=words))
        return dict(text=" ".join(line["text"] for line in lines), language="en-US", fallback=False, lines=lines), box

    def test_jc2_score_binds_geometry_clock_dimensions_and_exit_prompt(self):
        def score(panel, request=None):
            return steam_game.just_cause_benchmark_score(panel[0], (3840, 2160), panel[1],
                                                          request or {}, 113.76, 13.25)
        self.assertEqual(score(self.jc2_result_panel()), dict(game_seconds=120.01, game_average_fps=119.99,
                                                            width=3840, height=2160, escape_prompt=True,
                                                            client_width=3840, client_height=2160,
                                                            resolution_matches_client=True, game_fullscreen=None,
                                                            launch_resolution_matched=None))
        scaled = score(self.jc2_result_panel(resolution="1920x1080"), dict(width=1920, height=1080))
        self.assertEqual((scaled["width"], scaled["height"]), (1920, 1080))
        self.assertEqual((scaled["client_width"], scaled["client_height"]), (3840, 2160))
        self.assertFalse(scaled["resolution_matches_client"])
        self.assertTrue(scaled["launch_resolution_matched"])
        self.assertFalse(score(self.jc2_result_panel(prompt="Press ENTER to exit"))["escape_prompt"])
        misplaced = self.jc2_result_panel()
        misplaced[0]["lines"][5]["words"][1]["y"] -= 60
        self.assertFalse(score(misplaced)["escape_prompt"])
        ignored = score(self.jc2_result_panel(), dict(width=1920, height=1080))
        self.assertFalse(ignored["launch_resolution_matched"])
        self.assertEqual((ignored["width"], ignored["height"]), (3840, 2160))
        self.assertTrue(ignored["resolution_matches_client"])
        self.assertTrue(ignored["escape_prompt"])
        for index in (0, 1, 2, 3, 4, 6, 7, 8):
            panel = self.jc2_result_panel()
            panel[0]["lines"][index]["words"][0]["y"] += 48
            self.assertIsNone(score(panel))
        for bad in (dict(seconds="12.01"), dict(seconds="190.99"), dict(resolution="1920x1200"),
                    dict(resolution="192Ox1080")):
            self.assertIsNone(score(self.jc2_result_panel(**bad)))

    def test_jc2_score_only_joins_adjacent_resolution_tokens_on_the_same_value_line(self):
        def score(panel):
            screen, box = panel
            return steam_game.just_cause_benchmark_score(
                screen, (3840, 2160), box, dict(width=1920, height=1080), 115.12, 13.5)

        for value in ("1920x 1080", "1920 x1080", "1920 × 1080"):
            result = score(self.jc2_result_panel(resolution=value))
            self.assertEqual((result["width"], result["height"]), (1920, 1080))
            self.assertTrue(result["launch_resolution_matched"])
            self.assertFalse(result["resolution_matches_client"])
            self.assertTrue(result["escape_prompt"])
        for value in ("1920 1080", "19 20x1080", "1920x 10 80", "1920x 1O80", "1920x 1080 ?"):
            self.assertIsNone(score(self.jc2_result_panel(resolution=value)))
        for change in (dict(x=930), dict(x=810), dict(y=635), dict(height=10)):
            panel = self.jc2_result_panel(resolution="1920x 1080")
            panel[0]["lines"][-1]["words"][-1].update(change)
            self.assertIsNone(score(panel))
        panel = self.jc2_result_panel(resolution="1920x 1080")
        lines = panel[0]["lines"]
        parts = lines.pop()["words"]
        lines.extend(dict(text=w["text"], words=[w]) for w in parts)
        self.assertIsNone(score(panel))

    def test_jc2_stretched_result_needs_aligned_settings_and_retains_game_dimensions(self):
        size = (3840, 2160)
        frame = self.jc2_screen("Time", "Average framerate", "Screen Resolution")
        for row, y in zip(frame["lines"], [175, 243, 662]):
            row["words"][0].update(x=398, y=y, height=37)
        self.assertTrue(steam_game.just_cause_stretched_score(frame, size))
        frame["lines"][1]["words"][0]["x"] = 779
        self.assertFalse(steam_game.just_cause_stretched_score(frame, size))

        panel, _ = self.jc2_result_panel(resolution="1024x768")
        # Same client frame, two horizontally normalized OCR inputs.
        display = self.jc2_screen("Full Screen", "Screen Resolution", "Off", "1024x768")
        for row, (x, y) in zip(display["lines"], [(34, 40), (34, 122), (742, 40), (750, 122)]):
            for word in row["words"]:
                word.update(x=x, y=y, width=len(word["text"]) * 23, height=37)
                x += word["width"] + 15

        def read(values):
            return steam_game.just_cause_benchmark_score(
                panel, size, (353, 41, 1741, 2128), dict(width=3840, height=2160), 113.76, 13.25,
                settings=(values, (353, 540, 1741, 741)))

        # Missing value in the whole panel may only come from the same aligned rows.
        panel["lines"].pop()
        panel["text"] = " ".join(line["text"] for line in panel["lines"])
        self.assertEqual(read(display), dict(game_seconds=120.01, game_average_fps=119.99,
                                             width=1024, height=768, escape_prompt=True,
                                             client_width=3840, client_height=2160,
                                             resolution_matches_client=False, game_fullscreen=False,
                                             launch_resolution_matched=False))
        self.assertIsNone(read(display | dict(fallback=True)))
        display["lines"][3]["words"][0]["y"] -= 45
        self.assertIsNone(read(display))
        display["lines"][3]["words"][0]["y"] += 45
        panel, _ = self.jc2_result_panel(resolution="1280x960")
        self.assertIsNone(read(display))

    def test_jc2_result_escape_requires_a_current_prompt_after_writing_score(self):
        session = self.jc2_session()
        session.cfg.update(jc2_benchmark=dict(scene="the dark tower"))
        session.status.update(jc2_benchmark_hud=[dict(seconds=113.76, elapsed=119.70)],
                              jc2_benchmark_start="button_readback")
        path = self.out / "score.png"
        path.write_bytes(b"image")
        runner.dump(path.with_suffix(".json"), dict(sha256=runner.sha(path)))
        screen = self.jc2_screen("Benchmark Com", "Average framerate", "Screen Resolution", "Iete")
        fresh = Mock()
        observe = Mock(return_value=(path, (3840, 2160), screen, fresh))
        session.just_cause_region = Mock(return_value=self.jc2_result_panel(prompt="Press ENTER to exit"))
        session.just_cause_benchmark_result(observe, steam_game.time.monotonic() - 133)
        self.assertFalse(json.loads((self.out / "jc2-result.json").read_text())["escape_prompt"])
        session.just_cause_region.return_value = self.jc2_result_panel()
        fresh.side_effect = [None, None, None, RuntimeError("foreground changed")]
        with self.assertRaisesRegex(RuntimeError, "foreground changed"):
            session.just_cause_benchmark_result(observe, steam_game.time.monotonic() - 133)
        self.assertNotIn("jc2_result_escape", session.status)
        desktop.key.assert_not_called()

    def test_jc2_benchmark_captures_once_and_only_uses_verified_escape_on_result(self):
        session = self.jc2_session()
        session.cfg.update(steam_scene="benchmark", jc2_benchmark=dict(scene="the dark tower"),
                           display_request=dict(mode="fullscreen", width=1920, height=1080))
        session.status.clear()
        menu = self.jc2_screen("MAIN MENU", *steam_game.JC2_MAIN_ROWS)
        options = self.jc2_screen("BENCHMARK", *steam_game.JC2_BENCHMARK_ROWS, "A Select B Back")
        session.read_client_ocr = Mock(side_effect=[menu, options, self.jc2_screen("EXTRACTIONS"),
                                                    self.jc2_hud("1.79"), self.jc2_hud("1.79"),
                                                    self.jc2_hud("8.75"), self.jc2_hud("16.79"),
                                                    self.jc2_hud("23.79"), self.jc2_screen(""),
                                                    self.jc2_screen("Benchmark Com", "Average framerate", "Iete")])
        session.just_cause_region = Mock(side_effect=lambda p, s, n: self.jc2_result_panel(seconds="25.01")
                                         if n == "score" else (menu, (0, 0, 480, 720)))
        clock = Mock(return_value=100)

        def wait(window, seconds):
            clock.return_value += seconds
            return False

        def completed():
            self.assertEqual(session.read_client_ocr.call_count, 7)
            self.assertEqual(session.status["functionality"], "jc2_benchmark_running")
            clock.return_value += 7
            runner.dump(self.out / "capture-ready.json", dict(pid=self.source["pid"]))
            session.status["capture_hold"] = "completed_by_signal"

        session.capture_hold = Mock(side_effect=completed)
        with (ExitStack() as scope, patch.object(steam_game, "just_cause_main_selection", return_value=4),
              patch.object(steam_game, "just_cause_benchmark_selection", return_value="the dark tower"),
              patch.object(steam_game.time, "monotonic", clock), patch.object(desktop, "wait_exit", side_effect=wait),
              patch.object(steam_game.virtual_controller, "BoundController") as pad):
            self.assertTrue(session.just_cause_menu(scope, after_close=False, benchmark=True))
        self.assertEqual([c.args[0] for c in pad.return_value.press.call_args_list], ["A", "A"])
        session.capture_hold.assert_called_once()
        self.assertEqual(session.status["functionality"], "engine_benchmark_results_observed")
        score = json.loads((self.out / "jc2-result.json").read_text())
        self.assertEqual([row["seconds"] for row in score["active"]], [8.75, 16.79])
        self.assertEqual(score["game_average_fps"], 119.99)
        self.assertEqual(score["game_seconds"], 25.01)
        self.assertEqual(score["display_request"], session.cfg["display_request"])
        self.assertFalse(score["launch_resolution_matched"])
        self.assertFalse(session.status["jc2_launch_resolution_matched"])
        self.assertEqual((score["width"], score["height"]), (3840, 2160))
        self.assertEqual(score["receipt_sha256"], runner.sha(self.out / runner.output_lifecycle.CAPTURE_REVIEW
                                                            / Path(score["image"]).with_suffix(".json")))
        desktop.key.assert_called_once_with(session.window, "ESC", seconds=.12, activate=False)
        desktop.click.assert_not_called()

    def jc2_return_intro(self):
        session = self.jc2_session()
        session.cfg.update(steam_scene="benchmark", jc2_benchmark=dict(scene="the dark tower"))
        session.status.update(jc2_benchmark_start="button_readback", jc2_result_escape="sent",
                              functionality="engine_benchmark_results_observed")
        session.jc2_result_escape_at = steam_game.time.monotonic() - 4
        return session

    def test_jc2_completed_benchmark_intro_waits_then_requires_verified_title_and_exit(self):
        session = self.jc2_return_intro()
        title = self.jc2_screen("SQUARE ENIX", "LONDON STUDIOS", "1.0.0.2")
        session.just_cause_ticker = Mock(return_value=False)
        session.just_cause_title_logo = Mock(return_value=True)
        menu = self.jc2_screen("MAIN MENU", *steam_game.JC2_MAIN_ROWS)
        confirm = self.jc2_screen("ATTENTION", "Are you sure you want to exit the game?", "Yes", "No")
        session.read_client_ocr = Mock(side_effect=[title, menu, confirm, self.jc2_screen("")])
        session.just_cause_title_word = Mock(return_value=True)
        session.just_cause_region = Mock(return_value=(menu, (0, 0, 480, 720)))
        with (patch.object(steam_game, "just_cause_idle_title", return_value=True),
              patch.object(steam_game, "just_cause_main_selection", return_value=5),
              patch.object(steam_game, "just_cause_selection", return_value="yes"),
              patch.object(steam_game.virtual_controller, "BoundController") as pad):
            self.assertTrue(session.just_cause_exit())
        self.assertAlmostEqual(desktop.wait_exit.call_args_list[0].args[1], 13, delta=.5)
        self.assertEqual(session.just_cause_title_word.call_args.args[0].stem, "jc2-return-title")
        session.just_cause_title_logo.assert_called_once_with(*session.just_cause_title_word.call_args.args)
        self.assertEqual([c.args[0] for c in pad.return_value.press.call_args_list], ["START", "A", "A"])
        desktop.key.assert_not_called()
        desktop.click.assert_not_called()

    def test_jc2_intro_does_not_authorize_early_start_or_key_after_close(self):
        session = self.jc2_return_intro()
        session.read_client_ocr = Mock(side_effect=[self.jc2_screen("Press ENTER to start"),
                                                    self.jc2_screen("SQUARE ENIX@", "LONDON STUDIOS", "SQUARE ENIX9")])
        with patch.object(steam_game.virtual_controller, "BoundController") as pad:
            self.assertFalse(session.just_cause_exit())
            self.assertFalse(session.just_cause_exit(after_close=True))
            pad.assert_not_called()
        desktop.wait_exit.assert_called_once()
        desktop.key.assert_not_called()
        desktop.click.assert_not_called()

    def test_jc2_benchmark_unknown_result_retains_unverified_status_and_no_input(self):
        session = self.jc2_session()
        session.cfg.update(steam_scene="benchmark", jc2_benchmark=dict(scene="the dark tower"))
        session.status["jc2_benchmark_hud"] = [dict(seconds=4.79, elapsed=11)]
        session.just_cause_region = Mock(return_value=(self.jc2_screen(""), (38, 1970, 430, 2104)))
        observe = Mock(return_value=(Path("image.png"), (3840, 2160), self.jc2_screen("Select Back"), Mock()))
        with self.assertRaisesRegex(RuntimeError, "result not verified"):
            session.just_cause_benchmark_result(observe, steam_game.time.monotonic())
        self.assertEqual(observe.call_count, 2)
        self.assertEqual(session.status["functionality"], "jc2_benchmark_captured_result_unverified")
        self.assertFalse((self.out / "jc2-result.json").exists())
        session.read_client_ocr = Mock(return_value=self.jc2_screen("Press ENTER to start"))
        self.assertFalse(session.just_cause_exit())
        session.automation_input_blocked = True
        with self.assertRaisesRegex(RuntimeError, "collector"):
            session.just_cause_benchmark_result(observe, steam_game.time.monotonic())
        self.assertEqual(observe.call_count, 2)
        desktop.key.assert_not_called()
        desktop.click.assert_not_called()

    def test_jc2_post_capture_hud_rechecks_only_the_same_left_corner_until_deadline(self):
        from PIL import Image
        session = self.jc2_session()
        session.cfg.update(steam_scene="benchmark", jc2_benchmark=dict(scene="the dark tower"))
        session.status["jc2_benchmark_hud"] = [dict(seconds=1.79, elapsed=8), dict(seconds=4.79, elapsed=11)]
        clock = Mock(return_value=162)
        box = (38, 1970, 430, 2104)
        ticks = iter(("155.78", "167.81", "179.76"))

        def local(path):
            with Image.open(path) as crop:
                self.assertEqual(crop.size, (392, 134))
                self.assertEqual(crop.getextrema(), (255, 255))
            seconds = next(ticks, None)
            if not seconds:
                return self.jc2_screen("")
            frame = self.jc2_hud(seconds)
            for line in frame["lines"]:
                for word in line["words"]:
                    word["x"] -= box[0]
                    word["y"] -= box[1]
            self.assertIsNone(steam_game.just_cause_benchmark_hud(frame, (3840, 2160)))
            return frame

        def observe(label):
            path = self.out / (label + ".png")
            image = Image.new("L", (3840, 2160))
            image.paste(255, box)
            image.save(path)
            screen = self.jc2_screen("CAUSE FPS 119.34") if label.endswith("0") else self.jc2_screen("")
            return path, image.size, screen, Mock()

        def wait(window, seconds):
            clock.return_value += seconds
            return False

        session.read_client_ocr = Mock(side_effect=local)
        obs = Mock(side_effect=observe)
        with (patch.object(steam_game.time, "monotonic", clock), patch.object(desktop, "wait_exit", side_effect=wait),
              self.assertRaisesRegex(RuntimeError, "result not verified")):
            session.just_cause_benchmark_result(obs, 0)
        self.assertAlmostEqual(clock.return_value, 6.21 + steam_game.JC2_SCENE_SECONDS)
        self.assertEqual([call.kwargs["stage"] for call in session.event.call_args_list
                          if call.args[0] == "jc2_benchmark_result"], ["running"] * 3 + ["unverified"])
        desktop.key.assert_not_called()
        desktop.click.assert_not_called()

    def test_jc2_benchmark_stalled_or_inconsistent_clock_gets_one_passive_check(self):
        session = self.jc2_session()
        session.status["jc2_benchmark_hud"] = [dict(seconds=1.79, elapsed=8), dict(seconds=4.79, elapsed=11)]
        for value in ("4.79", "1.90", "4.80", "999.99"):
            with self.subTest(value=value):
                monitor = Mock(return_value=(Path("frame.png"), (3840, 2160), self.jc2_hud(value), Mock()))
                desktop.wait_exit.reset_mock()
                with self.assertRaisesRegex(RuntimeError, "result not verified"):
                    session.just_cause_benchmark_result(monitor, steam_game.time.monotonic() - 31)
                self.assertEqual(monitor.call_count, 2)
                self.assertEqual([c.args[1] for c in desktop.wait_exit.call_args_list], [0, 3])
        desktop.key.assert_not_called()
        desktop.click.assert_not_called()

    def test_jc2_progress_cannot_renew_deadline_even_after_slow_load(self):
        session = self.jc2_session()
        session.status["jc2_benchmark_hud"] = [dict(seconds=1.12, elapsed=23), dict(seconds=8.12, elapsed=30)]
        clock = Mock(return_value=44.)

        def wait(window, seconds):
            clock.return_value += seconds
            return False

        def observe(label):
            return Path(label), (3840, 2160), self.jc2_hud(f"{clock.return_value - 21.88:.2f}"), Mock()

        with (patch.object(steam_game.time, "monotonic", clock), patch.object(desktop, "wait_exit", side_effect=wait),
              self.assertRaisesRegex(RuntimeError, "result not verified")):
            session.just_cause_benchmark_result(observe, 0)
        self.assertEqual(clock.return_value, steam_game.JC2_BENCHMARK_LIMIT)
        result = [c.kwargs for c in session.event.call_args_list if c.args[0] == "jc2_benchmark_result"]
        self.assertGreater(len(result), 10)
        self.assertTrue(all(c["stage"] == "running" and c["engine_delta"] > 0 for c in result))
        self.assertFalse((self.out / "jc2-result.json").exists())

    def test_jc2_complete_benchmark_refuses_wrong_scene_without_navigation(self):
        session = self.jc2_session()
        session.cfg.update(steam_scene="benchmark", jc2_benchmark=dict(scene="the dark tower"))
        session.status.clear()
        menu = self.jc2_screen("MAIN MENU", *steam_game.JC2_MAIN_ROWS)
        options = self.jc2_screen("BENCHMARK", *steam_game.JC2_BENCHMARK_ROWS, "A Select B Back")
        session.read_client_ocr = Mock(side_effect=[menu, options])
        session.just_cause_region = Mock(return_value=(menu, (0, 0, 480, 720)))
        with (ExitStack() as scope, patch.object(steam_game, "just_cause_main_selection", return_value=4),
              patch.object(steam_game, "just_cause_benchmark_selection", return_value="desert sunrise"),
              patch.object(steam_game.virtual_controller, "BoundController") as pad):
            self.assertFalse(session.just_cause_menu(scope, after_close=False, benchmark=True))
        pad.return_value.press.assert_called_once_with("A")
        self.assertNotIn("jc2_benchmark_start", session.status)

    def test_jc2_menu_unexpected_move_never_accepts_even_the_destination(self):
        session = self.jc2_session()
        menu = self.jc2_screen("MAIN MENU", *steam_game.JC2_MAIN_ROWS)
        session.read_client_ocr = Mock(return_value=menu)
        session.just_cause_region = Mock(return_value=(menu, (0, 0, 480, 720)))
        with (patch.object(steam_game, "just_cause_main_selection", side_effect=[0, 5]),
              patch.object(steam_game.virtual_controller, "BoundController") as pad):
            self.assertFalse(session.just_cause_exit())
        pad.return_value.press.assert_called_once_with("DOWN")
        self.assertEqual(session.event.call_args.kwargs["reason"], "unexpected_selection")
        desktop.key.assert_not_called()
        desktop.click.assert_not_called()

    def test_jc2_exit_arrow_and_stripe_must_match_the_actual_question(self):
        from PIL import Image, ImageDraw
        path = self.base / "dialog.png"
        size = (1280, 720)
        question = "Are you sure you want to exit the game?"
        choices = self.jc2_screen("Yes", "No")
        read = Mock(return_value=(choices, (0, 80, 300, 320)))
        for selected, text, valid in (("yes", question, True), ("no", question, True),
                                      ("no", "Are you sure you want to load the game?", False),
                                      ("yes", "New Game " + question, False),
                                      ("yes", "Save " + question, False)):
            screen = self.jc2_screen("O ATTENTION", text, "Yes", "No")
            frame = Image.new("RGB", size, (105, 24, 26))
            draw = ImageDraw.Draw(frame)
            y = 190 if selected == "yes" else 230
            draw.rectangle((175, y - 15, 305, y + 15), fill=(119, 133, 145))
            frame.save(path)
            self.assertIsNone(steam_game.just_cause_selection(path, screen, size, read))
            draw.polygon([(82, y - 7), (98, y), (82, y + 7)], fill="white")
            frame.save(path)
            self.assertEqual(steam_game.just_cause_selection(path, screen, size, read), selected if valid else None)
            for noise in ("Yes T Select", "No A Select", "if Select", "# 4 • Sel ect", "Ycs N0 !", ""):
                partial = self.jc2_screen("ATTENTION", text, noise)
                self.assertEqual(steam_game.just_cause_selection(path, partial, size, read), selected if valid else None)
            conflict = self.jc2_screen("O ATTENTION", text, "Yes", "> No") if selected == "yes" else (
                self.jc2_screen("O ATTENTION", text, "> Yes", "No"))
            self.assertIsNone(steam_game.just_cause_selection(path, conflict, size, read))
        read.assert_called_with(path, size, "choices")

    def test_jc2_choices_normalize_the_red_channel_without_the_footer(self):
        from PIL import Image
        session = self.jc2_session()
        path = self.out / "dialog.png"
        size = (1280, 720)
        frame = Image.new("RGB", size, (255, 255, 255))
        box = (188, 390, 239, 450)
        frame.paste((105, 200, 200), box)
        frame.paste((225, 200, 200), (199, 411, 222, 430))
        frame.save(path)
        session.read_client_ocr = Mock(return_value=self.jc2_screen("Yes", "No"))
        _, bounds = session.just_cause_region(path, size, "choices")
        self.assertEqual(bounds, box)
        with Image.open(session.read_client_ocr.call_args.args[0]) as crop:
            self.assertEqual(crop.mode, "L")
            self.assertEqual(crop.getextrema(), (0, 255))
            self.assertEqual(crop.getpixel((20, 30)), 255)
            self.assertEqual(crop.getpixel((1, 1)), 0)

    def test_jc2_omitted_choice_is_read_from_its_own_row_in_the_same_frame(self):
        from PIL import Image, ImageDraw
        session = self.jc2_session()
        size = (1280, 720)
        screen = self.jc2_screen("ATTENTION", "Are you sure you want to exit the game?", "Yes", "Select")

        def word(label, x, y):
            return dict(text=label, language="en-US", fallback=False,
                        lines=[dict(text=label, words=[dict(text=label, x=x, y=y, width=26, height=14)])])

        # In the real omitted-label case OCR sees Yes, though No is highlighted.
        # Exercise both choices, preserving their coordinates in the shared crop.
        for selected, single, reread in (("no", word("Yes", 7, 7), word("No", 11, 10)),
                                         ("yes", word("No", 7, 38), word("Yes", 11, 9))):
            path = self.out / (selected + ".png")
            frame = Image.new("RGB", size, (105, 24, 26))
            draw = ImageDraw.Draw(frame)
            y = 404 if selected == "yes" else 435
            draw.rectangle((257, y - 12, 350, y + 12), fill=(119, 133, 145))
            draw.polygon([(181, y - 7), (193, y), (181, y + 7)], fill="white")
            frame.save(path)
            session.read_client_ocr = Mock(side_effect=[single, reread])
            self.assertEqual(steam_game.just_cause_selection(path, screen, size, session.just_cause_region),
                             selected)
            self.assertEqual(session.read_client_ocr.call_count, 2)
            self.assertEqual(session.read_client_ocr.call_args.args[0].name, selected + "-choices-row.png")

    def test_jc2_omitted_choice_does_not_use_conflicting_or_out_of_row_ocr(self):
        from PIL import Image
        session = self.jc2_session()
        size = (1280, 720)

        def word(label, y):
            return dict(text=label, language="en-US", fallback=False,
                        lines=[dict(text=label, words=[dict(text=label, x=7, y=y, width=26, height=14)])])

        for index, (first, second, count) in enumerate((
                (word("Yes", 7), word("Yes", 10), 2),
                (word("Yes", 7), word("No", 0), 2),
                (word("Yes", 7), word("No", 10) | dict(fallback=True), 2),
                (word("Yes", 38), word("No", 10), 1),
                (word("Cancel", 7), word("No", 10), 1))):
            path = self.out / f"unverified-{index}.png"
            Image.new("RGB", size, (70, 82, 90)).save(path)
            session.read_client_ocr = Mock(side_effect=[first, second])
            result, _ = session.just_cause_region(path, size, "choices")
            self.assertEqual(result, first)
            self.assertEqual(session.read_client_ocr.call_count, count)

    def test_jc2_partial_confirmation_needs_both_exact_local_labels(self):
        path, size = self.base / "must-not-open.png", (1280, 720)
        question = "Are you sure you want to exit the game?"
        screen = self.jc2_screen("ATTENTION", question, "Yes", "T Select")
        outside = self.jc2_screen("Yes", "No")
        outside["lines"][1]["words"][0]["x"] = 320
        for choices in (outside, self.jc2_screen(), self.jc2_screen("Yes"), self.jc2_screen("No", "Yes"),
                        self.jc2_screen("Yes", "No", "No"),
                        self.jc2_screen("Yes", "No") | dict(fallback=True),
                        self.jc2_screen("Yes", "No") | dict(language="fr-FR")):
            read = Mock(return_value=(choices, (0, 80, 300, 320)))
            self.assertIsNone(steam_game.just_cause_selection(path, screen, size, read))
            read.assert_called_once_with(path, size, "choices")
        for prompt in ("Are you sure you want to load the game?", "New Game " + question, question + " Save"):
            read = Mock()
            actual = self.jc2_screen("ATTENTION", prompt, "Yes", "Select")
            self.assertIsNone(steam_game.just_cause_selection(path, actual, size, read))
            read.assert_not_called()

    def test_jc2_footer_rereads_only_a_panel_edge_joined_to_the_right_label(self):
        from PIL import Image
        session = self.jc2_session()
        size = (1280, 720)
        for i, (action, word, reads) in enumerate((("select", "Select—", 2), ("back", "Back--", 2),
                                                   ("select", "Select", 1), ("select", "Back—", 1),
                                                   ("select", "Selec—", 1), ("back", "Back?", 1))):
            path = self.out / f"footer-{i}.png"
            Image.new("RGB", size, (70, 82, 90)).save(path)
            session.read_client_ocr = Mock(side_effect=[self.jc2_screen(word), self.jc2_screen(action)])
            result, _ = session.just_cause_region(path, size, "benchmark-" + action)
            self.assertEqual(session.read_client_ocr.call_count, reads)
            self.assertEqual(result["text"], action if reads == 2 else word)

    def test_jc2_wide_panels_remeasure_each_frame_and_scale_only_the_horizontal_axis(self):
        from PIL import Image, ImageDraw
        session = self.jc2_session()
        size = (1280, 720)
        session.read_client_ocr = Mock(return_value=self.jc2_screen("Yes", "No"))
        for kind, header, bounds in (("menu", (213, 199, 393, 216), (211, 190, 487, 482)),
                                     ("choices", (246, 232, 425, 249), (211, 390, 279, 450))):
            frame = Image.new("RGB", size, (20, 31, 36))
            self.assertFalse(steam_game.just_cause_wide_panel(frame, kind))
            ImageDraw.Draw(frame).rectangle(header, fill="white")
            self.assertTrue(steam_game.just_cause_wide_panel(frame, kind))
            path = self.out / ("wide-" + kind + ".png")
            frame.save(path)
            _, box = session.just_cause_region(path, size, kind)
            self.assertEqual(box, bounds)
        screen = self.jc2_screen("ATTENTION", "Are you sure you want to exit the game?", "Yes", "No")
        for index, expected in enumerate(("yes", "no")):
            modal = frame.copy()
            draw = ImageDraw.Draw(modal)
            cy = 405 + index * 31
            draw.rectangle((160, 385, 600, 455), fill=(105, 24, 26))
            draw.rectangle((293, cy - 12, 427, cy + 12), fill=(119, 133, 145))
            draw.polygon([(193, cy - 7), (211, cy), (193, cy + 7)], fill="white")
            modal.save(path)
            choices = self.jc2_screen("Yes", "No")
            for row, y in zip(choices["lines"], (8, 39)):
                row["words"][0].update(x=3, y=y, width=34, height=14)
            read = Mock(return_value=(choices, box))
            self.assertEqual(steam_game.just_cause_selection(path, screen, size, read), expected)

    def test_jc2_top_telemetry_is_not_part_of_the_exit_question(self):
        size = (1280, 720)
        def candidate(prefix, y):
            screen = self.jc2_screen(prefix, "ATTENTION", "Are you sure you want to exit the game?", "No Select")
            for word in screen["lines"][0]["words"]:
                word["y"] = y
            return steam_game.just_cause_exit_target(screen, size)[0]
        self.assertEqual(candidate("57 C 5413 MHz FG", 9), "confirm")
        self.assertIsNone(candidate("57 C 5413 MHz FG", 200))
        self.assertIsNone(candidate("57 C 5413 MHz Save", 9))
        self.assertIsNone(candidate("Another question 2?", 9))

    def test_jc2_up_cannot_confirm_a_changed_screen_or_unverified_selection(self):
        session = self.jc2_session()
        session.read_client_ocr = Mock(side_effect=[
            self.jc2_screen("ATTENTION", "Are you sure you want to exit the game?", "Yes", "> No"),
            self.jc2_screen("MAIN MENU", "New Game", "Load Game", "Settings", "Benchmark", "Exit to Windows")])
        with (patch.object(steam_game, "just_cause_selection", side_effect=["no", None]),
              patch.object(steam_game.virtual_controller, "BoundController") as pad):
            self.assertFalse(session.just_cause_exit())
        pad.return_value.press.assert_called_once_with("UP")
        desktop.key.assert_not_called()
        desktop.click.assert_not_called()

    def test_jc2_confirmed_yes_waits_for_owned_process_when_the_window_hides(self):
        session = self.jc2_session()
        session.read_client_ocr = Mock(return_value=self.jc2_screen(
            "ATTENTION", "Are you sure you want to exit the game?", "No Select"))
        capture = session.observe_region.side_effect

        def hidden(label, *, roi):
            if label.endswith("-result"):
                raise RuntimeError("window identity or visibility changed")
            return capture(label, roi=roi)

        session.observe_region.side_effect = hidden
        with (patch.object(steam_game, "just_cause_selection", return_value="yes"),
              patch.object(steam_game.virtual_controller, "BoundController") as pad):
            session.shutdown_game()
        pad.return_value.press.assert_called_once_with("A")
        pad.return_value.close.assert_called_once_with()
        self.assertIs(session.status["jc2_exit_button_readback"], True)
        session.event.assert_any_call("jc2_exit_diagnostic_unavailable", sample="screen-result",
                                      error="window identity or visibility changed")
        desktop.close.assert_not_called()
        desktop.close_owned_or_terminate.assert_called_once_with(self.source, window=None, timeout=14)

    def test_jc2_rechecks_both_choices_only_in_the_pending_frame_and_holds_neutral_until_exit(self):
        session = self.jc2_session()
        prompt = self.jc2_screen("ATTENTION", "Are you sure you want to exit the game?", "> Yes", "No Select")
        partial = self.jc2_screen("ATTENTION", "Are you sure you want to exit the game?", "No Select")
        session.read_client_ocr = Mock(side_effect=[prompt, partial])
        clock = SimpleNamespace(now=10.0)
        desktop.wait_exit.side_effect = lambda *_: setattr(clock, "now", 12.5)
        with (patch.object(steam_game, "time", SimpleNamespace(monotonic=lambda: clock.now)),
              patch.object(steam_game, "just_cause_selection", side_effect=["yes", "yes"]) as selection,
              patch.object(steam_game.virtual_controller, "BoundController") as pad):
            def wait_for_child(owner, *, window, timeout):
                pad.return_value.close.assert_not_called()
                pad.return_value.press.assert_called_once_with("A")
                self.assertEqual((owner, window, timeout), (self.source, None, 12.5))
                return "normal_exit_confirmed"

            desktop.close_owned_or_terminate.side_effect = wait_for_child
            session.shutdown_game()
        self.assertEqual(selection.call_count, 2)
        result = self.out / runner.output_lifecycle.CAPTURE_REVIEW / "jc2-screen-result.png"
        selection.assert_called_with(result, partial, (3840, 2160), session.just_cause_region)
        session.event.assert_any_call("jc2_exit_pending", sample="screen-result", text=partial["text"],
                                      selected="yes", selection_verified=True)
        self.assertEqual(session.status["jc2_exit_controller"], "removed")
        pad.return_value.close.assert_called_once_with()
        desktop.close_owned_or_terminate.assert_called_once()
        desktop.close.assert_not_called()

    def test_jc2_pending_no_or_unknown_never_authorizes_more_input(self):
        session = self.jc2_session()
        prompt = self.jc2_screen("ATTENTION", "Are you sure you want to exit the game?", "No Select")
        session.read_client_ocr = Mock(return_value=prompt)
        for selected in ("no", None, RuntimeError("result changed")):
            session.status = dict(capture_hold="completed_by_signal")
            session.event.reset_mock()
            with (patch.object(steam_game, "just_cause_selection", side_effect=["yes", selected]),
                  patch.object(steam_game.virtual_controller, "BoundController") as pad):
                session.shutdown_game()
            if isinstance(selected, RuntimeError):
                session.event.assert_any_call("jc2_exit_diagnostic_unavailable", sample="screen-result",
                                              error="result changed")
                selected = None
            session.event.assert_any_call("jc2_exit_pending", sample="screen-result", text=prompt["text"],
                                          selected=selected, selection_verified=selected is not None)
            pad.return_value.press.assert_called_once_with("A")
            pad.return_value.close.assert_called_once_with()
        desktop.close.assert_not_called()

    def test_jc2_long_exit_requires_opt_in_and_protected_capture(self):
        self.legacy_files()
        self.args.jc2_long_exit = True
        self.args.capture_seconds, self.args.capture_script = 30, self.exe
        with self.assertRaisesRegex(ValueError, "jc2-long-exit"):
            steam_game.validate_target(self.args)
        self.args.game = "just-cause-2"
        with self.assertRaisesRegex(ValueError, "jc2-long-exit"):
            steam_game.validate_target(self.args)
        self.args.hdr_region_dll = self.host
        steam_game.validate_target(self.args)
        self.args.recover_bridge = True
        with self.assertRaisesRegex(ValueError, "jc2-long-exit"):
            steam_game.validate_target(self.args)

    def jc2_long_exit_fixture(self):
        session = self.jc2_session()
        session.cfg["jc2_long_exit"] = True
        self.source["termination_authorized"] = True
        session.read_client_ocr = Mock(return_value=self.jc2_screen(
            "ATTENTION", "Are you sure you want to exit the game?", "No Select"))
        runner.dump(self.out / "owned-process.json", self.source)
        runner.dump(self.out / "capture-complete.json", dict(pid=self.source["pid"], completed=True))
        runner.dump(self.out / "capture-script-result.json", dict(pid=self.source["pid"], exit_code=0))
        self.enterContext(patch.object(steam_game, "just_cause_selection", return_value="yes"))
        self.pad = self.enterContext(patch.object(steam_game.virtual_controller, "BoundController")).return_value
        return session

    def test_jc2_long_exit_starts_once_at_readback_and_deducts_observation(self):
        session = self.jc2_long_exit_fixture()
        clock = SimpleNamespace(now=120.0)
        desktop.wait_exit.side_effect = lambda *_: setattr(clock, "now", 122.5)
        with patch.object(steam_game, "time", SimpleNamespace(monotonic=lambda: clock.now)):
            session.shutdown_game()
        self.pad.press.assert_called_once_with("A")
        self.pad.close.assert_called_once_with()
        desktop.close.assert_not_called()
        desktop.close_owned_or_terminate.assert_called_once_with(self.source, window=None, timeout=147.5)
        receipt = json.loads((self.out / "jc2-exit-wait.json").read_text())
        self.assertEqual(receipt, dict(identity=self.source, selected="yes", button_readback=True,
                                       confirmed_monotonic=120.0, sample="screen", seconds=150))
        with self.assertRaisesRegex(RuntimeError, "confirmed Yes"):
            session.just_cause_exit_wait("repeat")

    def test_jc2_long_exit_never_grants_on_unread_button_or_mismatched_owner(self):
        session = self.jc2_long_exit_fixture()
        self.pad.press.side_effect = RuntimeError("readback failed")
        session.shutdown_game()
        self.assertFalse((self.out / "jc2-exit-wait.json").exists())
        desktop.close_owned_or_terminate.assert_called_once_with(self.source, window=None, timeout=14)
        session.status["jc2_exit_button_readback"] = True
        runner.dump(self.out / "owned-process.json", self.source | dict(created=10))
        with self.assertRaisesRegex(RuntimeError, "confirmed Yes"):
            session.just_cause_exit_wait("screen")
        self.assertFalse((self.out / "jc2-exit-wait.json").exists())

    def test_jc2_long_exit_retains_forced_exit_failure_after_controller_cleanup(self):
        session = self.jc2_long_exit_fixture()
        self.pad.close.side_effect = RuntimeError("cleanup interrupted")

        def timed_out(*args, **kwargs):
            self.pad.close.assert_not_called()
            return "owned_process_terminated"

        desktop.close_owned_or_terminate.side_effect = timed_out
        with self.assertRaisesRegex(RuntimeError, "No normal game exit"):
            session.shutdown_game()
        desktop.close.assert_not_called()
        self.pad.close.assert_called_once_with()
        self.pad.press.assert_called_once_with("A")
        self.assertGreater(desktop.close_owned_or_terminate.call_args.kwargs["timeout"], 140)
        self.assertEqual(session.status["safe_exit"], "owned_process_terminated")
        self.assertEqual(session.status["jc2_exit_controller"], "cleanup_unverified")

    def test_jc2_owned_wait_error_still_releases_once_without_a_second_request(self):
        session = self.jc2_long_exit_fixture()
        desktop.close_owned_or_terminate.side_effect = RuntimeError("owner changed")
        with self.assertRaisesRegex(RuntimeError, "owner changed"):
            session.shutdown_game()
        self.pad.press.assert_called_once_with("A")
        self.pad.close.assert_called_once_with()
        desktop.close.assert_not_called()
        desktop.close_owned_or_terminate.assert_called_once()
        self.assertEqual(session.status["jc2_exit_controller"], "removed")

    def test_jc2_interrupted_controller_cleanup_does_not_post_a_second_close(self):
        session = self.jc2_session()
        screen = self.jc2_screen("ATTENTION", "Are you sure you want to exit the game?", "No Select")
        session.read_client_ocr = Mock(return_value=screen)
        with (patch.object(steam_game, "just_cause_selection", return_value="yes"),
              patch.object(steam_game.virtual_controller, "BoundController") as pad):
            pad.return_value.close.side_effect = RuntimeError("cleanup unverified")
            with self.assertRaisesRegex(RuntimeError, "controller removal was not verified"):
                session.shutdown_game()
        pad.return_value.press.assert_called_once_with("A")
        session.event.assert_any_call("jc2_exit_unverified", error="cleanup unverified")
        desktop.close.assert_not_called()
        desktop.close_owned_or_terminate.assert_called_once_with(self.source, window=None, timeout=14)

    def test_jc2_failure_before_confirmation_preserves_the_normal_close_fallback(self):
        session = self.jc2_session()
        session.observe_region.side_effect = RuntimeError("identity changed before confirmation")
        with patch.object(steam_game.virtual_controller, "BoundController") as pad:
            session.shutdown_game()
        pad.assert_not_called()
        self.assertNotIn("jc2_exit_button_readback", session.status)
        desktop.close_owned_or_terminate.assert_called_once_with(self.source, window=self.source, timeout=15)

    def test_jc2_controller_start_needs_both_title_anchors_and_one_exact_word(self):
        title = self.jc2_screen("SQUARE ENIX", "Welcome to Just Cause 2, check here for updates!")
        self.assertTrue(steam_game.just_cause_title(title))
        for text in ("START", "Welcome to Just Cause 2", "SQUARE ENIX", title["text"] + " New Game",
                     title["text"] + " Load", title["text"] + " Benchmark", title["text"] * 2):
            self.assertFalse(steam_game.just_cause_title(self.jc2_screen(text)))
        session = self.jc2_session()
        session.read_client_ocr = Mock(side_effect=[title, title, self.jc2_screen("New Game")])
        session.just_cause_prompt_phase = Mock(return_value=True)
        session.just_cause_title_word = Mock(side_effect=[False, True])
        with (patch.object(steam_game.time, "sleep"),
              patch.object(runner, "ROOT", self.out / "source"),
              patch.object(steam_game.virtual_controller, "BoundController") as pad):
            self.assertFalse(session.just_cause_exit())
        self.assertEqual(session.just_cause_title_word.call_count, 2)
        pad.return_value.attach.assert_called_once_with()
        pad.return_value.press.assert_called_once_with("START")
        pad.return_value.close.assert_called_once_with()
        desktop.key.assert_not_called()
        desktop.click.assert_not_called()

    def test_jc2_recheck_requires_publisher_and_start_on_the_new_frame(self):
        session = self.jc2_session()
        title = self.jc2_screen("SQUARE ENIX", "Welcome to Just Cause 2")
        partial = self.jc2_screen("LONDON STUDIOS", "Welcome to Just Cause 2")
        session.read_client_ocr = Mock(side_effect=[title, partial, self.jc2_screen("New Game")])
        session.just_cause_prompt_phase = Mock(return_value=True)
        session.just_cause_title_word = Mock(side_effect=[False, True, True])
        with (patch.object(steam_game.time, "sleep"),
              patch.object(steam_game.virtual_controller, "BoundController") as pad):
            self.assertFalse(session.just_cause_exit())
        samples = [(call.args[0].stem, call.kwargs.get("publisher", False))
                   for call in session.just_cause_title_word.call_args_list]
        self.assertEqual(samples, [("jc2-screen", False), ("jc2-title-recheck", True), ("jc2-title-recheck", False)])
        pad.return_value.press.assert_called_once_with("START")
        desktop.key.assert_not_called()
        desktop.click.assert_not_called()

    def test_jc2_targeted_ocr_checks_exact_words_and_rejects_menu_conflicts(self):
        from PIL import Image
        session = self.jc2_session()
        publisher = self.jc2_screen("SQUARE ENIX")
        start = self.jc2_screen("START")
        cases = [(True, publisher, True), (True, self.jc2_screen("SQUARE"), False),
                 (True, publisher | dict(fallback=True), False), (False, start, True),
                 (False, self.jc2_screen("START", "START"), False), (False, self.jc2_screen(""), False),
                 (False, start | dict(language="fr-FR"), False)]
        session.read_client_ocr = Mock(side_effect=[screen for _, screen, _ in cases])
        for index, (logo, _, expected) in enumerate(cases):
            path = self.out / f"sample-{index}.png"
            Image.new("L", (1280, 720), color=102).save(path)
            self.assertEqual(session.just_cause_title_word(path, (1280, 720), publisher=logo), expected)
        verify = Mock(return_value=True)
        for text in ("LONDON STUDIOS", "Welcome to Just Cause 2 New Game", "Welcome to Just Cause 2?"):
            self.assertFalse(steam_game.just_cause_title(self.jc2_screen(text), verify))
        verify.assert_not_called()

    def test_jc2_controller_rejects_worker_copy_and_changed_original(self):
        session = self.jc2_session()
        helper = Path(session.cfg["controller_path"])
        with patch.object(runner, "ROOT", self.out / "source"):
            self.assertEqual(steam_game.just_cause_controller(session.cfg), helper)
            other = runner.ROOT / ".local/game-test/xinput-readback.exe"
            other.parent.mkdir(parents=True)
            other.write_bytes(helper.read_bytes())
            for path in ("", str(other)):
                with self.assertRaisesRegex(RuntimeError, "path"):
                    steam_game.just_cause_controller(session.cfg | dict(controller_path=path))
            helper.write_bytes(b"changed")
            with self.assertRaisesRegex(RuntimeError, "hash"):
                steam_game.just_cause_controller(session.cfg)

    def test_jc2_wide_title_still_requires_an_exact_publisher_and_start_from_one_frame(self):
        from PIL import Image
        session = self.jc2_session()
        size = (1280, 720)
        frame = Image.new("RGB", size, "white")
        self.assertFalse(steam_game.just_cause_wide_title(frame))
        frame.paste((20, 20, 20), (116, 591, 246, 605))
        self.assertFalse(steam_game.just_cause_wide_title(frame))
        frame.paste((20, 20, 20), (72, 591, 246, 605))
        self.assertTrue(steam_game.just_cause_wide_title(frame))
        frame.paste("black", (579, 454, 675, 475))
        for x in range(583, 671, 18):
            frame.paste("white", (x, 457, x + 13, 472))
        path = self.out / "wide-title.png"
        frame.save(path)
        start = self.jc2_screen("START")
        start["lines"][0]["words"][0].update(x=8, y=7, width=66, height=17)
        session.read_client_ocr = Mock(side_effect=[
            self.jc2_screen("JUARE CNIX"), self.jc2_screen("SQUARE ENIX"), self.jc2_screen(""), start,
            self.jc2_screen("JUARE CNIX"), self.jc2_screen("SQUARE CNIX"), self.jc2_screen("S TART")])
        self.assertTrue(session.just_cause_title_word(path, size, publisher=True))
        self.assertTrue(session.just_cause_title_word(path, size))
        with Image.open(session.read_client_ocr.call_args_list[0].args[0]) as normalized:
            self.assertEqual(normalized.size, (151, 43))
        with Image.open(session.read_client_ocr.call_args_list[3].args[0]) as prompt:
            self.assertEqual(prompt.size, (82, 31))
            self.assertEqual({color for _, color in prompt.getcolors()}, {0, 255})
            self.assertIsNone(prompt.crop((0, 0, 82, 5)).getbbox())
        other = self.out / "wide-unknown.png"
        frame.save(other)
        self.assertFalse(session.just_cause_title_word(other, size, publisher=True))
        self.assertFalse(session.just_cause_title_word(other, size))
        self.assertEqual(session.read_client_ocr.call_count, 7)
        desktop.key.assert_not_called()
        desktop.click.assert_not_called()

    def test_jc2_start_outline_does_not_rescue_conflicting_or_misplaced_words(self):
        from PIL import Image
        session = self.jc2_session()
        frame = Image.new("L", (1280, 720), 0)
        for x in range(594, 661, 15):
            frame.paste(255, (x, 457, x + 10, 472))
        for index, (first, retry, bounds) in enumerate((
                ("", "START", (49, 7, 20, 17)), ("", "START", (1, 0, 61, 12)),
                ("", "START GAME", (9, 7, 69, 17)), ("", "STAR", (9, 7, 69, 17)),
                ("START,", "START,", (9, 7, 69, 17)), ("START,", "START", (49, 7, 20, 17)),
                ("START?", "START", (9, 7, 69, 17)),
                ("S TART", "START", (9, 7, 69, 17)))):
            path = self.out / f"partial-{index}.png"
            frame.save(path)
            alt = self.jc2_screen(retry)
            alt["lines"][0]["words"][0].update(zip(("x", "y", "width", "height"), bounds))
            session.read_client_ocr = Mock(side_effect=[self.jc2_screen(first), alt])
            self.assertFalse(session.just_cause_title_word(path, frame.size))
            self.assertEqual(session.read_client_ocr.call_count, 2 if first in ("", "START,") else 1)

    def test_jc2_stale_controller_does_not_retry_or_fall_back_to_keyboard(self):
        session = self.jc2_session()
        session.read_client_ocr = Mock(return_value=self.jc2_screen("SQUARE ENIX Welcome to Just Cause 2"))
        session.just_cause_title_word = Mock(return_value=True)
        with (patch.object(steam_game.time, "monotonic", side_effect=[1, 2, 4.1]),
              patch.object(steam_game.virtual_controller, "BoundController") as pad):
            with self.assertRaisesRegex(RuntimeError, "attachment"):
                session.just_cause_exit()
        pad.return_value.press.assert_not_called()
        pad.return_value.close.assert_called_once_with()
        desktop.key.assert_not_called()
        desktop.click.assert_not_called()

    def test_jc2_unknown_and_post_close_menu_never_receive_input(self):
        session = self.jc2_session()
        session.read_client_ocr = Mock(side_effect=[self.jc2_screen("Just Cause 2"),
                                                   self.jc2_screen("Options", "Benchmark", "Exit to Windows")])
        session.shutdown_game()
        desktop.close.assert_called_once_with(self.source)
        self.assertEqual(session.read_client_ocr.call_count, 2)
        desktop.key.assert_not_called()
        desktop.click.assert_not_called()

    def test_jc2_incomplete_capture_or_stale_foreground_blocks_input(self):
        session = self.jc2_session()
        session.automation_input_blocked = True
        session.shutdown_game()
        session.automation_input_blocked = False
        session.status["capture_hold"] = "failed"
        session.shutdown_game()
        session.observe_region.assert_not_called()
        session.status["capture_hold"] = "completed_by_signal"
        session.read_client_ocr = Mock(return_value=self.jc2_screen("Press ENTER to start"))
        with patch.object(steam_game.time, "monotonic", side_effect=[1, 4.1]):
            with self.assertRaisesRegex(RuntimeError, "no longer current"):
                session.just_cause_exit()
        desktop.require_foreground.side_effect = RuntimeError("lost focus")
        with self.assertRaisesRegex(RuntimeError, "lost focus"):
            session.just_cause_exit()
        desktop.require_foreground.side_effect = None
        desktop._same_handle.return_value = False
        with self.assertRaisesRegex(RuntimeError, "identity"):
            session.just_cause_exit()
        desktop.key.assert_not_called()
        desktop.click.assert_not_called()

    def portal_pause_fixture(self):
        session = steam_game.SteamSession.__new__(steam_game.SteamSession)
        session.cfg = dict(self.cfg, game="portal2", portal_map=True, portal_configs=True,
                           hdr_region=dict(reader=True), steam_scene="laser-intro", load_timeout=1)
        session.out, session.window = self.out, self.source
        session.event, session.activate, session.carrier = Mock(), Mock(), Mock()
        session.carrier.identity = dict(pid=308, generation=9)
        session.refresh_startup_window, session.capture_hold = Mock(return_value=True), Mock()
        session.status = dict(mod_load="game_bridge_and_carrier_addon_confirmed", capture_hold="completed_by_signal",
                              after_capture_region="verified")
        session.automation_input_blocked = False
        session.steam_game_child = Mock(pid=self.source["pid"], _handle=198)
        session.steam_game_child.poll.return_value = None
        self.enterContext(patch.object(steam_game, "verify_portal_configs"))
        self.enterContext(patch.object(desktop, "_same_handle", return_value=True))
        self.enterContext(patch.object(desktop, "require_foreground"))
        self.enterContext(patch.object(desktop, "client_screen_rect", return_value=(20, 50, 1940, 1130)))
        self.enterContext(patch.object(desktop, "key"))
        self.enterContext(patch.object(desktop, "park_cursor"))
        self.enterContext(patch.object(desktop, "click"))
        self.enterContext(patch.object(desktop, "capture"))
        self.enterContext(patch.object(desktop, "wait_exit", return_value=False))
        self.enterContext(patch.object(desktop, "close_owned_or_terminate", return_value="normal_exit_confirmed"))
        self.output_window = self.enterContext(patch("hdr_region._output_window", return_value=55))
        self.enterContext(patch.object(steam_game, "carrier_output_order", return_value="source_above_output"))
        self.enterContext(patch.object(steam_game.time, "sleep"))
        self.dda = self.enterContext(patch("hdr_region.capture", return_value=dict(
            width=1920, height=1080, output_pid=308, output_hwnd=55, sha256="image")))
        return session

    def test_portal_order_diagnostic_records_only_relative_order_of_owned_pair(self):
        def enumerate_windows(visit, _):
            for hwnd in (1001, 55, 1002, 46, 1003):
                if not visit(hwnd, 0):
                    return
        with patch.object(desktop.u, "EnumWindows", side_effect=enumerate_windows):
            self.assertEqual(steam_game.carrier_output_order(46, 55), "output_above_source")
            self.assertEqual(steam_game.carrier_output_order(55, 46), "source_above_output")
            self.assertEqual(steam_game.carrier_output_order(46, 20), "unresolved")

    def test_portal_transient_output_order_resamples_without_replaying_input(self):
        session = self.portal_pause_fixture()
        session.status.pop("after_capture_region")
        failure = RuntimeError("output z-order changed")
        self.dda.side_effect = [failure, self.dda.return_value, failure, self.dda.return_value]
        session.smoke()
        session.shutdown_game()
        self.assertEqual([call.kwargs["label"] for call in self.dda.call_args_list],
                         ["after-capture", "after-capture", "portal-pause", "portal-pause"])
        session.event.assert_any_call("carrier_region_rejected", label="after-capture", cause="output_order",
                                      owner=None, observed_order="source_above_output")
        session.event.assert_any_call("carrier_region_resampled", label="portal-pause", attempts=2)
        desktop.key.assert_called_once_with(self.source, "ESC", seconds=.12, activate=False)
        desktop.click.assert_not_called()

    def test_portal_repeated_after_capture_order_failure_blocks_all_menu_input(self):
        session = self.portal_pause_fixture()
        session.status.pop("after_capture_region")
        self.dda.side_effect = RuntimeError("output z-order changed")
        with self.assertRaisesRegex(RuntimeError, "output z-order changed"):
            session.smoke()
        session.shutdown_game()
        self.assertEqual(self.dda.call_count, 4)
        desktop.key.assert_not_called()
        desktop.click.assert_not_called()
        desktop.close_owned_or_terminate.assert_called_once()

    def test_portal_obscured_region_or_replaced_output_fails_closed(self):
        session = self.portal_pause_fixture()
        self.dda.side_effect = RuntimeError("capture region obscured owner=other overlap=0,0,80,40 topmost=1")
        with self.assertRaisesRegex(RuntimeError, "obscured"):
            session.observe_carrier_region("after-capture")
        self.dda.assert_called_once()
        session.event.assert_any_call("carrier_region_rejected", label="after-capture", cause="occluded",
                                      owner="other", observed_order="source_above_output")
        self.dda.side_effect = RuntimeError("output z-order changed")
        self.output_window.side_effect = [55, 56]
        with self.assertRaisesRegex(RuntimeError, "display changed"):
            session.observe_carrier_region("after-capture")
        self.assertEqual(self.dda.call_count, 2)
        desktop.key.assert_not_called()

    def test_portal_pause_observes_one_protected_full_client_then_requests_bounded_close(self):
        session = self.portal_pause_fixture()
        order = []
        desktop.key.side_effect = lambda *a, **kw: order.append("pause")
        self.dda.side_effect = lambda *a, **kw: order.append("observe") or self.dda.return_value
        desktop.close_owned_or_terminate.side_effect = lambda *a, **kw: order.append("close") or "owned_process_terminated"
        with self.assertRaisesRegex(RuntimeError, "No normal game exit"):
            session.shutdown_game()
        self.assertEqual(order, ["pause", "observe", "close"])
        steam_game.verify_portal_configs.assert_called_once_with(session.cfg, self.out, for_pause=True)
        desktop._same_handle.assert_called_with(198, self.source)
        session.carrier.require_current.assert_called()
        session.activate.assert_not_called()
        desktop.key.assert_called_once_with(self.source, "ESC", seconds=.12, activate=False)
        self.dda.assert_called_once_with(self.out, self.source, session.cfg["hdr_region"], label="portal-pause",
                                         roi=(0, 0, 1920, 1080), carrier=session.carrier.identity)
        desktop.close_owned_or_terminate.assert_called_once_with(self.source, window=self.source, timeout=15)
        desktop.capture.assert_not_called()
        desktop.click.assert_not_called()
        self.assertEqual(session.status["safe_exit"], "owned_process_terminated")

    def portal_menu_fixture(self, hover=(4,)):
        from PIL import Image

        session = self.portal_pause_fixture()
        session.cfg["ocr_executable"] = "mock-only"
        review = self.out / runner.output_lifecycle.CAPTURE_REVIEW
        review.mkdir()
        lines = [dict(text="PORTAL 2", words=[dict(text="PORTAL 2", x=220, y=120, width=360, height=65)])]
        for i, label in enumerate(steam_game.PORTAL_PAUSE_ROWS):
            words = [dict(text=c, x=252 + 33 * j, y=545 + 56 * i, width=30, height=30)
                     for j, c in enumerate(label)]
            lines.append(dict(text=" ".join(label), words=words))
        screen = dict(lines=lines, text=" ".join(line["text"] for line in lines))

        def capture(*args, label, **kwargs):
            path = review / (label + ".png")
            img = Image.new("L", (1920, 1080), 218)
            for i in (hover if label == "portal-pause-hover" else (0,)):
                y = 545 + 56 * i
                img.paste(55, (225, y - 28, 780, y + 28))
            img.save(path)
            receipt = dict(self.dda.return_value, sha256=runner.sha(path))
            path.with_suffix(".json").write_text(json.dumps(receipt), encoding="utf-8")
            return receipt

        self.dda.side_effect = capture
        self.ocr = self.enterContext(patch.object(steam_game.subprocess, "run", return_value=SimpleNamespace(
            stdout=json.dumps(screen).encode("utf-8"))))
        return session, screen

    def test_portal_pause_missing_numeral_requires_complete_title_in_same_frame(self):
        from PIL import Image

        session, screen = self.portal_menu_fixture()
        screen["lines"][0]["text"] = screen["lines"][0]["words"][0]["text"] = "PORTAL"
        screen["lines"].append(dict(text="完 成", words=[dict(text="完成", x=251, y=944, width=53, height=25)]))
        screen["text"] = " ".join(line["text"] for line in screen["lines"])
        logo = dict(text="PORTAL 2", lines=[dict(text="PORTAL 2", words=[
            dict(text="PORTAL", x=20, y=24, width=305, height=73),
            dict(text="2", x=341, y=19, width=51, height=66)])])
        incomplete = dict(text="PORTAL", lines=screen["lines"][:1])
        self.ocr.side_effect = [SimpleNamespace(stdout=json.dumps(row).encode("utf-8"))
                                for row in (screen, logo, screen, incomplete)]
        session.shutdown_game()
        self.assertEqual([Path(call.args[0][1]).name for call in self.ocr.call_args_list], [
            "portal-pause.png", "portal-pause-logo.png", "portal-pause-hover.png", "portal-pause-hover-logo.png"])
        with Image.open(self.ocr.call_args_list[3].args[0][1]) as crop:
            # Relative to this 1080p fixture's crop, the numeral ends at 392
            # and the neighboring pictogram starts at 400.
            self.assertTrue(392 <= crop.width < 400)
            self.assertGreaterEqual(crop.height, 97)
        desktop.park_cursor.assert_called_once()
        desktop.click.assert_not_called()
        session.event.assert_any_call("portal_pause_observed", label="portal-pause", selected="返回游戏")
        session.event.assert_any_call("portal_pause_observed", label="portal-pause-hover", selected=None)
        spurious = dict(text="iPORTAL2", lines=[dict(text="iPORTAL2", words=[
            dict(text="iPORTAL2", x=0, y=19, width=392, height=76)])])
        path = self.out / runner.output_lifecycle.CAPTURE_REVIEW / "portal-pause-hover.png"
        with patch.object(steam_game, "portal_region_ocr", return_value=spurious):
            self.assertIsNone(steam_game.portal_menu_target(path, screen, (1920, 1080), self.out, self.ocr))

    def test_portal_pause_rechecks_deskewed_hover_against_the_same_complete_menu(self):
        session, screen = self.portal_menu_fixture()
        skewed = json.loads(json.dumps(screen))
        local = json.loads(json.dumps(screen))
        for line in skewed["lines"][1:]:
            for word in line["words"]:
                word["y"] += 26
        for line in local["lines"]:
            for word in line["words"]:
                word["x"] -= round(.106 * 1920)
                word["y"] -= round(.08 * 1080)
        self.ocr.side_effect = [SimpleNamespace(stdout=json.dumps(row).encode("utf-8"))
                                for row in (screen, skewed, local, screen)]
        session.shutdown_game()
        session.event.assert_any_call("portal_pause_observed", label="portal-pause-hover", selected="退出到主菜单")
        desktop.click.assert_called_once_with(self.source, 602, 768, activate=False)
        path = self.out / runner.output_lifecycle.CAPTURE_REVIEW / "portal-pause-hover.png"
        local["lines"].pop()
        local["text"] = " ".join(line["text"] for line in local["lines"])
        with patch.object(steam_game, "portal_region_ocr", return_value=local):
            self.assertIsNone(steam_game.portal_menu_target(path, skewed, (1920, 1080), self.out, self.ocr))

    def test_portal_pause_requests_return_only_after_exact_hover_and_skips_unknown_dialog(self):
        session, _ = self.portal_menu_fixture()
        session.shutdown_game()
        self.assertEqual([call.kwargs["label"] for call in self.dda.call_args_list],
                         ["portal-pause", "portal-pause-hover", "portal-return"])
        self.assertEqual(self.ocr.call_count, 3)
        self.assertTrue(all(len(call.args[0]) == 2 for call in self.ocr.call_args_list))
        desktop.key.assert_called_once_with(self.source, "ESC", seconds=.12, activate=False)
        desktop.park_cursor.assert_called_once_with(self.source, activate=False, client_point=(602, 768))
        desktop.click.assert_called_once_with(self.source, 602, 768, activate=False)
        desktop.close_owned_or_terminate.assert_called_once()

    def portal_leave_fixture(self, buttons=("退出", "取消"), *, main_hover=None, hover_dy=0, short_band=False,
                             exit_buttons=None, exit_question="是否确定要离开？", icon_text="飞", draw_icon=True,
                             hover_label="退出", changed_row=None, exit_rim=None, full_exit_buttons=None):
        session, pause = self.portal_menu_fixture()
        level = self.root / "portal2/maps/sp_a2_laser_intro.bsp"
        level.parent.mkdir(parents=True)
        level.write_bytes(b"test-level")
        args = ["-game", "portal2", "-steam", "+save_disable", "1", "+sv_autosave", "0",
                "+save_screenshot", "0", "+map", "sp_a2_laser_intro"]
        session.cfg.update(steam_scene="laser-intro", install=str(self.root), steam_args=args,
                           portal_map=dict(path=str(level), sha256=runner.sha(level)))
        runner.dump(self.out / "startup-pending.json", dict(direct_child=True, command=[str(self.exe), *args]))

        def line(label, x, y, step):
            return dict(text=label, words=[dict(text=c, x=x + i * step, y=y, width=step - 2, height=step - 2)
                                           for i, c in enumerate(label)])

        def ocr(*lines):
            screen = dict(text=" ".join(row["text"] for row in lines), lines=lines)
            return SimpleNamespace(stdout=json.dumps(screen).encode("utf-8"))

        dialog = ocr(line("PORTAL", 225, 110, 50), line("是否确定要离开此游戏？", 250, 603, 50),
                     line("）任何未保存的进度都将丢失。", 300, 780, 36))
        choices = ocr(line(buttons[0], 36, 15, 26), line(buttons[1], 170, 15, 26))
        responses = [ocr(*pause["lines"]), ocr(*pause["lines"]), dialog, choices]
        if main_hover is None:
            responses.append(dialog)
        else:
            from PIL import Image
            rows = [line(label, 222, 457 + 68 * i, 40) for i, label in enumerate(steam_game.PORTAL_MAIN_ROWS)]
            responses.extend([ocr(pause["lines"][0], *rows, line("机器人自定义", 253, 858, 32)),
                              ocr(line(hover_label, 27, 24 + hover_dy, 40))])
            if exit_buttons:
                full = ([line(full_exit_buttons[0], 264, 965, 26), line(full_exit_buttons[1], 398, 961, 26)]
                        if full_exit_buttons else [])
                responses.extend([
                    ocr(line("PORTAL", 225, 110, 50), line("PORTAL2", 250, 605, 35),
                        exit_rim or line("丿", 303, 784, 12), line(exit_question, 350, 784, 36),
                        line(icon_text, 277, 795, 12), *full),
                    ocr(line("是否确定要离开？", 17, 26, 36)),
                    ocr(line(exit_buttons[0], 36, 15, 26), line(exit_buttons[1], 170, 15, 26)),
                ])
            else:
                responses.append(dialog)
            previous = self.dda.side_effect

            def capture(*args, label, **kwargs):
                if label not in ("portal-main", "portal-main-hover", "portal-exit"):
                    return previous(*args, label=label, **kwargs)
                selected = (0,) if label == "portal-main" else main_hover
                path = self.out / runner.output_lifecycle.CAPTURE_REVIEW / (label + ".png")
                image = Image.new("L", (1920, 1080), 20)
                if label == "portal-exit":
                    image.paste(190, (249, 766, 315, 832))
                    if draw_icon:
                        image.paste(30, (276, 777, 288, 789))
                        image.paste(30, (277, 795, 287, 823))
                    image.paste(140, (225, 939, 331, 972))
                    image.paste(140, (359, 939, 465, 972))
                for i, row in enumerate(rows if label != "portal-exit" else ()):
                    y = 476 + 68 * i
                    if label == "portal-main-hover" and i == changed_row:
                        continue
                    if i in selected:
                        end = 610 if short_band and label == "portal-main-hover" else 828
                        image.paste(75, (198, y - 30, end, y + 26))
                    for w in row["words"]:
                        image.paste(240 if i in selected else 125, (w["x"], y - 15, w["x"] + 16, y + 15))
                image.save(path)
                receipt = dict(self.dda.return_value, sha256=runner.sha(path))
                path.with_suffix(".json").write_text(json.dumps(receipt), encoding="utf-8")
                return receipt
            self.dda.side_effect = capture
        self.ocr.side_effect = responses
        return session

    def test_portal_leave_confirms_only_the_save_disabled_map_then_observes_main(self):
        session = self.portal_leave_fixture()
        session.shutdown_game()
        self.assertEqual([call.kwargs["label"] for call in self.dda.call_args_list],
                         ["portal-pause", "portal-pause-hover", "portal-return", "portal-main"])
        self.assertEqual(self.ocr.call_count, 5)
        self.assertEqual(desktop.click.call_count, 2)
        desktop.click.assert_called_with(self.source, 276, 956, activate=False)
        desktop.key.assert_called_once_with(self.source, "ESC", seconds=.12, activate=False)
        steam_game.verify_portal_configs.assert_called_with(session.cfg, self.out, for_pause=True)

    def test_portal_main_clicks_only_hovered_exit_and_never_reuses_discard_dialog(self):
        session = self.portal_leave_fixture(main_hover=(5,))
        session.shutdown_game()
        self.assertEqual([call.kwargs["label"] for call in self.dda.call_args_list][-3:],
                         ["portal-main", "portal-main-hover", "portal-exit"])
        self.assertEqual(self.ocr.call_count, 7)
        self.assertEqual(desktop.click.call_count, 3)
        desktop.click.assert_called_with(self.source, 528, 814, activate=False)
        desktop.key.assert_called_once_with(self.source, "ESC", seconds=.12, activate=False)
        session.event.assert_any_call("portal_main_observed", label="portal-main-hover", selected="退出")
        session.event.assert_any_call("portal_exit_observed", verified=False)

    def test_portal_exit_requires_its_own_title_question_buttons_and_process_exit(self):
        session = self.portal_leave_fixture(main_hover=(5,), exit_buttons=("退出", "取消"))
        desktop.close_owned_or_terminate.return_value = "owned_process_terminated"
        with self.assertRaisesRegex(RuntimeError, "No normal game exit"):
            session.shutdown_game()
        self.assertEqual(desktop.click.call_count, 4)
        desktop.click.assert_called_with(self.source, 276, 956, activate=False)
        session.event.assert_any_call("portal_exit_observed", verified=True)
        self.assertEqual(session.status["safe_exit"], "owned_process_terminated")
        desktop.key.assert_called_once_with(self.source, "ESC", seconds=.12, activate=False)

    def test_portal_exit_rechecks_full_frame_buttons_in_the_original_crop(self):
        session = self.portal_leave_fixture(main_hover=(5,), exit_buttons=("退出", "取消"),
                                            full_exit_buttons=("退出", "取消"))
        session.shutdown_game()
        session.event.assert_any_call("portal_exit_observed", verified=True)
        desktop.click.assert_called_with(self.source, 276, 956, activate=False)

    def test_portal_exit_rejects_conflicting_full_frame_buttons(self):
        session = self.portal_leave_fixture(main_hover=(5,), exit_buttons=("退出", "取消"),
                                            full_exit_buttons=("取消", "退出"))
        session.shutdown_game()
        session.event.assert_any_call("portal_exit_observed", verified=False)
        self.assertEqual(desktop.click.call_count, 3)

    def test_portal_exit_rejects_reversed_buttons(self):
        session = self.portal_leave_fixture(main_hover=(5,), exit_buttons=("取消", "退出"))
        session.shutdown_game()
        session.event.assert_any_call("portal_exit_observed", verified=False)
        self.assertEqual(desktop.click.call_count, 3)

    def test_portal_exit_reads_faint_buttons_and_recognizes_info_stem_as_icon_only(self):
        from PIL import Image

        session = self.portal_leave_fixture(main_hover=(5,), exit_buttons=("退出", "取消"), icon_text="的")
        session.shutdown_game()
        session.event.assert_any_call("portal_exit_observed", verified=True)
        self.assertEqual(desktop.click.call_count, 4)
        with Image.open(self.out / runner.output_lifecycle.CAPTURE_WORK / "portal2/portal-exit-choices.png") as region:
            self.assertEqual(region.getextrema(), (0, 255))

    def test_portal_exit_recognizes_the_tall_bracket_on_the_information_icon(self):
        rim = dict(text="〕", words=[dict(text="〕", x=302, y=775.5, width=11.5, height=38)])
        session = self.portal_leave_fixture(main_hover=(5,), exit_buttons=("退出", "取消"), exit_rim=rim)
        session.shutdown_game()
        session.event.assert_any_call("portal_exit_observed", verified=True)
        self.assertEqual(desktop.click.call_count, 4)

    def test_portal_exit_rejects_spurious_word_without_matching_info_symbol(self):
        session = self.portal_leave_fixture(main_hover=(5,), exit_buttons=("退出", "取消"),
                                            icon_text="的", draw_icon=False)
        session.shutdown_game()
        session.event.assert_any_call("portal_exit_observed", verified=False)
        self.assertEqual(desktop.click.call_count, 3)
        self.assertEqual(self.ocr.call_count, 7)

    def test_portal_exit_rejects_extra_warning_even_with_the_right_title(self):
        session = self.portal_leave_fixture(main_hover=(5,), exit_buttons=("退出", "取消"),
                                            exit_question="是否确定要离开此游戏？")
        session.shutdown_game()
        session.event.assert_any_call("portal_exit_observed", verified=False)
        self.assertEqual(desktop.click.call_count, 3)
        self.assertEqual(self.ocr.call_count, 7)

    def test_portal_main_blocks_adjacent_hover(self):
        session = self.portal_leave_fixture(main_hover=(4,))
        session.shutdown_game()
        self.assertEqual(desktop.click.call_count, 2)
        session.event.assert_any_call("portal_main_observed", label="portal-main-hover", selected="附加内容")

    def test_portal_main_aligns_deskewed_hover_to_bright_text(self):
        session = self.portal_leave_fixture(main_hover=(5,), hover_dy=14)
        session.shutdown_game()
        session.event.assert_any_call("portal_main_observed", label="portal-main-hover", selected="退出")
        desktop.click.assert_called_with(self.source, 528, 814, activate=False)
        self.assertEqual(Path(self.ocr.call_args_list[5].args[0][1]).name, "portal-main-hover-selected.png")

    def test_portal_main_rejects_changed_layout_even_when_exit_is_highlighted(self):
        session = self.portal_leave_fixture(main_hover=(5,), changed_row=2)
        session.shutdown_game()
        self.assertEqual(desktop.click.call_count, 2)
        self.assertEqual(self.ocr.call_count, 5)
        session.event.assert_any_call("portal_main_observed", label="portal-main-hover", selected=None)

    def test_portal_main_rejects_different_word_on_confirmed_hover(self):
        session = self.portal_leave_fixture(main_hover=(5,), hover_label="取消")
        session.shutdown_game()
        self.assertEqual(desktop.click.call_count, 2)
        session.event.assert_any_call("portal_main_observed", label="portal-main-hover", selected=None)

    def test_portal_main_rejects_background_highlight_in_only_one_strip(self):
        session = self.portal_leave_fixture(main_hover=(5,), short_band=True)
        session.shutdown_game()
        self.assertEqual(desktop.click.call_count, 2)
        session.event.assert_any_call("portal_main_observed", label="portal-main-hover", selected=None)

    def test_portal_main_blocks_multiple_highlights(self):
        session = self.portal_leave_fixture(main_hover=(4, 5))
        session.shutdown_game()
        self.assertEqual(desktop.click.call_count, 2)
        session.event.assert_any_call("portal_main_observed", label="portal-main-hover", selected=None)

    def test_portal_leave_refuses_reordered_choices(self):
        session = self.portal_leave_fixture(buttons=("取消", "退出"))
        session.shutdown_game()
        desktop.click.assert_called_once_with(self.source, 602, 768, activate=False)
        session.event.assert_any_call("portal_return_observed", verified=False)
        self.assertEqual(self.dda.call_count, 3)

    def test_portal_leave_accepts_only_the_dx9_no_msaa_prefix_on_the_protected_map(self):
        session = self.portal_leave_fixture()
        args = session.cfg["steam_args"]
        split = args.index("+save_disable")
        no_msaa = ["+mat_antialias", "1", "+mat_aaquality", "0"]

        def launch(prefix, game="portal2"):
            command = args[:split] + prefix + args[split:]
            runner.dump(self.out / "startup-pending.json", dict(direct_child=True, command=[str(self.exe), *command]))
            return dict(session.cfg, game=game, steam_args=command)

        for variant in (no_msaa[:-1] + ["1"], no_msaa[2:] + no_msaa[:2], no_msaa * 2, ["+load", "quick"] + no_msaa):
            with self.assertRaisesRegex(RuntimeError, "protected map launch"):
                steam_game.verify_portal_leave_scope(launch(variant), self.out)
        with self.assertRaisesRegex(RuntimeError, "protected map launch"):
            steam_game.verify_portal_leave_scope(launch(no_msaa, "portal2-vulkan"), self.out)

        session.cfg = launch(no_msaa)
        session.shutdown_game()
        session.event.assert_any_call("portal_leave_requested", pid=self.source["pid"], hwnd=self.source["hwnd"])
        steam_game.verify_portal_configs.assert_called_with(session.cfg, self.out, for_pause=True)

    def test_portal_leave_refuses_changed_save_policy_even_for_matching_launch_command(self):
        session = self.portal_leave_fixture()
        args = session.cfg["steam_args"]
        args[args.index("+save_disable") + 1] = "0"
        runner.dump(self.out / "startup-pending.json", dict(direct_child=True, command=[str(self.exe), *args]))
        session.shutdown_game()
        desktop.click.assert_called_once_with(self.source, 602, 768, activate=False)
        session.event.assert_any_call("portal_pause_unverified",
                                      reason="Portal 2 leave request is outside the protected map launch")

    def test_portal_pause_skips_unconfirmed_or_ambiguous_return_row(self):
        session, screen = self.portal_menu_fixture(hover=(2, 4))
        session.shutdown_game()
        desktop.park_cursor.assert_called_once()
        desktop.click.assert_not_called()
        path = self.out / runner.output_lifecycle.CAPTURE_REVIEW / "portal-pause.png"
        self.assertEqual(steam_game.portal_menu_target(path, screen, (1920, 1080))[0], "返回游戏")
        screen["lines"][-1]["words"][0]["y"] -= 56
        self.assertIsNone(steam_game.portal_menu_target(path, screen, (1920, 1080)))
        screen["lines"][-1]["words"][0]["y"] += 56
        screen["lines"][-1]["text"] = "保存游戏"
        self.ocr.return_value.stdout = json.dumps(screen).encode("utf-8")
        session.shutdown_game()
        desktop.park_cursor.assert_called_once()
        desktop.click.assert_not_called()

    def test_portal_pause_stale_frame_never_moves_or_clicks(self):
        session, _ = self.portal_menu_fixture()
        with patch.object(steam_game.time, "monotonic", side_effect=[1, 4.1]):
            session.shutdown_game()
        desktop.park_cursor.assert_not_called()
        desktop.click.assert_not_called()
        session.event.assert_any_call("portal_pause_unverified", reason="Portal 2 pause evidence is no longer current")

    def test_portal_pause_vulkan_rechecks_foreground_after_escape(self):
        session = self.portal_pause_fixture()
        session.cfg["game"] = "portal2-vulkan"
        desktop.require_foreground.side_effect = [None, RuntimeError("lost focus")]
        session.shutdown_game()
        desktop.key.assert_called_once_with(self.source, "ESC", seconds=.12, activate=False)
        self.dda.assert_not_called()
        desktop.close_owned_or_terminate.assert_called_once()
        self.assertEqual(session.status["safe_exit"], "normal_exit_confirmed")
        session.event.assert_any_call("portal_pause_unverified", reason="lost focus")

    def test_portal_pause_skips_input_on_failed_capture_recovery_or_unverified_identity(self):
        session = self.portal_pause_fixture()
        for field in ("portal_map", "portal_configs", "hdr_region"):
            with patch.dict(session.cfg, {field: None}):
                session.shutdown_game()
        with patch.dict(session.status, capture_hold="failed"):
            session.shutdown_game()
        session.automation_input_blocked = True
        session.shutdown_game()
        session.automation_input_blocked = False
        desktop._same_handle.return_value = False
        session.shutdown_game()
        desktop._same_handle.return_value = True
        steam_game.verify_portal_configs.side_effect = RuntimeError("changed")
        session.shutdown_game()
        desktop.key.assert_not_called()
        self.dda.assert_not_called()
        desktop.capture.assert_not_called()
        session.activate.assert_not_called()
        session.event.assert_any_call("portal_pause_unverified", reason="changed")

    def test_crysis_only_customizes_the_new_game_environment(self):
        self.legacy_files()
        from test_bridge_deploy import image
        image(self.exe.with_name("Crysis.exe"), x86=True, dll=False)
        worker = dict(os.environ)
        worker.pop("__COMPAT_LAYER", None)
        with patch.object(os, "environ", worker):
            for key in ("crysis-dx9", "crysis-dx10", "crysis64-dx9", "crysis64-dx10"):
                with self.subTest(game=key):
                    self.args.game = key
                    self.args.crysis_compatibility = None
                    original = steam_game.resolve_target(self.args, location=self.location)
                    self.assertNotIn("crysis_compatibility", original)
                    self.assertNotIn("__COMPAT_LAYER", steam_game.child_environment(original))
                    self.args.crysis_compatibility = "WIN8RTM"
                    cfg = steam_game.resolve_target(self.args, location=self.location)
                    self.assertEqual(cfg, dict(original, crysis_compatibility="WIN8RTM"))
                    child = steam_game.child_environment(cfg)
                    self.assertEqual(child["__COMPAT_LAYER"], "WIN8RTM")
                    self.assertEqual((child["SteamAppId"], child["SteamGameId"]), ("17300", "17300"))
                    self.args.crysis_compatibility = "VISTASP2"
                    vista = steam_game.resolve_target(self.args, location=self.location)
                    self.assertEqual(steam_game.child_environment(vista)["__COMPAT_LAYER"], "VISTASP2")
                    self.assertNotIn("__COMPAT_LAYER", worker)

    def test_crysis_rejects_nonempty_inherited_layer_before_and_after_preflight(self):
        self.legacy_files()
        self.args.game = "crysis-dx9"
        self.args.crysis_compatibility = "WIN8RTM"
        with patch.object(os, "environ", dict(os.environ, __COMPAT_LAYER="")):
            cfg = steam_game.resolve_target(self.args, location=self.location)
            self.assertEqual(steam_game.child_environment(cfg)["__COMPAT_LAYER"], "WIN8RTM")
            self.assertEqual(os.environ["__COMPAT_LAYER"], "")
            for layer in ("WIN8RTM", "HIGHDPIAWARE", " "):
                os.environ["__COMPAT_LAYER"] = layer
                with self.assertRaisesRegex(ValueError, "__COMPAT_LAYER"):
                    steam_game.validate_target(self.args)
                with self.assertRaisesRegex(ValueError, "__COMPAT_LAYER"):
                    steam_game.child_environment(cfg)
                inherited = steam_game.child_environment(dict(cfg, crysis_compatibility=None))
                self.assertEqual(inherited["__COMPAT_LAYER"], layer)
                self.assertEqual(os.environ["__COMPAT_LAYER"], layer)

    def test_crysis_refuses_other_launches_recovery_and_arbitrary_layers(self):
        self.legacy_files()
        self.args.crysis_compatibility = "WIN8RTM"
        with self.assertRaisesRegex(ValueError, "crysis-compatibility"):
            steam_game.validate_target(self.args)
        self.args.game, self.args.recover_bridge = "crysis64-dx10", True
        with self.assertRaisesRegex(ValueError, "crysis-compatibility"):
            steam_game.validate_target(self.args)
        cfg = dict(game="crysis-dx10", app_id="17300", direct_steam_environment=True, crysis_compatibility="WIN8RTM")
        for change in (dict(game="portal2"), dict(app_id="620"), dict(direct_steam_environment=False),
                       dict(crysis_compatibility="WIN7RTM")):
            with self.assertRaisesRegex(ValueError, "crysis-compatibility"):
                steam_game.child_environment(cfg | change)

    def test_crysis64_uses_native_x64_frontend_and_excludes_x86_stub(self):
        self.legacy_files()
        from test_bridge_deploy import image
        image(self.exe.with_name("Crysis.exe"), x86=True, dll=False)
        self.args.game = "crysis64-dx9"
        cfg = steam_game.resolve_target(self.args, location=self.location)
        self.assertEqual(cfg["required_module"], carrier_guard.BRIDGE)
        self.assertEqual(cfg["carrier"]["source_bits"], 64)
        self.assertIn(str(self.exe.parent / "Bin64/Crysis.exe"), cfg["restore_wait_executables"])
        self.assertEqual(steam_game.PROFILES[self.args.game]["exe"], "Bin64/Crysis64.exe")
        self.args.game = "crysis64-dx10"
        self.args.windowed = False
        cfg = steam_game.resolve_target(self.args, location=self.location)
        self.assertEqual(cfg["steam_args"], [])
        self.assertEqual(cfg["crysis_launcher"]["path"], str(self.exe.with_name("Crysis.exe")))
        self.assertIn(cfg["crysis_launcher"]["path"], cfg["lock_files"])
        self.args.crysis_float_exceptions_off = True
        cfg = steam_game.resolve_target(self.args, location=self.location)
        self.assertEqual(cfg["steam_args"], ["+sys_float_exceptions", "0"])
        self.args.game = "crysis-dx9"
        cfg = steam_game.resolve_target(self.args, location=self.location)
        self.assertEqual(cfg["steam_args"], ["-dx9", "+sys_float_exceptions", "0"])
        self.args.game = "portal2"
        with self.assertRaisesRegex(ValueError, "only available for Crysis"):
            steam_game.validate_target(self.args)

    def test_crysis_launcher_keeps_only_exact_child_handle_and_rejects_ambiguous_parent_and_timeout(self):
        stub = Mock(pid=111, _handle=11)
        cfg = dict(executable=str(self.exe), crysis_launcher=dict(path="Crysis.exe", sha256="mock"),
                   crysis_float_exceptions_off=True)
        row = dict(ProcessId=222, ParentProcessId=111, ExecutablePath=str(self.exe),
                   CommandLine='"Crysis64.exe" +sys_float_exceptions 0')
        leaf = Mock(pid=222, _handle=22)
        leaf.poll.return_value = None
        self.inventory.return_value = [row]
        def times(handle):
            return (1100, 1300, 0, 0) if handle == 11 else (1200, 0, 0, 0)

        with (patch.object(desktop, "_process_times", side_effect=times),
              patch.object(desktop, "_path", side_effect=lambda h: str(self.exe) if h == 22 else "Crysis.exe"),
              patch.object(steam_game, "CrysisProcess", return_value=leaf) as create,
              patch.object(runner, "steam_launch_parent", return_value=(row, dict(created=1200))) as rebind):
            self.assertIs(steam_game.crysis_handoff(cfg, self.out, stub, 1000, 2 ** 63), leaf)
            receipt = json.loads((self.out / "crysis-launcher.json").read_text())
            self.assertEqual((receipt["pid"], receipt["child_pid"], receipt["child_created"]), (111, 222, 1200))
            self.assertTrue(receipt["float_exceptions_off_in_child_argv"])
            self.assertNotIn("CommandLine", receipt)
            with self.assertRaisesRegex(RuntimeError, "protected request"):
                steam_game.crysis_handoff(cfg, self.out, stub, 1150, 2 ** 63)
            for invalid in ([row, row], [dict(row, ParentProcessId=123)], [dict(row, ExecutablePath="other.exe")]):
                self.inventory.return_value = invalid
                with self.assertRaisesRegex(RuntimeError, "ambiguous"):
                    steam_game.crysis_handoff(cfg, self.out, stub, 1000, 2 ** 63)
            create.assert_called_once_with(222)
            self.inventory.return_value = [row]
            rebind.return_value = (row, dict(created=1201))
            with self.assertRaisesRegex(RuntimeError, "retained handle"):
                steam_game.crysis_handoff(cfg, self.out, stub, 1000, 2 ** 63)
            leaf.close.assert_called_once()
            with self.assertRaisesRegex(TimeoutError, "deadline"):
                steam_game.crysis_handoff(cfg, self.out, stub, 1000, 0)

    def test_crysis_stub_exit_never_masks_renderers_nonzero_status(self):
        session = steam_game.SteamSession.__new__(steam_game.SteamSession)
        session.cfg = dict(self.cfg, direct_steam_environment=True, bridge_root=str(self.root))
        session.out, session.window, session.status = self.out, self.source, {}
        session.automation_input_blocked, session.event = False, Mock()
        session.crysis_stub = Mock()
        session.crysis_stub.wait.return_value = 1
        child = session.steam_game_child = Mock(spec=steam_game.CrysisProcess, pid=self.source["pid"],
                                               returncode=0xc000008f, _handle=11)
        child.poll.return_value = child.returncode
        with (patch.object(desktop, "close_owned_or_terminate", return_value="normal_exit_confirmed"),
              patch.object(desktop, "_process_times", return_value=(self.source["created"], 2 ** 63, 0, 0)),
              self.assertRaisesRegex(RuntimeError, "game_exit_nonzero")):
            session.shutdown()
        self.assertEqual(session.status["game_exit_code_hex"], "0xC000008F")
        self.assertEqual(session.status["crysis_launcher_exit_code"], 1)
        self.assertEqual(session.status["crysis_launcher_handoff"], "verified")
        child.close.assert_called_once()

    def test_crysis_renderer_handle_wait_and_nonzero_exit(self):
        with (patch.object(desktop.k, "OpenProcess", return_value=42),
              patch.object(desktop.k, "CloseHandle") as close,
              patch.object(desktop, "_running", side_effect=[True, False]),
              patch.object(desktop, "_wait_exit", side_effect=[False, True]),
              patch.object(steam_game._winapi, "GetExitCodeProcess", return_value=0xc000008f)):
            child = steam_game.CrysisProcess(50)
            self.assertIsNone(child.poll())
            with self.assertRaises(subprocess.TimeoutExpired):
                child.wait(1)
            self.assertEqual(child.wait(1), 0xc000008f)
            child.close()
            close.assert_called_once_with(42)

    def test_crysis_native_logs_restore_only_exact_new_rotation_and_guard_older_logs(self):
        self.legacy_files()
        self.args.game = "crysis-dx9"
        base = self.exe.parent
        history = base / "LogBackups"
        history.mkdir()
        old = history / "unrelated.log"
        old.write_bytes(b"keep")
        game, ai, signals = base / "Game.log", base / "AILog.log", base / "AISignals.csv"
        suffix = " Build(6156) Date(26 Dec 2026) Time(11 21 42)"
        original = f'BackupNameAttachment="{suffix}"  -- used by backup system\noriginal'.encode()
        game.write_bytes(original)
        ai.write_bytes(b"old")
        written = game.stat().st_mtime_ns
        rotation = history / ("Game" + suffix + ".log")
        cfg = steam_game.resolve_target(self.args, location=self.location)
        self.assertEqual(cfg["crysis_logs"]["rotation"], str(rotation))
        self.assertIn(str(old), cfg["lock_files"])
        with runner.protected_game_run(cfg, self.out, runner.protected_game_files(cfg)):
            with self.assertRaises(PermissionError):
                old.write_bytes(b"changed")
            runner.dump(self.out / "owned-process.json", self.source)
            runner.dump(self.out / "steam-direct-exit.json", dict(identity=self.source, exited=2 ** 63, exit_code=1))
            rotation.write_bytes(original)
            os.utime(rotation, ns=(written, written))
            game.write_bytes(b'BackupNameAttachment=" Build(6156) Date(26 Dec 2026) Time(11 22 09)"\nfresh')
            ai.write_bytes(b"")
            signals.write_bytes(b"")
            (history / "outside.log").write_bytes(b"unowned")
        self.assertEqual(game.read_bytes(), original)
        self.assertEqual(game.stat().st_mtime_ns, written)
        self.assertEqual(ai.read_bytes(), b"old")
        self.assertFalse(signals.exists())
        self.assertFalse(rotation.exists())
        self.assertEqual(old.read_bytes(), b"keep")
        self.assertEqual((history / "outside.log").read_bytes(), b"unowned")
        after = json.loads((self.out / "crysis-logs/after.json").read_text())
        self.assertTrue(all(row["restored"] for row in after))
        self.assertTrue(any(row.get("observed_sha256") == runner.sha(game) for row in after))

    def test_crysis_uncertain_rotation_is_not_deleted_or_overwritten(self):
        self.legacy_files()
        self.args.game = "crysis-dx10"
        history = self.exe.parent / "LogBackups"
        history.mkdir()
        (self.exe.parent / "Game.log").write_bytes(
            b'BackupNameAttachment=" Build(6156) Date(26 Dec 2026) Time(11 22 09)"\nold')
        cfg = steam_game.resolve_target(self.args, location=self.location)
        backup = Path(cfg["crysis_logs"]["rotation"])
        with self.assertRaisesRegex(RuntimeError, "Ambiguous Crysis"):
            with runner.protected_game_run(cfg, self.out, runner.protected_game_files(cfg)):
                runner.dump(self.out / "owned-process.json", self.source)
                runner.dump(self.out / "steam-direct-exit.json", dict(identity=self.source, exited=2 ** 63, exit_code=0))
                backup.write_bytes(b"concurrent writer")
        self.assertEqual(backup.read_bytes(), b"concurrent writer")

    def test_crysis_late_writer_after_attribution_keeps_its_file_and_post_run_backup(self):
        import guard
        self.legacy_files()
        self.args.game = "crysis-dx9"
        cfg = steam_game.resolve_target(self.args, location=self.location)
        late = self.exe.parent / "AILog.log"
        restore = guard._restore_config

        def write_after_check(entry, *args):
            if Path(entry["path"]) == late:
                late.write_bytes(b"late concurrent changes")
            return restore(entry, *args)

        with (patch.object(guard, "_restore_config", side_effect=write_after_check),
              self.assertRaisesRegex(RuntimeError, "recovery incomplete")):
            with runner.protected_game_run(cfg, self.out, runner.protected_game_files(cfg)):
                pass
        self.assertEqual(late.read_bytes(), b"late concurrent changes")
        after = json.loads((self.out / "crysis-logs/after.json").read_text())
        item = next(row for row in after if Path(row["path"]) == late)
        self.assertIn("after attribution", item["error"])
        self.assertEqual(Path(item["observed_backup_path"]).read_bytes(), late.read_bytes())

    def test_control_modes_distinguish_native_reshade_and_bridge(self):
        self.legacy_files()
        self.args.game = "just-cause-2"
        self.args.candidate_dir = self.base / "absent"
        self.front.unlink()
        system = Path(os.environ["WINDIR"]) / "SysWOW64"
        self.source_paths[:] = [self.exe, system / "d3d10.dll", system / "dxgi.dll"]
        for mode in ("native", "reshade-only"):
            runner.dump(self.root / "bridge-inputs.json", dict(control=mode))
            cfg = steam_game.resolve_target(self.args, location=self.location)
            self.assertNotIn("carrier", cfg)
            self.assertIsNone(cfg["required_module"])
            if mode == "reshade-only":
                proxy = self.exe.with_name("dxgi.dll")
                self.source_paths.append(proxy)
                self.log.write_text(self.header.replace(str(self.host), str(proxy)), encoding="utf8")
            with (patch.object(carrier_guard.time, "monotonic", side_effect=[0, 1, 1, 1, 4, 4]),
                  patch.object(carrier_guard.time, "sleep")):
                result = carrier_guard.verify_control(cfg, self.source, self.out)
            self.assertEqual(result, mode + "_graphics_modules_confirmed")
            self.source_paths.append(self.front)
            with self.assertRaisesRegex(RuntimeError, "Unexpected local"):
                carrier_guard.verify_control(cfg, self.source, self.out)
            self.source_paths.pop()

    def test_portal_bin_proxy_and_failure_diagnostics_do_not_capture_unrelated_images(self):
        self.legacy_files()
        self.host.unlink()
        self.host = self.exe.parent / "bin/d3d9.dll"
        self.host.parent.mkdir()
        self.host.write_bytes(b"bin proxy")
        runner.dump(self.root / "bridge-inputs.json", dict(portalBinProxy=True))
        cfg = steam_game.resolve_target(self.args, location=self.location)
        self.assertEqual(cfg["carrier"]["source_host"], str(self.host))
        watch = carrier_guard.Carrier(cfg, self.source, self.out)
        self.addCleanup(watch.close)
        self.log.unlink()
        native = Path(os.environ["WINDIR"]) / "SysWOW64/d3d9.dll"
        self.source_paths[:] = [native, self.root / "unrelated.dll", self.host.parent / "shaderapidx9.dll"]
        with patch.object(carrier_guard.time, "monotonic", side_effect=[0, 14]):
            with self.assertRaisesRegex(TimeoutError, "matching carrier"):
                watch.bind()
        report = json.loads((self.out / "carrier-bind-failure.json").read_text(encoding="utf8"))
        self.assertEqual(report["source"]["modules"], [str(native), str(self.host.parent / "shaderapidx9.dll")])
        self.assertEqual(report["source"]["identity"], self.source)
        self.assertTrue(report["source"]["same_window"])
        self.assertFalse(any(row["mapped"] for row in report["source"]["expected"]))
        self.assertEqual(report["source_log"], dict(path=str(self.log), exists=False))
        self.assertIsNone(report["carrier"]["identity"])

    def test_direct_monitor_exit_proves_batman_files_after_worker_termination(self):
        cfg = self.batman_templates()
        documents = self.base / "user"
        steam_game.batman_settings(cfg, documents)
        generated = documents / "Config/BmEngine.ini"
        owner = self.source | dict(termination_authorized=True)
        runner.dump(self.out / "startup-pending.json", dict(direct_child=True))
        runner.dump(self.out / "owned-process.json", owner)
        with (patch.object(desktop.k, "OpenProcess", return_value=9),
              patch.object(desktop.k, "GetProcessId", return_value=owner["pid"]) as pid,
              patch.object(desktop, "_same_handle", return_value=True),
              patch.object(desktop, "_wait_exit", return_value=False) as signaled,
              patch.object(desktop, "_process_times") as times,
              patch.object(steam_game._winapi, "GetExitCodeProcess", return_value=1),
              steam_game.protected_batman_settings(cfg, self.out, Mock()),
              ExitStack() as handles):
            witness = runner.DirectSteamExit(cfg, self.out, handles)
            # kernel32 is shared with the file guard. Mock only the game
            # process release; the guard's real temporary-file handles close.
            with patch.object(desktop.k, "CloseHandle") as release:
                witness.bind(owner | dict(hwnd=0))
            witness.bind(owner)
            generated.write_bytes(b"[Test]\r\n")
            end = generated.stat().st_mtime_ns // 100 + steam_game.FILETIME_EPOCH
            with self.assertRaisesRegex(RuntimeError, "not signaled"):
                witness.publish(owner)
            signaled.return_value = True
            with self.assertRaisesRegex(RuntimeError, "differs"):
                witness.publish(owner | dict(pid=88))
            for invalid_pid, invalid_created, invalid_exit in ((89, owner["created"], end),
                                                             (owner["pid"], 888, end),
                                                             (owner["pid"], owner["created"], 0)):
                pid.return_value = invalid_pid
                times.return_value = (invalid_created, invalid_exit, 0, 0)
                with self.assertRaisesRegex(RuntimeError, "Invalid Steam game exit lifetime"):
                    witness.publish(owner)
            self.assertFalse((self.out / "steam-direct-exit.json").exists())
            times.return_value = (owner["created"], end, 0, 0)
            self.assertTrue(witness.publish(owner))
            self.assertFalse(witness.publish(owner))
        self.assertFalse(generated.exists())
        release.assert_called_once_with(9)
        self.assertTrue(all(item["restored"] for item in json.loads(
            (self.out / "batman-settings/after.json").read_text())))

    def test_direct_startup_deadline_retires_only_after_original_child_exit(self):
        session = steam_game.SteamSession.__new__(steam_game.SteamSession)
        session.cfg = dict(self.cfg, direct_steam_environment=True, bridge_root=str(self.root))
        session.out, session.window, session.status = self.out, self.source, {}
        session.automation_input_blocked, session.event, session.prepared_controller = False, Mock(), None
        session.steam_game_child = Mock(pid=self.source["pid"], returncode=1, _handle=100)
        session.steam_game_child.poll.return_value = 1
        pending = self.out / "startup-pending.json"
        runner.dump(pending, dict(direct_child=True, deadline=10))
        with (patch.object(desktop, "window_alive", return_value=False),
              patch.object(desktop, "_process_times", return_value=(self.source["created"], 2 ** 63, 0, 0))):
            self.assertEqual(runner.pending_startup_deadline(self.out, self.source), 10)
            with (patch.object(desktop, "close_owned_or_terminate", return_value="owned_process_terminated"),
                  self.assertRaisesRegex(RuntimeError, "No normal game exit")):
                session.shutdown()
            self.assertIsNone(runner.pending_startup_deadline(self.out, self.source))
            self.assertEqual(runner.pending_startup_deadline(self.out, dict(self.source, pid=999)), 10)
            runner.dump(pending, dict(nonce="-Steam", deadline=10))
            self.assertEqual(runner.pending_startup_deadline(self.out, self.source), 10)

    def test_direct_exit_requires_zero_code_and_same_handle_even_after_wm_close(self):
        for code, born, expected in ((0, 0, "normal_exit_confirmed"), (0xc000008f, 0, "game_exit_nonzero"),
                                     (0xc000000d, 0, "game_exit_nonzero"), (0, 1, "direct_exit_unverified")):
            with self.subTest(code=code, born=born):
                session = steam_game.SteamSession.__new__(steam_game.SteamSession)
                session.cfg = dict(self.cfg, direct_steam_environment=True, bridge_root=str(self.root))
                session.out, session.window, session.status = self.out, self.source, {}
                session.automation_input_blocked, session.event = False, Mock()
                session.steam_game_child = Mock(pid=self.source["pid"], returncode=code, _handle=111)
                session.steam_game_child.poll.return_value = code
                with (patch.object(desktop, "close_owned_or_terminate", return_value="normal_exit_confirmed"),
                      patch.object(desktop, "_process_times", return_value=(self.source["created"] + born, 2 ** 63, 0, 0))):
                    if born or code:
                        with self.assertRaisesRegex(RuntimeError, expected):
                            session.shutdown()
                    else:
                        session.shutdown()
                self.assertEqual(session.status["safe_exit"], expected)
                if not born:
                    self.assertEqual(session.status["game_exit_code_hex"], f"0x{code:08X}")
                    self.assertEqual(json.loads((self.out / "steam-direct-exit.json").read_text())["exit_code"], code)

    def test_legacy_scene_arguments_and_file_ownership(self):
        self.legacy_files()
        cloud = self.base / "userdata/1234"
        portal_cfg = cloud / "620/remote/cfg/config.cfg"
        portal_save = self.exe.parent / "portal2/SAVE/1234/before.sav"
        portal_metadata = portal_save.with_name("steam_autocloud.vdf")
        jc_save = cloud / "8190/remote/JustCause2Save00.sav"
        tomb_profile = cloud / "203160/remote/profile.dat"
        tomb_save = self.base / "Tomb Raider/player/save1.dat"
        demo = self.exe.parent / "Game/Levels/island/benchmark_gpu.tmd"
        for path in (portal_cfg, portal_save, portal_metadata, jc_save, tomb_profile, tomb_save,
                     demo, self.exe.parent / "Game/Config/benchmark_gpu.cfg"):
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"protected")
        cfg = steam_game.resolve_target(self.args, location=self.location)
        self.assertIn(str(portal_cfg), cfg["restorable_files"])
        self.assertIn(str(portal_save), cfg["lock_files"])
        self.assertIn(str(portal_metadata), cfg["snapshot_files"])
        self.args.game = "just-cause-2"
        cfg = steam_game.resolve_target(self.args, location=self.location)
        self.assertEqual(cfg["steam_args"], ["/windowed"])
        self.assertIn(str(jc_save), cfg["lock_files"])
        self.assertNotIn(str(portal_save), cfg["lock_files"])
        self.args.game, self.args.scene = "tomb-raider-2013", "benchmark"
        cfg = steam_game.resolve_target(self.args, location=self.location)
        self.assertEqual(cfg["steam_args"], [])
        self.assertTrue(cfg["benchmark_loop"]["windowed"])
        self.assertIn(str(tomb_profile), cfg["restorable_files"])
        self.assertIn(str(tomb_save), cfg["lock_files"])
        self.args.scene = "gpu-benchmark"
        for api in ("dx9", "dx10"):
            self.args.game = "crysis-" + api
            cfg = steam_game.resolve_target(self.args, location=self.location)
            self.assertIn(str(demo), cfg["lock_files"])
            self.assertEqual(cfg["steam_args"][0], "-" + api)
            self.assertEqual(cfg["steam_args"][-4:], ["+map", "island", "+exec", "benchmark_gpu"])
            self.assertEqual(cfg["carrier"]["api"], api)

    def test_only_current_trace_delta_and_redirected_source_log_are_frozen(self):
        self.legacy_files()
        trace = self.output / "NR-Nexus-Bridge.jsonl"
        trace.write_bytes(b"old\n")
        cfg = steam_game.resolve_target(self.args, location=self.location)
        trace.write_bytes(b"old\nnew\n")
        initial, final = self.out / "logs", self.out / "final-logs"
        runner.freeze_logs(cfg, initial)
        runner.freeze_logs(cfg, final)
        relative = Path("NR-Nexus-Carrier") / trace.name
        self.assertFalse((initial / relative).exists())
        self.assertEqual((final / relative).read_bytes(), b"new\n")
        self.assertEqual((final / "ReShade.log").read_bytes(), self.log.read_bytes())
        trace.write_bytes(b"new\nnew\n")
        other = self.base / "final-logs"
        runner.freeze_logs(cfg, other)
        self.assertFalse((other / relative).exists())
        report = json.loads((other / relative.parent / "files.json").read_text(encoding="utf8"))
        self.assertIn(dict(name=trace.name, error="append_prefix_unconfirmed"), report)

    def test_changed_candidate_and_preexisting_child_are_rejected(self):
        with self.assertRaisesRegex(RuntimeError, "Existing carrier"):
            steam_game.resolve_target(self.args)
        self.inventory.return_value = []
        self.addon.write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "candidate is not installed"):
            steam_game.resolve_target(self.args)
        with self.assertRaisesRegex(ValueError, "changed before protected launch"):
            with runner.protected_game_run(self.cfg, self.out, runner.protected_game_files(self.cfg)):
                self.fail("Changed binary must fail before launch")

    def test_rejects_external_base_and_conflicting_native_mode(self):
        self.inventory.return_value = []
        self.args.native_game_control = True
        with self.assertRaisesRegex(ValueError, "standalone"):
            steam_game.resolve_target(self.args)
        self.args.native_game_control = False
        (self.output / "ReShade.ini").write_text("[INSTALL]\nBasePath=..", encoding="utf8")
        with self.assertRaisesRegex(ValueError, "in-place"):
            steam_game.resolve_target(self.args)

    def test_existing_vulkan_layer_is_queried_and_sealed_without_installing(self):
        self.inventory.return_value = []
        cfg = dict(self.cfg, game="bg3-vulkan", lock_files=[str(self.front)], restorable_files=[])
        layer = SimpleNamespace(stdout=json.dumps({"Path": str(self.layer)}).encode("utf8"))
        with patch.object(carrier_guard.subprocess, "run", return_value=layer) as run:
            carrier_guard.configure(cfg, steam_game.MODULES)
        self.assertIn("Find-NexusVulkanHost", run.call_args.args[0][-1])
        self.assertEqual(cfg["carrier"]["source_host"], str(self.layer))
        self.assertIn(str(self.layer), cfg["lock_files"])
        self.assertNotIn(str(self.host), cfg["lock_files"])
        self.assertEqual(cfg["carrier"]["api"], "vulkan")

    def test_source_announcement_is_bound_to_fresh_game_and_correct_api(self):
        marker = lambda: carrier_guard.source_marker(self.cfg["carrier"], self.source)
        self.assertEqual(marker(), (308, 9))
        self.log.write_text(self.header + self.marker.rstrip() + " route=direct bits=64\n" +
                            ("Late effect log.\n" * 65536), encoding="utf8")
        self.assertEqual(marker(), (308, 9))
        for wrong in (self.header.replace("game.exe", "other.exe") + self.marker,
                      self.header + self.marker.replace("104", "106"), self.header + self.marker.rstrip(),
                      self.header + self.marker.replace("46", "48")):
            self.log.write_text(wrong, encoding="utf8")
            self.assertIsNone(marker())
        self.log.write_text(self.header + self.marker + self.marker.replace("dx11", "dx12"), encoding="utf8")
        with self.assertRaisesRegex(RuntimeError, "source API"):
            marker()
        os.utime(self.log, (1, 1))
        self.assertIsNone(marker())

    def test_opt_in_source_alias_requires_one_exact_pair_and_never_opens_reported_paths(self):
        root = self.base / "alias"
        alias = (root / self.host.name, root / self.exe.name)
        other = self.base / "other"
        policy = self.cfg["carrier"]
        self.log.write_text(f"ReShade loaded from '{alias[0]}' into '{alias[1]}'\n" + self.marker)
        self.assertIsNone(carrier_guard.source_marker(policy, self.source))
        self.assertEqual(carrier_guard.source_marker(policy, self.source, source_alias=alias), (308, 9))
        self.source_paths[2] = alias[0]
        with ExitStack() as lifetime, self.assertRaisesRegex(RuntimeError, "path or hash"):
            self.watch._bind_announced((308, 9), lifetime)
        with ExitStack() as lifetime:
            self.assertTrue(self.watch._bind_announced((308, 9), lifetime, source_alias=alias))
        result = json.loads((self.out / "carrier-process.json").read_text())
        self.assertTrue(result["source_alias"]["host_mapped"])
        self.assertEqual(result["source_modules"][str(self.host)], runner.sha(self.host))
        self.assertFalse(root.exists())
        for host, exe in ((self.host, alias[1]), (alias[0], self.exe), (other / self.host.name, other / self.exe.name)):
            self.log.write_text(f"ReShade loaded from '{host}' into '{exe}'\n" + self.marker)
            self.assertIsNone(carrier_guard.source_marker(policy, self.source, source_alias=alias))
        for pair in ((self.host.name, self.exe.name), (alias[0], other / self.exe.name),
                     (root / "wrong.dll", alias[1]), (root / ".." / self.host.name, root / ".." / self.exe.name)):
            with self.assertRaisesRegex(ValueError, "source image pair"):
                carrier_guard.source_marker(policy, self.source, source_alias=pair)

    def test_source_alias_does_not_admit_foreign_duplicate_changed_or_child_images(self):
        alias = (self.base / "alias" / self.host.name, self.base / "alias" / self.exe.name)
        for image in (self.base / "other" / self.host.name, alias[0]):
            self.source_paths.append(image)
            with ExitStack() as lifetime, self.assertRaisesRegex(RuntimeError, "path or hash"):
                self.watch._bind_announced((308, 9), lifetime, source_alias=alias)
            self.source_paths.pop()
        self.source_paths[2] = alias[0]
        self.child_paths[2] = alias[0]
        with ExitStack() as lifetime, self.assertRaisesRegex(RuntimeError, "path or hash"):
            self.watch._bind_announced((308, 9), lifetime, source_alias=alias)
        self.child_paths[2] = self.proxy
        self.host.write_bytes(b"changed")
        with ExitStack() as lifetime, self.assertRaisesRegex(RuntimeError, "path or hash"):
            self.watch._bind_announced((308, 9), lifetime, source_alias=alias)

    def test_worker_verifies_source_api_before_recording_checkpoint(self):
        session = steam_game.SteamSession.__new__(steam_game.SteamSession)
        session.cfg = dict(self.cfg, steam_scene="continue", reference_dir=".", steam_args=["-dx11"],
                           capture_script="test.py", capture_hold_seconds=10)
        session.out, session.window, session.status = self.out, self.source, {}
        session.activate, session.capture_hold = Mock(), Mock()
        with (patch.object(steam_game.bridge_curse_scene, "load_references"),
              patch.object(steam_game.bridge_curse_scene, "navigate", return_value={}),
              patch.object(steam_game.bridge_curse_scene, "present_api") as direct_probe):
            session.smoke()
        self.addCleanup(session.carrier.close)
        direct_probe.assert_not_called()
        session.capture_hold.assert_called_once()
        scene = json.loads((self.out / "scene.json").read_text(encoding="utf8"))
        self.assertEqual(scene["api"], "d3d11")
        self.assertEqual(scene["api"], scene["expected_api"])
        self.assertEqual(session.status["carrier"]["pid"], self.row["ProcessId"])

    def test_carrier_startup_retries_one_invalid_module_handle_without_skipping_verification(self):
        for errors in ([ctypes.WinError(6), ctypes.WinError(6)], [ctypes.WinError(5)]):
            with (patch.object(desktop, "modules", side_effect=[self.source_paths, *errors]),
                  ExitStack() as lifetime, self.assertRaises(OSError) as failure):
                self.watch._bind_announced((308, 9), lifetime)
            self.assertIs(failure.exception, errors[-1])

        with (patch.object(desktop, "modules", side_effect=[self.source_paths, ctypes.WinError(6),
                                                           [*self.child_paths, self.front]]),
              ExitStack() as lifetime, self.assertRaisesRegex(RuntimeError, "wrong process")):
            self.watch._bind_announced((308, 9), lifetime)

        with patch.object(desktop, "modules", side_effect=[self.source_paths, ctypes.WinError(6),
                                                          self.child_paths]) as modules:
            self.watch.bind()
        self.assertEqual(modules.call_args_list[1], modules.call_args_list[2])
        self.assertEqual(self.watch.identity["pid"], 308)
        self.assertTrue((self.out / "carrier-process.json").is_file())

    def test_startup_retires_original_child_only_when_its_handle_signals_exit(self):
        self.times.side_effect = [(101 + self.source["created"], 0), (101 + self.source["created"], 123)]
        with (patch.object(desktop, "modules", side_effect=[self.source_paths, OSError("unloaded")]),
              ExitStack() as lifetime):
            self.assertFalse(self.watch._bind_announced((308, 9), lifetime))
        self.close_handle.assert_called_once()
        self.times.side_effect = None
        with (patch.object(desktop, "modules", side_effect=[self.source_paths, OSError("not unloaded")]),
              self.assertRaisesRegex(OSError, "not unloaded")):
            self.watch.bind()

    def test_rejects_wrong_parent_path_birth_and_ambiguous_child(self):
        for patch_row in (dict(ParentProcessId=1000), dict(ExecutablePath=str(self.exe)), dict(CommandLine="child.exe"),
                          dict(ProcessId=309)):
            self.inventory.return_value = [self.row | patch_row]
            with self.assertRaisesRegex(RuntimeError, "identity mismatch"):
                self.watch.bind()
        self.inventory.return_value = [self.row, self.row]
        with self.assertRaisesRegex(RuntimeError, "Ambiguous"):
            self.watch.bind()
        self.inventory.return_value = [self.row]
        self.times.return_value = (self.source["created"] - 1, 0)
        with self.assertRaisesRegex(RuntimeError, "identity mismatch"):
            self.watch.bind()
        self.assertEqual(self.close_handle.call_count, 6)

    def test_dx10_source_component_must_be_locked_and_mapped_only_in_the_game(self):
        self.legacy_files()
        self.args.game = "just-cause-2"
        self.exe = self.exe.rename(self.exe.with_name("JustCause2.exe"))
        self.host = self.exe.with_name("dxgi.dll")
        self.source["path"] = str(self.exe)
        self.log.write_text(f"ReShade loaded from '{self.host}' into '{self.exe}'\n" +
                            self.marker.replace("dx9", "dx10"), encoding="utf8")
        adapter = self.root / "nexus-dx10.dll"
        relative = "bridge/DX10/x86/nexus-dx10.dll"
        adapter.write_bytes(b"DX10")
        candidate = self.build / relative
        candidate.parent.mkdir(parents=True)
        candidate.write_bytes(adapter.read_bytes())
        self.location = (self.base, self.exe.parent, self.exe, self.manifest, 1)
        with patch("bridge_deploy.source_components", return_value={adapter: relative}):
            cfg = steam_game.resolve_target(self.args, location=self.location)
        self.assertEqual(cfg["carrier"]["source_runtime"], [str(adapter)])
        self.assertEqual(cfg["carrier"]["hashes"][str(adapter)], runner.sha(adapter))
        self.inventory.return_value = [self.row]
        self.source_paths[:] = [self.exe, self.front, self.host]
        watch = carrier_guard.Carrier(cfg, self.source, self.out)
        self.addCleanup(watch.close)
        with ExitStack() as lifetime:
            self.assertFalse(watch._bind_announced((308, 9), lifetime))
        self.source_paths.append(adapter)
        self.child_paths.append(adapter)
        with self.assertRaisesRegex(RuntimeError, "wrong process"):
            watch.bind()
        self.child_paths.pop()
        with carrier_guard.fixed_inputs(cfg):
            with self.assertRaises(OSError):
                adapter.write_bytes(b"other")
            watch.bind()
        proof = json.loads((self.out / "carrier-process.json").read_text(encoding="utf8"))
        self.assertEqual(proof["source_modules"][str(adapter)], runner.sha(adapter))
        self.assertNotIn(str(adapter), proof["carrier_modules"])

    def test_rejects_unexpected_module_path_wrong_process_and_hash_drift(self):
        for collection, path in ((self.source_paths, self.addon), (self.child_paths, self.front),
                                 (self.child_paths, self.root / self.addon.name), (self.child_paths, self.host)):
            collection.append(path)
            with self.assertRaisesRegex(RuntimeError, "module"):
                self.watch.bind()
            collection.pop()
        self.proxy.write_bytes(b"modified")
        with self.assertRaisesRegex(RuntimeError, "hash mismatch"):
            self.watch.bind()

    def test_capture_keeps_game_identity_and_waits_for_actual_child_exit(self):
        self.watch.bind()
        proof = json.loads((self.out / "carrier-process.json").read_text(encoding="utf8"))
        self.assertEqual(proof["source"], self.source)
        self.assertEqual(proof["carrier"]["generation"], 9)
        self.assertCountEqual(proof["carrier_modules"], map(str, self.child_paths))
        session = steam_game.SteamSession.__new__(steam_game.SteamSession)
        session.cfg = dict(self.cfg, capture_hold_seconds=10, capture_script="test.py")
        session.out, session.window, session.carrier, session.status = self.out, self.source, self.watch, {}
        session.event = Mock()
        runner.dump(self.out / "capture-complete.json", dict(pid=104, completed=True))
        runner.dump(self.out / "capture-script-result.json", dict(pid=104, exit_code=0))
        with patch.object(desktop, "ensure_foreground", return_value={}) as foreground:
            session.capture_hold()
        foreground.assert_called_once_with(self.source)
        ready = json.loads((self.out / "capture-ready.json").read_text(encoding="utf8"))
        self.assertEqual(ready["identity"], self.source)
        self.assertEqual(ready["pid"], 104)
        self.assertEqual(ready["carrier"]["pid"], 308)
        self.close_handle.assert_not_called()
        with (patch.object(desktop, "wait_exit", return_value=True),
              patch.object(desktop, "ensure_foreground", return_value={})):
            with self.assertRaisesRegex(RuntimeError, "exit is unconfirmed"):
                self.watch.confirm_exit()
            self.times.return_value = (self.times.return_value[0], self.times.return_value[0] + 100)
            with self.assertRaisesRegex(RuntimeError, "changed during capture"):
                session.capture_hold()
            self.assertTrue(session.automation_input_blocked)
            self.watch.confirm_exit()
        self.assertTrue((self.out / "carrier-exit.json").is_file())
        self.watch.close()
        self.close_handle.assert_called_once()


if __name__ == "__main__":
    unittest.main()
