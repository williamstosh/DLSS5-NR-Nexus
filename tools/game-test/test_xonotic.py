"""Offline Xonotic guard tests. No game or desktop calls."""
from argparse import Namespace
from contextlib import ExitStack, nullcontext
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch
import zipfile

import xonotic as x

sys.path.insert(0, str(x.ROOT / "tools"))
from project_temp import project_temporary_directory


def fake_pe(path, bits):
    header = bytearray(128)
    header[:2] = b"MZ"
    struct.pack_into("<I", header, 60, 80)
    struct.pack_into("<4sH", header, 80, b"PE\0\0", 0x14c if bits == 32 else 0x8664)
    struct.pack_into("<HH", header, 102, 0x20, 0x10b if bits == 32 else 0x20b)
    path.write_bytes(header)


class RuntimeInventory(unittest.TestCase):
    def test_database_inputs_match_native_fixture(self):
        candidate = Path(self.enterContext(project_temporary_directory()))
        lock = json.loads((x.ROOT / "host/nvidia-vfg-lock.json").read_text(encoding="utf-8-sig"))
        for name in [x.ADDON, "bridge/" + x.carrier_guard.BRIDGE, "bridge/nexus-carrier.exe",
                     "NR-Nexus/nexus-temporal.dll", "NR-Nexus/nvngx_dlssnr.dll",
                     *("NR-Nexus/nvidia-vfg/nvvfx/libs/" + dll for dll in lock["runtime"])]:
            (candidate / name).parent.mkdir(parents=True, exist_ok=True)
            fake_pe(candidate / name, 64)
        self.enterContext(patch.object(x, "host_paths", return_value=(candidate / x.ADDON,) * 2))
        gameinput_artifacts = set()
        for arch, bits in (("x86", 32), ("x64", 64)):
            for name in ("GameInputRawInputProxy.exe", "GameInputRedist.dll"):
                path = Path(f"NR-Nexus/gameinput/{arch}/{name}")
                (candidate / path).parent.mkdir(parents=True, exist_ok=True)
                fake_pe(candidate / path, bits)
                gameinput_artifacts.add((x.PROCESSOR.parent / path).as_posix())
        prefix = "NR-Nexus-Carrier/NR-Nexus/Database/"
        script = """
$ErrorActionPreference = 'Stop'
. ./tests/cross_api/runtime.ps1
$paths = [ordered]@{}
Add-BridgeRuntimeInputs $paths -Build $env:TMP
$paths.Keys | Where-Object { $_ -like 'NR-Nexus-Carrier/NR-Nexus/Database/*' }
"""
        expected = {"scene-feed.json", "LICENSE", "THIRD_PARTY_NOTICES.md", "sources/luma-license.md"}
        for names in (set(), expected):
            if names:
                for name in names | {"local.json", "other.dll", "sources/unused.md"}:
                    path = candidate / "NR-Nexus/Database" / name
                    path.parent.mkdir(parents=True, exist_ok=True)
                    path.write_text("fixture", encoding="utf-8")
            wanted = {prefix + name for name in names}
            links = {Path(item["relative"]).as_posix() for item in x.candidate_links(candidate, 64, True)}
            self.assertEqual({name for name in links if name.startswith(prefix)}, wanted)
            self.assertEqual({name for name in links if "/gameinput/" in name}, gameinput_artifacts)
            env = os.environ | {key: str(candidate) for key in ("TEMP", "TMP", "TMPDIR")}
            run = subprocess.run(x.runner.PS + [script], cwd=x.ROOT, env=env, capture_output=True, text=True, timeout=30)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertEqual(set(run.stdout.splitlines()), wanted)


class Xonotic(unittest.TestCase):
    def setUp(self):
        base = x.ROOT / "tmp/cross-api/xonotic"
        base.mkdir(parents=True, exist_ok=True)
        directory = tempfile.TemporaryDirectory(dir=base)
        self.addCleanup(directory.cleanup)
        self.out = Path(directory.name)
        self.enterContext(patch.object(x, "display_snapshot", return_value=dict(
            system_dpi=288, monitors={"Mock": dict(current={"hz": 120}, registry={"hz": 60})})))
        self.enterContext(patch.object(x.desktop, "grant_foreground_permission", return_value=dict(
            requested_pid=7, granted=True, error=None, foreground_pid=9999, foreground_hwnd=9999)))
        self.game = self.out / "stock game"
        (self.game / "data").mkdir(parents=True)
        with zipfile.ZipFile(self.game / "data/pak.pk3", "w") as package:
            package.writestr(x.DEMO, b"synthetic benchmark scene")
        for bits, filename in ((32, "xonotic-x86-wgl.exe"), (64, "xonotic-wgl.exe")):
            fake_pe(self.game / filename, bits)
            fake_pe(self.game / filename.replace("-wgl", ""), bits)
            libs = self.game / f"bin{bits}"
            libs.mkdir()
            fake_pe(libs / "zlib1.dll", bits)
        self.args = Namespace(game=self.game, architecture="x86", native=True, candidate=None, ini=None,
                              output=self.out, bridge_support=False, reshade_bridge_directory=None, source_fps=0, display_mode="windowed",
                              fullscreen_mode=None, process_dpi_aware=False, hdr_region_dll=None,
                              stats=False, width=1280, height=720, runs=2, packets=0, timeout=30, capture=False,
                              realtime=False, vsync="off", capture_seconds=0, reflex=False)
        self.plan = x.make_plan(self.args)

    def test_stock_launch_identity(self):
        self.assertTrue(self.plan["source"]["laa"])
        self.assertEqual(self.plan["video_backend"], "wgl")
        self.assertEqual(Path(self.plan["source"]["path"]).name, "xonotic-x86-wgl.exe")
        self.assertEqual(self.plan["links"], [])
        argv = x.command(self.plan, self.out)
        self.assertIn("-window", argv)
        self.assertNotIn("-fullscreen", argv)
        self.assertNotIn("-nohome", argv)
        self.assertNotIn("-gl_driver", argv)
        self.assertEqual(argv[argv.index("-userdir") + 1], str(self.out / "user"))
        self.assertEqual(argv[argv.index("-basedir") + 1], str(self.game))
        self.assertEqual(argv[-4:], ["-benchmarkruns", "2", "-benchmark", x.DEMO])
        self.args.architecture = "x64"
        self.assertEqual(x.make_plan(self.args)["source"]["bits"], 64)
        fake_pe(self.game / "xonotic-wgl.exe", 32)
        with self.assertRaises(ValueError):
            x.make_plan(self.args)

    def test_sdl_pair_preserves_fixed_game_and_demo_inputs(self):
        self.args.video_backend = "sdl"
        self.args.width, self.args.height = 3840, 2160
        self.args.realtime, self.args.runs = True, 1
        for arch, filename, bits in (("x86", "xonotic-x86.exe", 32), ("x64", "xonotic.exe", 64)):
            self.args.architecture = arch
            for mode, desktop in (("desktopfullscreen", "1"), ("fullscreen", "0")):
                self.args.display_mode = mode
                plan = x.make_plan(self.args)
                self.assertEqual(plan["video_backend"], "sdl")
                self.assertEqual(plan["source"], x.image(self.game / filename, bits))
                self.assertEqual(plan["demo"], self.plan["demo"])
                self.assertEqual(plan["assets"][0]["bits"], bits)
                self.assertNotIn("-gl_driver", x.command(plan, self.out))
                argv = x.command(dict(plan, native=False), self.out)
                self.assertEqual(argv[0], str(self.game / filename))
                self.assertIn("-fullscreen", argv)
                self.assertEqual(argv[-2:], ["-demo", x.DEMO])
                for name, value in (("-userdir", str(self.out / "user")), ("-basedir", str(self.game)),
                                    ("-gl_driver", str(self.out / "opengl32.dll")), ("-width", "3840"),
                                    ("-height", "2160"), ("+vid_fullscreen", "1"), ("+vid_desktopfullscreen", desktop)):
                    self.assertEqual(argv[argv.index(name) + 1], value)
            with patch.dict(os.environ, {"SDL_DYNAMIC_API": "outside", "SDL_VIDEO_GL_DRIVER": "other"}):
                env = x.child_environment(plan, self.out)
                self.assertNotIn("SDL_DYNAMIC_API", env)
                self.assertNotIn("SDL_VIDEO_GL_DRIVER", env)
                self.assertEqual(os.environ["SDL_DYNAMIC_API"], "outside")
                self.assertEqual(env["PATH"].split(os.pathsep)[0], str(self.game / f"bin{bits}"))
        fake_pe(self.game / "SDL2.dll", 64)
        with self.assertRaisesRegex(ValueError, "Conflicting installation"):
            x.make_plan(self.args)
        (self.game / "SDL2.dll").unlink()
        fake_pe(self.game / "bin64/zlib1.dll", 32)
        with self.assertRaisesRegex(ValueError, "64-bit PE"):
            x.make_plan(self.args)
        with ExitStack() as stack, self.assertRaisesRegex(ValueError, "changed before launch"):
            x.setup(self.out, plan, stack)
        fake_pe(self.game / "bin64/zlib1.dll", 64)
        fake_pe(self.game / "xonotic.exe", 32)
        with self.assertRaisesRegex(ValueError, "64-bit PE"):
            x.make_plan(self.args)

    def test_sdl_window_requires_initialized_renderer_and_one_owned_hwnd(self):
        proc = Mock()
        proc.poll.return_value = None
        owned = dict(path=str(self.game / "xonotic.exe"), pid=5, created=22)
        window = dict(owned, title="Xonotic", hwnd=7)
        console = self.out / "startup.log"
        console.write_text("Using SDL library version 2.0.0\n")
        ready = "Using SDL library version 2.0.0\nGL_VERSION: 4.6\nVideo Mode: window 1280x720x32x0.00hz\n"
        with (patch.object(x.time, "sleep", side_effect=lambda _: console.write_text(ready)) as wait,
              patch.object(x.desktop, "windows", return_value=[dict(window, pid=6), dict(window, created=23),
                                                               dict(window, path="other"), window]) as windows,
              patch.object(x.desktop, "window_alive", return_value=True)):
            self.assertEqual(x.find_window(proc, owned, x.time.monotonic() + 2, sdl_console=console), window)
            wait.assert_called_once()
            windows.assert_called_once_with(owned["path"])
            windows.return_value = [window, dict(window, hwnd=8)]
            with self.assertRaisesRegex(RuntimeError, "Ambiguous"):
                x.find_window(proc, owned, x.time.monotonic() + 2, sdl_console=console)

    def test_sdl_gl_versions_and_live_module_identity(self):
        self.args.video_backend, self.args.display_mode = "sdl", "desktopfullscreen"
        self.args.realtime, self.args.runs, self.args.vsync = True, 1, "on"
        plan = x.make_plan(self.args)
        text = ('NR_NEXUS_OFFLINE_BENCHMARK\n"vid_desktopfullscreen" is "1"\n"vid_vsync" is "1"\n'
                'Linked against SDL version 2.0.10\nUsing SDL library version 2.0.10\n'
                'GL_RENDERER: mock\nGL_VERSION: 4.6\nGL_VENDOR: test\nVideo Mode: fullscreen 3840x2160x32x0.00hz\n'
                f'Playing demo {x.DEMO}.\nCL_SignonReply: 4\n')
        gl = x.gl_evidence(text, plan, self.out)
        self.assertEqual(gl["sdl"]["runtime"], "2.0.10")
        self.assertTrue(gl["desktop_fullscreen_cvar"])
        self.assertTrue(gl["vsync"]["engine_policy"])
        self.assertIsNone(gl["vsync"]["observed_wgl_interval"])
        self.assertIsNone(gl["driver"])
        self.assertIsNone(gl["exclusive_fullscreen"])
        for bad in (text.replace("Using SDL", "unknown"), text.replace('is "1"', 'is "0"'),
                    text + "Loading OpenGL driver opengl32.dll\n",
                    text + "Linked against SDL version 2.0.10\nUsing SDL library version 2.0.10\n"):
            with self.assertRaises(ValueError):
                x.gl_evidence(bad, plan, self.out)
        with self.assertRaisesRegex(ValueError, "WGL"):
            x.gl_evidence(text, self.plan, self.out)
        console = self.out / "user/data/qconsole.log"
        console.parent.mkdir(parents=True)
        console.write_text(text)
        owned = dict(pid=3, created=9, path=plan["source"]["path"])
        source = dict(owned, hwnd=22)
        driver = str(Path(os.environ["WINDIR"]) / "SysWOW64/opengl32.dll")
        x.runner.dump(self.out / "owned-process.json", owned)
        x.runner.dump(self.out / "window-display.json", dict(source, client_size=[3840, 2160]))
        modules = dict(source=source, video_backend="sdl", opengl=[driver])
        x.runner.dump(self.out / "source-modules.json", modules)
        self.assertEqual(x.result(plan, self.out, None)["gl"]["driver"], driver)
        for key in ("pid", "created", "hwnd"):
            x.runner.dump(self.out / "source-modules.json", dict(modules, source=dict(source, **{key: 123})))
            with self.assertRaisesRegex(ValueError, "sampled game"):
                x.result(plan, self.out, None)

    def test_installation_overrides_and_mixed_control_rejected(self):
        self.args.stats = True
        with self.assertRaises(ValueError):
            x.make_plan(self.args)
        self.args.stats = False
        (self.game / "data/autoexec.cfg").touch()
        with self.assertRaises(ValueError):
            x.make_plan(self.args)
        (self.game / "data/autoexec.cfg").unlink()
        (self.game / "ReShade.ini").touch()
        with self.assertRaises(ValueError):
            x.make_plan(self.args)

    def test_new_project_scratch_only_and_carrier_path_before_staging(self):
        target = self.out / "fresh" / "trial"
        self.assertEqual(x.output_path(target.relative_to(x.ROOT), fresh=True), target)
        for invalid in (x.ROOT / "tmp", x.ROOT / "artifacts/test", self.out, x.ROOT / "tmp/../build/unused"):
            with self.assertRaises(ValueError):
                x.output_path(invalid, fresh=True)
        self.args.output, self.args.native = target, False
        self.args.candidate, self.args.bridge_support = self.out, True
        links = [dict(relative="opengl32.dll", source="x86", sha256="a"),
                 dict(relative=str(x.PROCESSOR.parent / "dxgi.dll"), source="x64", sha256="b")]
        with (patch.object(x, "candidate_links", return_value=links) as inputs,
              patch.object(x, "verified_host", side_effect=lambda path, *rest: dict(path=path)) as host,
              patch.object(x, "verified_bridge", return_value={"version": "test"})):
            plan = x.make_plan(self.args)
            inputs.assert_called_once_with(self.out, 32, True, None, None)
            self.args.bridge_support, self.args.reshade_bridge_directory = False, self.out
            self.assertTrue(x.make_plan(self.args)["bridge_support"])
            inputs.assert_called_with(self.out, 32, True, self.out, None)
            self.assertEqual([c.args for c in host.call_args_list], [("x64", 64, "b", True), ("x86", 32, "a", True)] * 2)
            self.assertEqual(plan["staging_executable"], str(target / x.PROCESSOR))
            self.assertEqual(plan["output_directory"], str(target))
            self.assertNotIn("hot_settings", plan)
            self.assertNotIn("source_depth_gl", plan)
            for mode in (1, 2):
                self.args.source_depth_gl = mode
                depth = x.make_plan(self.args)
                self.assertEqual(depth["source_depth_gl"], mode)
                self.assertIn(f"Enabled=1\nSourceDepthGL={mode}\n", x.source_ini(None, depth_gl=mode))
                self.assertNotIn("SourceDepthGL", depth["settings"])
            self.args.source_depth_gl = 0
            import carrier_capture
            links.append(dict(relative=str(x.PROCESSOR.parent / carrier_capture.MONITOR), source="npm", sha256="c"))
            self.args.capture_seconds = 5
            self.args.hot_settings = ["1:NeuralUplift=1", "2:NRHdrBackend=0"]
            self.assertEqual(x.make_plan(self.args)["hot_settings"], self.args.hot_settings)
            self.args.observe_rebind = True
            self.assertTrue(x.make_plan(self.args)["observe_rebind"])
            self.args.reflex = True
            with self.assertRaisesRegex(ValueError, "separate Reflex"):
                x.make_plan(self.args)
            self.args.reflex = False
            self.args.hot_settings = ["5:NRIndependentFG=1"]
            with self.assertRaisesRegex(ValueError, "inside the capture"):
                x.make_plan(self.args)
            self.assertFalse(target.exists())

    def test_official_host_rejects_wrong_digest_mixed_or_native_inputs(self):
        dll = self.out / "ReShade32.dll"
        self.assertFalse(x.official_layout(self.out))
        fake_pe(dll, 32)
        self.assertTrue(x.official_layout(self.out))
        with self.assertRaisesRegex(ValueError, "Wrong official"):
            x.verified_host(dll, 32, x.runner.sha(dll), True)
        (self.out / "stage").mkdir()
        with self.assertRaisesRegex(ValueError, "Mixed official"):
            x.verified_host(dll, 32, x.runner.sha(dll), False)
        self.args.official_carrier_directory = self.out
        with self.assertRaisesRegex(ValueError, "Native control"):
            x.make_plan(self.args)

    def test_official_carrier_is_independent_of_game_host(self):
        stock, custom = self.out / "stock", self.out / "custom"
        stock.mkdir()
        custom.mkdir()
        for bits in (32, 64):
            fake_pe(stock / f"ReShade{bits}.dll", bits)
            subdir = custom / ("stage32" if bits == 32 else "stage")
            subdir.mkdir()
            fake_pe(subdir / "dxgi.dll", bits)
            self.assertEqual(x.host_paths(bits, True, stock, None),
                             (stock / f"ReShade{bits}.dll", stock / "ReShade64.dll"))
            self.assertEqual(x.host_paths(bits, True, custom, stock),
                             (subdir / "dxgi.dll", stock / "ReShade64.dll"))
            self.assertEqual(x.host_paths(bits, True, custom, None),
                             (subdir / "dxgi.dll", custom / "stage/dxgi.dll"))

    def test_wgl_source_ini_separates_proxy_and_early_display_mode(self):
        wgl = dict(dll="nexus-wgl32.dll")
        for mode in ("follow", "borderless"):
            ini = x.source_ini(mode, wgl=wgl)
            self.assertIn("[PROXY]\nEnableProxyLibrary=1\nProxyLibrary=nexus-wgl32.dll\n", ini)
            self.assertEqual("LoadFromDllMain=nexus-wgl32.dll" in ini, mode == "borderless")
        dxvk = x.source_ini("borderless", wgl=wgl, early_only=True)
        self.assertNotIn("[PROXY]", dxvk)
        self.assertIn("[ADDON]\nLoadFromDllMain=nexus-wgl32.dll", dxvk)
        self.assertNotIn("nexus-wgl", x.source_ini("borderless"))

    def test_source_depth_gl_is_optional_source_only_and_not_a_native_control(self):
        self.assertNotIn("SourceDepthGL", x.source_ini(None))
        for mode in (1, 2):
            self.args.source_depth_gl = mode
            with self.assertRaisesRegex(ValueError, "Native control"):
                x.make_plan(self.args)
            ini = x.source_ini("borderless", wgl=dict(dll="nexus-wgl32.dll"), depth_gl=mode)
            self.assertIn(f"[NR-Nexus-Bridge]\nEnabled=1\nSourceDepthGL={mode}\n", ini)
            self.assertNotIn("SourceDepthGL", ini.split("[RenoDX.DLSS5]", 1)[1])
        self.args.source_depth_gl = 3
        with self.assertRaisesRegex(ValueError, "SourceDepthGL"):
            x.make_plan(self.args)
        with self.assertRaisesRegex(ValueError, "SourceDepthGL"):
            x.source_ini(None, depth_gl=3)

    def test_proxy_checks_cds_only_for_fullscreen_and_handoff_only_for_covered_sample(self):
        plan = dict(self.plan, wgl_component=dict(dll="nexus-wgl32.dll"), fullscreen_mode="borderless",
                    display_mode="fullscreen")
        text = ("NR-WGL-FSE/2 policy=1 installed=1 component=proxy\n"
                "NR-WGL-FSE/2 action=virtual-enter display=TEST requested=1280x720 observed=3840x2160 hz=120 result=0\n"
                "NR-WGL-PFD/1 GDI native=10 selected=18\nNR-WGL-SWAP/1 import=1\n"
                "NR-BRIDGE WGL delegated=0 flags=0 generation=2 presented=0 visible=0\n"
                "NR-BRIDGE WGL delegated=1 flags=0 generation=2 presented=1 visible=1\n"
                "NR-WGL-FSE/2 action=virtual-leave display=TEST requested=0x0 observed=3840x2160 hz=120 result=0\n")
        self.assertTrue(x.wgl_proxy_evidence(text, plan, 2, True)["delegated"])
        auto = dict(plan, fullscreen_mode="auto")
        self.assertTrue(x.wgl_proxy_evidence(text, auto, 2, True)["virtual_fullscreen"])
        ini = x.source_ini("auto", wgl=dict(dll="nexus-wgl32.dll"))
        self.assertIn("NRFullscreenMode=2", ini)
        self.assertIn("LoadFromDllMain=nexus-wgl32.dll", ini)
        windowed_auto = dict(auto, display_mode="windowed")
        auto_window = "NR-WGL-FSE/2 policy=1 installed=1 component=proxy\nNR-WGL-SWAP/1 import=1"
        self.assertFalse(x.wgl_proxy_evidence(auto_window, windowed_auto, 2, False)["virtual_fullscreen"])
        with self.assertRaises(ValueError):
            x.wgl_proxy_evidence(text, windowed_auto, 2, False)
        for bad in ("installed=1", "import=1", "virtual-leave", "visible=1", "delegated=0"):
            with self.assertRaises(ValueError):
                x.wgl_proxy_evidence(text.replace(bad, ""), plan, 2, True)
        with self.assertRaises(ValueError):
            x.wgl_proxy_evidence(text, plan, 1, True)
        windowed = dict(plan, display_mode="windowed", fullscreen_mode="follow")
        follow = "NR-WGL-FSE/2 policy=0 installed=0 component=proxy\nNR-WGL-SWAP/1 import=1"
        observed = x.wgl_proxy_evidence(follow, windowed, 2, False)
        self.assertFalse(observed["delegated"])
        self.assertIsNone(observed["selected_format"])
        self.assertIsNone(x.wgl_proxy_evidence("", dict(plan, source={"path": "xonotic-sdl.exe"}), 2, True))

    def test_wgl_receipt_and_live_mapping_are_both_required(self):
        name = "nexus-wgl32.dll"
        dll = self.out / "bridge" / name
        dll.parent.mkdir()
        fake_pe(dll, 32)
        digest = x.runner.sha(dll)
        build = dict(receipt_sha256="a" * 64, files=[dict(name=name, sha256=digest)])
        component = dict(dll=name, receiptSha256="A" * 64, files={name: digest})
        self.assertEqual(list(x.component_links(self.out, build, component, 32))[0]["sha256"], digest)
        with self.assertRaisesRegex(ValueError, "architecture"):
            list(x.component_links(self.out, build, component, 64))
        self.assertIsNone(x.mapped_component(component, dll.parent, []))
        self.assertEqual(x.mapped_component(component, dll.parent, [dll])["sha256"], digest)
        with self.assertRaisesRegex(RuntimeError, "Wrong mapped"):
            x.mapped_component(component, dll.parent, [self.out / name])
        dll.write_bytes(dll.read_bytes() + b"changed")
        with self.assertRaisesRegex(ValueError, "Changed Bridge component"):
            list(x.component_links(self.out, build, component, 32))
        with self.assertRaisesRegex(RuntimeError, "Wrong mapped"):
            x.mapped_component(component, dll.parent, [dll])

    def test_sdl_bootstrap_context_handoff_and_display_mode_are_independent(self):
        self.args.video_backend = "sdl"
        plan = dict(x.make_plan(self.args), wgl_component=dict(dll="nexus-wgl32.dll"),
                    fullscreen_mode="borderless", display_mode="desktopfullscreen")
        source, child = dict(pid=7, hwnd=42), dict(pid=12, generation=3)
        text = ("NR-WGL-FSE/2 policy=1 installed=1 component=proxy\nNR-WGL-SWAP/1 import=1\n"
                "NR-WGL-PFD/1 GDI native=10 selected=18\n"
                "Redirecting wglSetPixelFormat(hdc = 00000000A3, iPixelFormat = 18, ppfd = 0000)\n"
                "Redirecting wglCreateContext(hdc = 00000000A3)\n"
                "Redirecting wglCreateContextAttribsARB(hdc = 00000000D1, hShareContext = 0)\n"
                "Resizing device context 00000000D1 to 1280x720 ...\n"
                "NR-BRIDGE WGL delegated=0 flags=0 generation=3 presented=0 visible=0\n"
                "NR-BRIDGE source_pid=7 source_hwnd=42 api=opengl carrier_pid=12 generation=3 route=external12\n"
                "NR-BRIDGE WGL delegated=1 flags=0 generation=3 presented=5 visible=1\n")
        self.assertFalse(x.wgl_device_context(text, source, child)["available"])
        context = x.wgl_device_context(text, source, child, sdl=True)
        self.assertEqual((context["hdc"], context["other_context_dcs"]), ("0xD1", 1))
        self.assertIsNone(context["requested_pixel_format"])
        for wrong in (text.replace("source_hwnd=42", "source_hwnd=43"),
                      text + "Resizing device context 00000000A3 to 1280x720 ...\n"):
            self.assertFalse(x.wgl_device_context(wrong, source, child, sdl=True)["available"])
        desktop = x.wgl_proxy_evidence(text, plan, 3, True)
        self.assertTrue(desktop["initial_source_swap"] and desktop["delegated"])
        self.assertFalse(desktop["virtual_fullscreen"])
        self.assertIsNone(desktop["selected_format"])
        for bad in ("import=1", "delegated=0", "visible=1"):
            with self.assertRaises(ValueError):
                x.wgl_proxy_evidence(text.replace(bad, ""), plan, 3, True)
        plan["display_mode"] = "fullscreen"
        with self.assertRaisesRegex(ValueError, "fullscreen"):
            x.wgl_proxy_evidence(text, plan, 3, True)
        start = "NR-WGL-FSE/2 action=virtual-enter display=TEST requested=1280x720 observed=3840x2160 hz=120 result=0\n"
        end = "NR-WGL-FSE/2 action=virtual-leave display=TEST requested=0x0 observed=3840x2160 hz=120 result=0\n"
        self.assertTrue(x.wgl_proxy_evidence(start + text + end, plan, 3, True)["virtual_fullscreen"])
        with self.assertRaisesRegex(ValueError, "fullscreen"):
            x.wgl_proxy_evidence(start + text + end.replace("TEST", "OTHER"), plan, 3, True)

    def test_reshade_receipt_rejects_unadapted_wrong_architecture_and_changed_inputs(self):
        dll = self.out / "dxgi.dll"
        fake_pe(dll, 32)
        digest = x.runner.sha(dll)
        lock = x.ROOT / "host/reshade-build.lock.json"
        rules = json.loads(lock.read_text())
        receipt = dict(schema="nr-nexus-reshade-source/1", architecture="x86", dll="dxgi.dll",
                       repository=rules["source"]["repository"], sourceTree=rules["source"]["tree"],
                       sourceRevision=rules["source"]["revision"], sourceTag=rules["source"]["tag"],
                       addonApi=rules["addonApi"], fullAddonLevel=rules["fullAddonLevel"],
                       configuration=rules["configuration"], dllBytes=dll.stat().st_size, dllSha256=digest,
                       buildLockSha256=x.runner.sha(lock),
                       noticeLockSha256=x.runner.sha(x.ROOT / "host/reshade-notices.lock.json"))
        marker = dll.with_name("SOURCE.json")
        x.runner.dump(marker, receipt)
        self.assertEqual(x.verified_host(dll, 32, digest, False)["dllSha256"], digest)
        with self.assertRaisesRegex(ValueError, "BridgeSupport"):
            x.verified_host(dll, 32, digest, True)
        for key in ("architecture", "sourceRevision", "buildLockSha256", "dllSha256", "addonApi"):
            x.runner.dump(marker, receipt | {key: "unexpected"})
            with self.assertRaises(ValueError):
                x.verified_host(dll, 32, digest, False)

    def test_bridge_build_receipt_binds_frontend_and_carrier(self):
        receipt = self.out / "bridge/bridge-build.json"
        receipt.parent.mkdir()
        indexed = {Path(x.carrier_guard.BRIDGE32): {"sha256": "a" * 64}, x.PROCESSOR: {"sha256": "b" * 64}}
        build = dict(schema="nr-nexus-bridge-build/1", configuration="Release", version="test",
                     devControl=False, commit="a" * 40, files=[dict(name=p.name, **v) for p, v in indexed.items()])
        x.runner.dump(receipt, build)
        self.assertEqual(x.verified_bridge(self.out, indexed, 32, False)["version"], "test")
        with self.assertRaises(ValueError):
            x.verified_bridge(self.out, indexed, 32, True)
        build["files"][-1]["sha256"] = "a" * 64
        x.runner.dump(receipt, build)
        with self.assertRaisesRegex(ValueError, "nexus-carrier"):
            x.verified_bridge(self.out, indexed, 32, False)

    def test_carrier_launch_scope(self):
        self.plan.update(native=False, bridge_stats=True)
        argv = x.command(self.plan, self.out)
        self.assertEqual(argv[argv.index("-gl_driver") + 1], str(self.out / "opengl32.dll"))
        with patch.dict(os.environ, {"RESHADE_BASE_PATH_OVERRIDE": "outside", "NR_NEXUS_BRIDGE_STATS": "0"}):
            env = x.child_environment(self.plan, self.out)
            self.assertNotIn("RESHADE_BASE_PATH_OVERRIDE", env)
            self.assertEqual(env["NR_NEXUS_BRIDGE_STATS"], "1")
            self.assertEqual(os.environ["NR_NEXUS_BRIDGE_STATS"], "0")
            self.assertEqual(env["TMP"], str(self.out))
            self.assertEqual(env["PATH"].split(os.pathsep)[0], str(self.game / "bin32"))

    def test_fullscreen_policy_is_optional_and_source_only(self):
        self.assertNotIn("NRFullscreenMode", x.source_ini(None))
        self.assertEqual(x.FULLSCREEN_MODES, {"follow": 0, "borderless": 1})
        for mode, value in x.FULLSCREEN_MODES.items():
            self.assertIn(f"[RenoDX.DLSS5]\nNRFullscreenMode={value}\n", x.source_ini(mode))
            self.args.fullscreen_mode = mode
            with self.assertRaisesRegex(ValueError, "Native"):
                x.make_plan(self.args)

    def test_dpi_launch_conflicts_and_private_environment(self):
        with (patch.dict(os.environ, {"__COMPAT_LAYER": ""}),
              patch.object(x.winreg, "OpenKey", side_effect=FileNotFoundError) as opened):
            self.assertEqual(x.child_environment(self.plan, self.out)["__COMPAT_LAYER"], "")
            opened.assert_not_called()
            self.args.process_dpi_aware = True
            plan = x.make_plan(self.args)
            env = x.child_environment(plan, self.out)
            self.assertEqual(env["__COMPAT_LAYER"], "HIGHDPIAWARE")
            self.assertEqual(os.environ["__COMPAT_LAYER"], "")
            self.assertTrue(all(call.args[3] & x.winreg.KEY_QUERY_VALUE for call in opened.call_args_list))
            os.environ["__COMPAT_LAYER"] = "DPIUNAWARE"
            with self.assertRaisesRegex(ValueError, "__COMPAT_LAYER"):
                x.child_environment(plan, self.out)
            os.environ["__COMPAT_LAYER"] = ""
            opened.side_effect = None
            with patch.object(x.winreg, "QueryValueEx", return_value=("~ DPIUNAWARE", x.winreg.REG_SZ)) as read:
                with self.assertRaisesRegex(ValueError, "compatibility"):
                    x.make_plan(self.args)
                self.assertEqual(read.call_args.args[1], plan["source"]["path"])

    def test_hdr_roi_is_bounded_to_the_visible_client(self):
        geometry = dict(client_rect=[-100, -200, 11420, 6280], monitor=dict(rect=[0, 0, 3840, 2160]))
        self.assertEqual(x.visible_roi(geometry), (1060, 740, 1920, 1080))
        geometry["client_rect"] = [5000, 0, 5100, 100]
        with self.assertRaisesRegex(RuntimeError, "visible client"):
            x.visible_roi(geometry)

    def test_hdr_region_binds_process_manifest_output_and_review_lifecycle(self):
        import hdr_region
        settings = dict(root=str(x.ROOT), dll="never-loaded", sha256="mock",
                        module_sha256=x.runner.sha(hdr_region.__file__))
        self.args.hdr_region_dll = settings["dll"]
        geometry = dict(client_rect=[0, 0, 1280, 720], monitor=dict(rect=[0, 0, 3840, 2160]))
        window = dict(pid=21, created=33, path=self.plan["source"]["path"], hwnd=44)
        child = dict(pid=22, created=45, source_pid=21, source_hwnd=44, generation=1, path=str(self.out / x.PROCESSOR))
        hashes = {child["path"]: "mapped"}
        cfg = dict(carrier=dict(executable=child["path"], hashes=hashes))
        proc, carrier = Mock(pid=21, _handle=11), Mock(identity=child)
        proc.poll.return_value = None
        with (patch.object(hdr_region, "prepare", return_value=settings),
              patch.object(x.desktop, "_same_handle", return_value=True) as handle,
              patch.object(x.desktop, "require_foreground") as active,
              patch.object(x.desktop, "client_screen_rect", return_value=(0, 0, 1280, 720)),
              patch.object(x, "window_geometry", return_value=geometry),
              patch.object(hdr_region, "_output_window", return_value=55),
              patch.object(hdr_region, "_read_region", return_value=(b"mock", {})) as read,
              patch.object(hdr_region, "_preview", return_value=(b"mock image", {}))):
            plan = x.make_plan(self.args) | dict(native=False)
            x.runner.dump(self.out / "inputs.json", plan)
            x.runner.dump(self.out / "launch.json", {})
            x.runner.dump(self.out / "carrier-process.json", dict(source=window, carrier=child, carrier_modules=hashes))
            with x.RegionRun(self.out, plan) as region:
                region.bind(cfg)
                handle.return_value = False
                with self.assertRaisesRegex(RuntimeError, "original Xonotic handle"):
                    region.observe(proc, window, carrier, None)
                handle.return_value = True
                active.side_effect = RuntimeError("lost foreground")
                with self.assertRaisesRegex(RuntimeError, "lost foreground"):
                    region.observe(proc, window, carrier, None)
                active.side_effect = None
                carrier.identity = dict(child, generation=2)
                with self.assertRaisesRegex(RuntimeError, "Carrier identity"):
                    region.observe(proc, window, carrier, None)
                read.assert_not_called()
                carrier.identity = child
                self.assertEqual(region.observe(proc, window, carrier, dict(hwnd=55)), geometry)
                self.assertEqual(read.call_args.args[-1], (160, 90, 1120, 630))
                x.runner.dump(self.out / "exit.json", {})
                region.restored = True
        state = x.runner.output_lifecycle._read(region.run)
        self.assertEqual(state["status"], "Passed")
        self.assertIn(state["captureReviewStatus"], ("AwaitingReview", "Pinned"))
        receipt = json.loads((region.run / "capture-review/gameplay.json").read_text())
        self.assertEqual((receipt["pid"], receipt["output_pid"], receipt["output_hwnd"]), (21, 22, 55))
        self.assertFalse(receipt["visual_acceptance"])

    def test_hdr_recovery_keeps_review_open_if_stop_unconfirmed(self):
        with self.assertRaisesRegex(RuntimeError, "stop unavailable"):
            with x.RegionRun(self.out, self.plan) as region:
                x.runner.dump(self.out / "launch.json", {})
                region.collectors_stopped = False
                raise RuntimeError("stop unavailable")
        state = x.runner.output_lifecycle._read(region.run)
        self.assertEqual(state["status"], "AwaitingRecovery")
        self.assertFalse(any(state["captureCleanupChecks"].values()))

    def test_settings_template_does_not_import_paths(self):
        ini = self.out / "test.ini"
        ini.write_text("[INSTALL]\nBasePath=elsewhere\n[RenoDX.DLSS5]\nNeuralUplift=1\nExposure=-0.5\n")
        settings = x.carrier_settings(ini)
        self.assertEqual(settings["NeuralUplift"], "1")
        self.assertEqual(settings["Exposure"], "-0.5")
        self.assertNotIn("BasePath", settings)
        for invalid in ("Key=../../bad", "Key=nan", "Key=1\nKey=2", "Key=0\n  [INSTALL]"):
            ini.write_text("[RenoDX.DLSS5]\n" + invalid)
            with self.assertRaises((ValueError, x.configparser.Error)):
                x.carrier_settings(ini)

    def test_benchmark_matches_exact_command_and_warmup(self):
        argv = x.command(self.plan, self.out)
        line = (f"date 2026-01-01 | enginedate test | demo {x.DEMO} | commandline "
                f"{subprocess.list2cmdline(argv)}  | run {{}} | result 1000 frames {{}} seconds {{}} fps, "
                "one-second fps min/avg/max: 80 100 120 (5 seconds)\n")
        text = line.format(1, "10.0000000", "100.0000000") + line.format(2, "5.0000000", "200.0000000")
        result = x.benchmark(text, argv, 2)
        self.assertEqual(result["median_timedemo_fps"], 200)
        self.assertEqual(result["warmup_runs"], 1)
        for bad in [text.replace("run 2", "run 1"), text.replace("-userdir", "-nohome"),
                    text.replace("200.0", "210.0"), text.splitlines()[0], text.replace(x.DEMO, "other")]:
            with self.assertRaises(ValueError):
                x.benchmark(bad, argv, 2)

    def test_real_gl_mode_and_native_modules(self):
        text = ("Loading OpenGL driver opengl32.dll\nGL_RENDERER: mock\nGL_VERSION: 4.6\n"
                "GL_VENDOR: test\nVideo Mode: window 1280x720x32x0.00hz\n")
        self.assertEqual(x.gl_evidence(text, self.plan, self.out)["GL_VERSION"], "4.6")
        clamped = x.gl_evidence(text.replace("720", "718"), self.plan, self.out)
        self.assertFalse(clamped["requested_size_matched"])
        self.assertEqual(clamped["height"], 718)
        with self.assertRaises(ValueError):
            x.gl_evidence(text.replace("1280", "640"), self.plan, self.out)
        system = Path(os.environ["WINDIR"]) / "SysWOW64/opengl32.dll"
        proxy = self.out / "opengl32.dll"
        x.verify_modules([system], True, self.out)
        x.verify_modules([system, proxy], False, self.out)
        for paths in ([proxy], [system, proxy], [system, self.out / x.carrier_guard.BRIDGE32]):
            with self.assertRaises(RuntimeError):
                x.verify_modules(paths, True, self.out)

    def test_fullscreen_wgl_readback_and_desktop_override(self):
        self.args.width, self.args.height = 3840, 2160
        self.args.realtime, self.args.runs, self.args.vsync = True, 1, "on"
        for arch in ("x86", "x64"):
            for mode, desktop in (("fullscreen", "0"), ("desktopfullscreen", "1")):
                self.args.architecture, self.args.display_mode = arch, mode
                plan = x.make_plan(self.args)
                argv = x.command(dict(plan, native=False, capture_seconds=4), self.out)
                self.assertLessEqual(len(argv), 50)
                self.assertIn("-fullscreen", argv)
                self.assertNotIn("-window", argv)
                self.assertIn("-demo", argv)
                for key, expected in (("+vid_fullscreen", "1"), ("+vid_desktopfullscreen", desktop),
                                      ("+vid_vsync", "1"), ("-width", "3840"), ("-height", "2160")):
                    self.assertEqual(argv[argv.index(key) + 1], expected)
                video = ("Loading OpenGL driver opengl32.dll\nGL_RENDERER: mock\nGL_VERSION: 4.6\n"
                         "GL_VENDOR: test\nVideo Mode: fullscreen 3840x2160x32x120.00hz\n")
                text = video + f'"vid_desktopfullscreen" is "{desktop}" ["0"]\n'
                evidence = x.gl_evidence(text, plan, self.out)
                self.assertIsNone(evidence["exclusive_fullscreen"])
                self.assertEqual(evidence["engine_refresh_hz"], 120)
                self.assertTrue(evidence["requested_size_matched"])
                for invalid in (video, text.replace("Mode: fullscreen", "Mode: window"),
                                text + f'"vid_desktopfullscreen" is "{1 - int(desktop)}" ["0"]\n'):
                    with self.assertRaises(ValueError):
                        x.gl_evidence(invalid, plan, self.out)
                resized = text.replace("3840x2160", "2560x1440")
                if mode == "desktopfullscreen":
                    actual = x.gl_evidence(resized, plan, self.out)
                    self.assertEqual((actual["width"], actual["height"]), (2560, 1440))
                    self.assertFalse(actual["requested_size_matched"])
                else:
                    with self.assertRaisesRegex(ValueError, "resolution"):
                        x.gl_evidence(resized, plan, self.out)

    def test_window_geometry_preserves_monitor_coordinates_and_identity(self):
        def monitor_info(handle, ptr):
            info = ptr._obj
            info.rcMonitor = x.wt.RECT(-3840, 0, 0, 2160)
            info.szDevice = "MockDisplay"
            return True
        window = dict(pid=3, hwnd=4)
        with (patch.object(x.desktop, "window_alive", return_value=True) as alive,
              patch.object(x.desktop, "client_screen_rect", return_value=(-3840, 0, 0, 2160)),
              patch.object(x.desktop, "u") as u):
            u.GetMonitorInfoW.side_effect = monitor_info
            u.GetDpiForWindow.return_value = 144
            u.GetClassLongW.return_value = 0x20
            u.GetAwarenessFromDpiAwarenessContext.return_value = 1
            u.GetWindowLongW.side_effect = [-2147483648, 8, 0, 0]
            geometry = x.window_geometry(window)
            self.assertEqual(geometry["client_size"], [3840, 2160])
            self.assertEqual(geometry["dpi_awareness"], "system")
            self.assertEqual(geometry["monitor"]["device"], "MockDisplay")
            self.assertTrue(geometry["client_equals_monitor"] and geometry["popup"] and geometry["topmost"])
            self.assertEqual((geometry["dpi_scale"], geometry["class_style"]), (1.5, 0x20))
            self.assertTrue(geometry["cs_owndc"] and not geometry["cs_classdc"])
            alive.side_effect = [True, False]
            with self.assertRaisesRegex(RuntimeError, "identity"):
                x.window_geometry(window)

    def test_hdc_requires_unique_wgl_evidence_and_matching_owner(self):
        log = ("Redirecting wglSetPixelFormat(hdc = 00000000A3, iPixelFormat = 12, ppfd = 0000)\n"
               "Redirecting wglCreateContext(hdc = 00000000A3)\n"
               "Redirecting wglCreateLayerContext(hdc = 00000000A3, iLayerPlane = 0)\n"
               "Window class style of window 000000002A is missing 'CS_OWNDC' flag.\n"
               "Resizing device context 00000000A3 to 1280x720 ...\n"
               "NR-BRIDGE source_pid=7 source_hwnd=42 api=opengl carrier_pid=12 generation=3 route=external12\n")
        source, child = dict(pid=7, hwnd=42), dict(pid=12, generation=3)
        result = x.wgl_device_context(log, source, child)
        self.assertEqual(result["hdc"], "0xA3")
        self.assertEqual(result["source_client_sizes"], [[1280, 720]])
        self.assertTrue(result["missing_owndc_warning"])
        for other in (log.replace("source_pid=7", "source_pid=8"), log.replace("generation=3", "generation=4"),
                      log + "Resizing device context 0000D1 to 800x600 ...", log.replace("wglSetPixelFormat", "?")):
            self.assertFalse(x.wgl_device_context(other, source, child)["available"])

    def test_activation_failure_does_not_record_other_applications(self):
        diagnostic = dict(attempts=10, last_attempt=dict(set_foreground_error=5, target=dict(visible=True),
                                                          foreground_before=dict(hwnd=9999, pid=9999)))
        with patch.object(x.desktop, "ensure_foreground", side_effect=x.desktop.ForegroundActivationDenied(
                "denied", diagnostics=diagnostic)), self.assertRaises(x.desktop.ForegroundActivationDenied):
            x.activate_source(dict(pid=7, hwnd=4), self.out, "startup")
        receipt = json.loads((self.out / "activation.json").read_text())
        self.assertFalse(receipt["ok"])
        self.assertEqual(receipt["set_foreground_error"], 5)
        self.assertNotIn("foreground_before", str(receipt))

    def test_swapchain_request_needs_unique_matching_hwnd(self):
        log = ("IDXGIFactory2::CreateSwapChainForHwnd(this = 123, hWnd = 00000000000000FE, pDesc = 0)\n"
               "| INFO |   | Width     | 3840   |\n| INFO |   | Height    | 2160   |\n"
               "| INFO |   | Windowed  | TRUE   |\n")
        request = x.swapchain_request(log, 254)
        self.assertEqual(request["size"], [3840, 2160])
        self.assertTrue(request["windowed"])
        self.assertIsNone(x.swapchain_request(log, 15))
        self.assertIsNone(x.swapchain_request(log * 2, 254))

    def test_vsync_request_engine_policy_and_unknown_physical_interval(self):
        text = ('checking for WGL_EXT_swap_control...  enabled\n"vid_vsync" is "1" ["0"]\n'
                '"cl_maxfps" is "0" ["0"]\nCL_SignonReply: 4\n"vid_vsync" is "1" ["0"]\n')
        self.plan["vsync"] = "on"
        timed = x.vsync_evidence(text, self.plan)
        self.assertTrue(timed["cvar"])
        self.assertTrue(timed["timedemo_forces_off"])
        self.assertFalse(timed["engine_policy"])
        self.plan.update(realtime=True, runs=1)
        live = x.vsync_evidence(text, self.plan)
        self.assertTrue(live["engine_policy"])
        self.assertIsNone(live["observed_physical_sync_interval"])
        self.assertEqual(live["after_signon"], [True])
        self.assertIsNone(x.vsync_evidence("", self.plan)["engine_policy"])
        for mode in ("on", "off"):
            self.plan["vsync"] = mode
            argv = x.command(self.plan, self.out)
            self.assertEqual(argv[argv.index("+vid_vsync") + 1], "1" if mode == "on" else "0")
            self.assertEqual(argv[argv.index("+cl_maxfps") + 1], "0")
            self.assertEqual(argv[-2:], ["-demo", x.DEMO])
            self.assertNotIn("-benchmark", argv)

    def test_recording_options_consistent(self):
        for changes in (dict(reflex=True), dict(capture_seconds=5), dict(capture_seconds=30), dict(realtime=True),
                        dict(source_fps=36), dict(bridge_support=True)):
            with self.assertRaises(ValueError):
                x.make_plan(Namespace(**(vars(self.args) | changes)))

    def test_source_fps_accepts_requested_caps_only_in_real_time(self):
        self.args.realtime, self.args.runs = True, 1
        log = self.out / "user/data/qconsole.log"
        log.parent.mkdir(parents=True)
        before = ("NR_NEXUS_OFFLINE_BENCHMARK\nLoading OpenGL driver opengl32.dll\nGL_RENDERER: mock\n"
                  "GL_VERSION: 4.6\nGL_VENDOR: test\nVideo Mode: window 1280x720x32x0.00hz\n")
        x.runner.dump(self.out / "window-display.json", dict(client_size=[1280, 720]))
        for fps in (30, 36, 48):
            self.args.source_fps = fps
            plan = x.make_plan(self.args)
            argv = x.command(plan, self.out)
            self.assertEqual(argv[argv.index("+cl_maxfps") + 1], str(fps))
            log.write_text(before + f'Playing demo {x.DEMO}.\nCL_SignonReply: 4\n"cl_maxfps" is "{fps}" ["0"]\n')
            rate = x.result(plan, self.out, None)["source_rate"]
            self.assertEqual(rate["after_signon"], [fps])
            self.assertIsNone(rate["sample_callback_fps"])
        log.write_text(log.read_text() + '"cl_maxfps" is "0" ["0"]\n')
        with self.assertRaisesRegex(ValueError, "cl_maxfps"):
            x.result(plan, self.out, None)

    def test_capture_ready_binds_both_processes_and_one_playback(self):
        import carrier_capture
        self.plan.update(native=False, capture_seconds=4, reflex=True,
                         hot_settings=["1:NeuralUplift=1", "3:NeuralUplift=0"])
        source = dict(pid=7, created=30, hwnd=42, path=self.plan["source"]["path"])
        child = dict(pid=12, created=40, path=str(self.out / x.PROCESSOR), generation=3)
        carrier = Mock(identity=child)
        proc = Mock()
        proc.poll.return_value = None
        console = self.out / "user/data/qconsole.log"
        console.parent.mkdir(parents=True)
        marker = f"Playing demo {x.DEMO}.\n"
        console.write_text(marker + "CL_SignonReply: 4\n")
        sample = dict(ok=True, source=source, output=dict(child, hwnd=62), start_qpc=100, end_qpc=4100,
                      session=dict(source_pid=7, processor_pid=12, source_window=42, output_window=62,
                                   generation=3, source_bits=32, api=0x10000, frequency=1000))
        with (patch.object(x.time, "sleep"), patch.object(x.desktop, "ensure_foreground", return_value={}),
              patch.object(x, "window_geometry", side_effect=lambda w: dict(hwnd=w["hwnd"], client_rect=[0, 0, 800, 600])),
              patch.object(x.desktop, "require_foreground"), patch.object(carrier_capture, "check_windows"),
              patch.object(carrier_capture, "capture", return_value=sample) as collect,
              patch.object(carrier_capture, "ensure_collectors_stopped") as stop):
            x.capture(proc, source, carrier, self.out, x.time.monotonic() + 30, self.plan)
            boundary = json.loads((self.out / "capture-boundary.json").read_text())
            self.assertEqual((boundary["source_end"]["hwnd"], boundary["output_end"]["hwnd"]), (42, 62))
            args = collect.call_args.args[0]
            self.assertEqual(args.binding["child"], child)
            self.assertTrue(args.reflex)
            self.assertEqual(args.hot_settings, self.plan["hot_settings"])
            self.assertEqual(args.dev, "required")
            self.assertEqual(args.presentmon, self.out / x.PROCESSOR.parent / carrier_capture.MONITOR)
            stop.assert_called_once_with(self.out / "carrier-capture", args.binding)
            self.plan.update(reflex=False, observe_rebind=True)
            sample["output"]["pid"] = 13
            with self.assertRaisesRegex(RuntimeError, "capture-ready"):
                x.capture_carrier(self.plan, source, carrier, self.out, x.time.monotonic() + 30)
            self.assertTrue(collect.call_args.args[0].observe_rebind)
            sample["output"]["pid"] = 12
            def restart(_):
                console.write_text(marker + "CL_SignonReply: 4\n" + marker)
                return sample
            collect.side_effect = restart
            with self.assertRaisesRegex(RuntimeError, "Demo restarted"):
                x.capture(proc, source, carrier, self.out, x.time.monotonic() + 30, self.plan)
            self.assertEqual(stop.call_count, 3)

    def test_failed_sample_retires_collectors_before_closing_own_game(self):
        import carrier_capture
        self.plan.update(native=False, capture_seconds=4)
        events = []
        console = self.out / "user/data/qconsole.log"
        console.parent.mkdir(parents=True)
        console.write_text(f"Playing demo {x.DEMO}.\nCL_SignonReply: 4\n")
        with ExitStack() as stack:
            def mock(owner, name, **kwargs):
                return stack.enter_context(patch.object(owner, name, **kwargs))
            path = self.plan["source"]["path"]
            window = dict(path=path, pid=7, created=99, hwnd=4)
            mock(x.runner, "query_processes", return_value=[])
            proc = mock(x.subprocess, "Popen").return_value
            proc.pid, proc._handle, proc.returncode = 7, 45, 1
            proc.poll.return_value = None
            mock(x.desktop, "_process_times", side_effect=[(99, 0, 0, 0), (99, 200, 0, 0)])
            mock(x.desktop, "_path", return_value=path)
            mock(x, "find_window", return_value=window)
            mock(x, "window_geometry", return_value={})
            mock(x.desktop, "ensure_foreground", return_value={})
            mock(x.desktop, "_same_handle", return_value=True)
            mock(x.desktop, "require_foreground")
            mock(x.desktop, "modules", return_value=[Path(os.environ["WINDIR"]) / "SysWOW64/opengl32.dll",
                                                     self.out / "opengl32.dll"])
            mock(x.time, "sleep")
            (self.out / "ReShade.log").write_text("")
            mock(x.carrier_guard, "Carrier").return_value.identity = dict(pid=12, path=str(self.out / x.PROCESSOR), generation=3)
            proc.wait.side_effect = [subprocess.TimeoutExpired("mock", 1), 1]
            mock(carrier_capture, "capture", side_effect=RuntimeError("ETW unavailable"))
            mock(carrier_capture, "ensure_collectors_stopped", side_effect=lambda *a: events.append("stop"))
            mock(x.desktop, "close_owned_or_terminate", side_effect=lambda *a, **kw: events.append("close") or "owned_process_terminated")
            mock(x, "confirm_carrier", side_effect=lambda *a: events.append("confirm"))
            with self.assertRaisesRegex(RuntimeError, "ETW unavailable"):
                x.execute(self.plan, self.out, dict(carrier=True), stack)
            self.assertEqual(events, ["stop", "close", "confirm"])
            self.assertTrue((self.out / "exit.json").exists())
            self.assertEqual(json.loads((self.out / "capture-failure.json").read_text())["wait"], "deadline")
            self.assertNotIn("9999", (self.out / "foreground-grant.json").read_text())

    def test_failed_presentmon_finishes_demo_and_keeps_both_exit_receipts(self):
        import carrier_capture
        self.plan.update(native=False, realtime=True, runs=1, capture_seconds=4)
        source = dict(path=self.plan["source"]["path"], pid=7, created=99, hwnd=4)
        child = dict(pid=12, path=str(self.out / x.PROCESSOR), created=110, generation=3,
                     source_pid=7, source_hwnd=4, api="opengl")
        carrier = x.carrier_guard.Carrier(dict(carrier={}), source, self.out)
        carrier.identity, carrier.times = child, lambda: (110, 210)
        carrier.bind, carrier.require_current = Mock(), Mock()
        console = self.out / "user/data/qconsole.log"
        console.parent.mkdir(parents=True)
        console.write_text(f"Playing demo {x.DEMO}.\nCL_SignonReply: 4\n")
        (self.out / "ReShade.log").write_text("")
        events = []

        def fail(args):
            args.output.mkdir()
            session = dict(source_pid=7, processor_pid=12, source_window=4, output_window=62, generation=3,
                           source_bits=32, api=0x10000, session_qpc=120, width=1280, height=720, format=28,
                           output_width=3840, output_height=2160)
            x.runner.dump(args.output / "capture.json", dict(ok=False, source=source, output=dict(child, hwnd=62),
                          session=session, source_frames=12, first_sequence=20, last_sequence=33))
            raise RuntimeError("No unique displayed swapchain")

        proc = Mock(pid=7, _handle=45, returncode=None)

        def wait(timeout):
            if proc.returncode is None:
                self.assertTrue(0 < timeout <= self.plan["timeout"])
                events.append("natural_exit")
                proc.returncode = 0
            return proc.returncode

        proc.poll.side_effect = lambda: proc.returncode
        proc.wait.side_effect = wait
        with ExitStack() as stack:
            def mock(owner, name, **kwargs):
                return stack.enter_context(patch.object(owner, name, **kwargs))
            mock(x.runner, "query_processes", return_value=[])
            mock(x.runner, "process_inventory", return_value=[])
            mock(x.subprocess, "Popen", return_value=proc)
            mock(x.desktop, "_process_times", side_effect=[(99, 0, 0, 0), (99, 200, 0, 0)])
            mock(x.desktop, "_path", return_value=source["path"])
            mock(x.desktop, "_same_handle", return_value=True)
            mock(x.desktop, "wait_exit", return_value=True)
            mock(x, "find_window", return_value=source)
            mock(x, "window_geometry", side_effect=lambda _: {})
            mock(x.desktop, "ensure_foreground", return_value={})
            mock(x.desktop, "require_foreground")
            mock(x.desktop, "modules", return_value=[Path(os.environ["WINDIR"]) / "SysWOW64/opengl32.dll",
                                                     self.out / "opengl32.dll"])
            mock(x.time, "sleep")
            mock(x.carrier_guard, "Carrier", return_value=carrier)
            mock(carrier_capture, "capture", side_effect=fail)
            mock(carrier_capture, "ensure_collectors_stopped", side_effect=lambda *a: events.append("stop"))
            close = mock(x.desktop, "close_owned_or_terminate")
            with self.assertRaisesRegex(RuntimeError, "No unique displayed swapchain"):
                x.execute(self.plan, self.out, dict(carrier=True), stack)
            close.assert_not_called()
        self.assertEqual(events, ["stop", "natural_exit"])
        read = lambda name: json.loads((self.out / name).read_text())
        self.assertEqual(read("source-exit.json")["exited"], 200)
        self.assertEqual(read("carrier-exit.json")["exited"], 210)
        self.assertEqual(read("exit.json")["recovery"], "automatic_exit")
        self.assertEqual(read("capture-transfer.json")["source_size"], [1280, 720])
        self.assertFalse(read("capture-transfer.json")["capture_ok"])
        self.assertFalse((self.out / "capture-boundary.json").exists())

    def test_short_demo_uses_only_complete_packets_and_original_disconnect(self):
        def packet(contents):
            return struct.pack("<Ifff", len(contents), 1., 2., 3.) + contents
        path = self.game / "data/pak.pk3"
        head = b"-1\n" + packet(b"one") + packet(b"two")
        end = packet(b"\x02")
        with zipfile.ZipFile(path, "w") as package:
            package.writestr(x.DEMO, head + packet(b"three") + end)
        self.args.packets = 2
        plan = x.make_plan(self.args)
        self.assertEqual(plan["demo"]["stock_packets"], 4)
        self.assertNotEqual(plan["demo"]["sha256"], plan["demo"]["benchmark_sha256"])
        self.assertEqual(x.command(plan, self.out)[-1], x.SHORT_DEMO)
        with ExitStack() as stack:
            x.setup(self.out, plan, stack)
            self.assertEqual((self.out / "user/data" / x.SHORT_DEMO).read_bytes(), head + end)
            self.assertNotIn("crypto_keygen", (self.out / "user/data/quake.rc").read_text())
        self.assertEqual(x.make_plan(self.args), plan)
        with self.assertRaises(ValueError):
            x.short_demo(path, x.DEMO, 3)

    def test_trace_session_order(self):
        identity = dict(source_pid=7, pid=9, generation=1)
        prefix = dict(schema=1, source_pid=7, processor_pid=9, generation=1, session_qpc=1)
        frame = dict(prefix, type="frame", redraw=False, visible=True, editing=False, ready_value=1,
                     source_qpc=1, source_submitted_qpc=2,
                     acquired_qpc=3, submitted_qpc=4, presented_qpc=5)
        second = dict(frame, sequence=5, source_qpc=6, source_submitted_qpc=7, acquired_qpc=8,
                      submitted_qpc=9, presented_qpc=10)
        trace = self.out / "trace.jsonl"

        def write(last):
            rows = [dict(prefix, type="session", source_bits=32, frequency=1000), last, dict(frame, sequence=4)]
            trace.write_text("\n".join(map(json.dumps, rows)))

        write(second)
        self.assertEqual(x.trace_summary(trace, identity, 32)["active_frames"], 2)
        for last in [dict(second, sequence=4), dict(second, session_qpc=99),
                     dict(second, processor_pid=8), dict(second, acquired_qpc=1)]:
            write(last)
            with self.assertRaises(ValueError):
                x.trace_summary(trace, identity, 32)

    def test_capture_metrics_use_only_requested_qpc_interval_and_output(self):
        from test_bridge_metrics import HEADER, frame, packet, session, wire
        trace = self.out / x.PROCESSOR.parent / "NR-Nexus-Bridge.jsonl"
        trace.parent.mkdir()
        trace.write_text("\n".join(map(json.dumps, session([frame(n) for n in range(1, 6)]))))
        path = self.out / "carrier-capture/presentmon.npm1"
        path.parent.mkdir()
        path.write_text(wire([packet(n) for n in range(1, 6)]))
        identity = dict(source_pid=10, source_hwnd=41, pid=20, generation=1)
        sample = dict(session=HEADER, start_qpc=20, end_qpc=50, presentmon=dict(chain=7))
        selected = x.trace_summary(trace, identity, 32, sample=sample)
        self.assertEqual(selected["active_frames"], 3)
        self.assertEqual(selected["display"]["displayed"], 3)
        self.assertEqual(x.trace_summary(trace, identity, 32)["active_frames"], 5)
        sample["presentmon"]["chain"] = 8
        self.assertFalse(x.trace_summary(trace, identity, 32, sample=sample)["display"]["available"])
        segments = [dict(display_epoch=1, chain=7), dict(display_epoch=2, chain=7)]
        sample.update(observe_rebind=True, hot_settings=[dict(sent_qpc=25)],
                      presentmon=dict(chain=None, segments=segments))
        observed = x.trace_summary(trace, identity, 32, sample=sample)
        self.assertFalse(observed["steady_state"])
        self.assertFalse(observed["display"]["available"])
        self.assertEqual(observed["display"]["segments"], segments)

    def test_timeout_only_closes_owned_process(self):
        with ExitStack() as stack:
            def mock(owner, name, **kwargs):
                return stack.enter_context(patch.object(owner, name, **kwargs))
            path = self.plan["source"]["path"]
            window = dict(path=path, pid=7, created=99, hwnd=4)
            mock(x.runner, "query_processes", return_value=[])
            proc = mock(x.subprocess, "Popen").return_value
            proc.pid, proc._handle, proc.returncode = 7, 45, 1
            proc.poll.return_value = None
            proc.wait.side_effect = [subprocess.TimeoutExpired("mock", 1), 1]
            mock(x.desktop, "_process_times", side_effect=[(99, 0, 0, 0), (99, 200, 0, 0)])
            mock(x.desktop, "_path", return_value=path)
            mock(x, "find_window", return_value=window)
            mock(x, "window_geometry", return_value={})
            mock(x.desktop, "ensure_foreground", return_value={})
            mock(x.desktop, "_same_handle", return_value=True)
            mock(x.desktop, "modules", return_value=[Path(os.environ["WINDIR"]) / "SysWOW64/opengl32.dll"])
            close = mock(x.desktop, "close_owned_or_terminate", return_value="owned_process_terminated")
            with self.assertRaises(subprocess.TimeoutExpired):
                x.execute(self.plan, self.out, None, stack)
            close.assert_called_once_with(dict(path=path, pid=7, created=99), window, timeout=8)
            self.assertEqual(json.loads((self.out / "exit.json").read_text())["status"], 1)

    def test_venv_launcher_must_belong_to_active_owner(self):
        self.args.output = str(self.out)
        marker = dict(status="Running", ownerPid=123, entry=str(Path(x.__file__).with_name("run-xonotic.ps1")))
        x.runner.dump(self.out / "artifact-lifecycle.json", marker)
        x.runner.dump(self.out / "inputs.json", self.plan)
        parent = dict(ProcessId=456, ParentProcessId=123, ExecutablePath=sys.executable)
        with (patch.object(os, "getppid", return_value=456),
              patch.object(x.runner, "query_processes", return_value=[parent]),
              patch.object(x.normal_process, "require_normal_context"),
              patch.object(x.runner, "runner_lock", return_value=nullcontext()),
              patch.object(x, "setup", side_effect=RuntimeError("bounded before launch"))):
            with self.assertRaisesRegex(RuntimeError, "bounded before launch"):
                x.run(self.args)
            parent["ParentProcessId"] = 654
            with self.assertRaisesRegex(ValueError, "lifecycle owner"):
                x.run(self.args)


if __name__ == "__main__":
    unittest.main()
