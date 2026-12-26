"""DOOM 3 configuration and temporary deployment tests use only synthetic project-local files."""
import json
import os
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

import doom3
import guard
import runner


RAW = (b'// set r_windowWidth "1280"\r\nset r_swapInterval "1"\r\nset r_windowWidth "1280"\r\n'
       b'set r_windowHeight "720"\r\nset r_customWidth "1280"\r\nset r_customHeight "720"\r\n'
       b'set r_fullscreen "0"\r\nbind "Z" "_zoom"\r\n')


@unittest.skipUnless(os.name == "nt", "Exclusive Windows deployment handles")
class ProtectedStore(unittest.TestCase):
    def test_pre_roll_rechecks_source_and_carrier(self):
        source, carrier = {"hwnd": 99}, Mock()
        with (patch("desktop.ensure_foreground"), patch("desktop.require_foreground") as focus,
              patch("desktop._same_handle", return_value=True) as identity,
              patch("doom3.time.monotonic", side_effect=[5, 5.5, 6]),
              patch("doom3.time.sleep") as wait, patch("runner.dump") as record):
            doom3.pre_roll({"pre_roll_seconds": 1}, 1, source, self.out, carrier)
            self.assertEqual((focus.call_count, carrier.require_current.call_count), (2, 2))
            wait.assert_called_once_with(.25)
            record.assert_called_once()
            identity.return_value = False
            with self.assertRaisesRegex(RuntimeError, "Original process changed"):
                with patch("doom3.time.monotonic", return_value=10):
                    doom3.pre_roll({"pre_roll_seconds": 1}, 1, source, self.out, carrier)
            record.assert_called_once()

    def setUp(self):
        root = doom3.ROOT / "tmp/cross-api/doom3"
        root.mkdir(exist_ok=True, parents=True)
        fixture = Path(self.enterContext(tempfile.TemporaryDirectory(dir=root)))
        self.out = fixture / "test"
        self.out.mkdir()
        self.content = fixture / "Content"
        self.content.mkdir()
        self.saved = fixture / "Saved Games"
        self.cfg = self.saved / doom3.CONFIG
        self.cfg.parent.mkdir(parents=True)
        self.cfg.write_bytes(RAW)
        self.enterContext(patch.object(doom3, "saved_games", return_value=self.saved))

    def config(self):
        cfg = doom3.profile_data(self.cfg.parents[1])
        return doom3.config_plan(dict(config=str(cfg)), 3840, 2160)

    def test_only_requested_dimensions_change_and_restore_after_error(self):
        cfg = self.config()
        with self.assertRaisesRegex(RuntimeError, "interruption"), doom3.protected_config(cfg, self.out):
            changed = self.cfg.read_bytes()
            self.assertEqual(changed.count(b'"3840"'), 2)
            self.assertEqual(changed.count(b'"2160"'), 2)
            self.assertEqual(changed.replace(b'"3840"', b'"1280"').replace(b'"2160"', b'"720"'), RAW)
            self.assertEqual(runner.sha(self.cfg), cfg["selected_sha256"])
            with self.assertRaises(PermissionError):
                self.cfg.write_bytes(b"unowned")
            raise RuntimeError("interruption")
        self.assertEqual(self.cfg.read_bytes(), RAW)
        self.assertEqual(self.cfg.stat().st_mtime_ns, cfg["mtime_ns"])
        row, = json.loads((self.out / "profile/after.json").read_text())
        self.assertTrue(row["restored"] and row["identity_same"])
        self.assertEqual(row["observed_sha256"], cfg["selected_sha256"])

    def test_external_change_in_lock_handoff_keeps_both_versions(self):
        cfg = self.config()
        restore = guard._restore_config

        def race(*args, **kwargs):
            self.cfg.write_bytes(b"player edit")
            return restore(*args, **kwargs)

        with patch.object(guard, "_restore_config", race), self.assertRaisesRegex(RuntimeError, "recovery incomplete"):
            with doom3.protected_config(cfg, self.out):
                pass
        self.assertEqual(self.cfg.read_bytes(), b"player edit")
        before, = json.loads((self.out / "profile/before.json").read_text())
        after, = json.loads((self.out / "profile/after.json").read_text())
        self.assertFalse(after["restored"])
        self.assertEqual(Path(before["backup_path"]).read_bytes(), RAW)
        self.assertEqual(Path(after["observed_backup_path"]).read_bytes(), b"player edit")

    def test_original_settings_are_readable_but_not_writable_during_native_control(self):
        cfg = doom3.config_plan(dict(config=str(self.cfg)), 0, 0)
        with doom3.protected_config(cfg, self.out):
            self.assertEqual(self.cfg.read_bytes(), RAW)
            self.assertEqual(cfg["selected_sha256"], cfg["sha256"])
            with self.assertRaises(PermissionError):
                with self.cfg.open("r+b"):
                    self.fail("concurrent configuration writer was admitted")
        self.assertEqual(runner.sha(self.cfg), cfg["sha256"])
        self.assertEqual(self.cfg.stat().st_mtime_ns, cfg["mtime_ns"])

    def test_only_validated_window_tokens_reach_the_activation_contract(self):
        args = doom3.window_arguments(self.config())
        self.assertEqual(args, "+set r_windowWidth 3840 +set r_windowHeight 2160 +set r_customWidth 3840 "
                               "+set r_customHeight 2160 +set r_fullscreen 0")
        custom = doom3.window_arguments(dict(width=1920, height=1080))
        self.assertEqual(custom.count("1920"), 2)
        self.assertTrue(doom3.child_arguments('"F:\\Synthetic Game\\Doom3.exe" ' + args, args))
        self.assertFalse(doom3.child_arguments("Doom3.exe " + custom, args))
        self.assertFalse(doom3.child_arguments('Doom3.exe "' + args + '"', args))
        self.assertIsNone(doom3.child_arguments(None, args))
        for bad in (None, dict(width=0, height=0), dict(width="1920 +other", height=1080),
                    dict(width=1920, height=99999), dict(width=True, height=1080)):
            with self.assertRaises(ValueError):
                doom3.window_arguments(bad)
        with self.assertRaisesRegex(ValueError, "Unexpected Store activation"):
            doom3.activate(None, dict(configuration=self.config(), window_arguments=args + " +other"))

    def prepare_review(self, bridged):
        import desktop
        import hdr_region
        source = dict(pid=21, hwnd=54, created=100, path=str(self.content / doom3.GAME))
        settings = dict(root=str(doom3.ROOT), dll="synthetic", sha256="a" * 64,
                        module_sha256=runner.sha(Path(hdr_region.__file__)))
        target = dict(hdr_region=settings, hashes={})
        runner.dump(self.out / "inputs.json", target)
        carrier = None
        if bridged:
            exe = str(self.out / "NR-Nexus-Carrier/nexus-carrier.exe")
            child = dict(path=exe, pid=31, created=105, source_pid=21, source_hwnd=54, generation=1)
            carrier = Mock(identity=child, policy=dict(executable=exe, hashes={exe: "b" * 64}))
            runner.dump(self.out / "carrier-process.json", dict(source=source, carrier=child,
                                                               carrier_modules={exe: "b" * 64}))
        main = dict(hwnd=54, window_class="D3", visible=True, minimized=False, hung=False, enabled=True,
                    client_size=[1280, 720])
        self.enterContext(patch.object(doom3, "check_store_source"))
        self.enterContext(patch.object(doom3, "owned_windows", return_value=[main]))
        self.enterContext(patch.object(desktop, "ensure_foreground"))
        self.enterContext(patch.object(desktop, "require_foreground"))
        self.bounds = self.enterContext(patch.object(desktop, "client_screen_rect", return_value=(18, 85, 1298, 805)))
        self.enterContext(patch.object(hdr_region, "_output_window", return_value=81))
        self.enterContext(patch.object(hdr_region, "prepare", return_value=settings))
        self.enterContext(patch.object(hdr_region, "_preview", return_value=(b"fixture-preview", {})))
        self.read = self.enterContext(patch.object(hdr_region, "_read_region", return_value=(b"fixture", {})))
        return target, source, carrier

    def test_full_client_region_requires_same_owner_and_exact_carrier_coverage(self):
        target, source, carrier = self.prepare_review(True)
        with doom3.frame_review(self.out, target) as review:
            receipt = doom3.first_frame(review, target, 9, source, self.out, carrier)
        self.assertEqual(self.read.call_args.args[-2:], ((18, 85, 1298, 805), (18, 85, 1298, 805)))
        self.assertEqual((receipt["pid"], receipt["hwnd"], receipt["output_pid"], receipt["output_hwnd"]),
                         (21, 54, 31, 81))
        self.assertEqual((receipt["width"], receipt["height"]), (1280, 720))
        state = json.loads((review / "artifact-lifecycle.json").read_text())
        self.assertEqual(state["status"], "Passed")
        self.assertTrue(all(state["captureCleanupChecks"].values()))

    def test_native_obscured_client_does_not_fall_back_to_another_capture(self):
        target, source, _ = self.prepare_review(False)
        self.read.side_effect = RuntimeError("capture region obscured")
        with self.assertRaisesRegex(RuntimeError, "obscured"), doom3.frame_review(self.out, target) as review:
            doom3.first_frame(review, target, 9, source, self.out)
        self.assertEqual(self.read.call_count, 1)
        self.assertFalse(list(review.rglob("*.png")))
        self.assertEqual(json.loads((review / "artifact-lifecycle.json").read_text())["status"], "Failed")

    def test_partial_carrier_coverage_refused_before_read(self):
        target, source, carrier = self.prepare_review(True)
        self.bounds.side_effect = [(18, 85, 1298, 805), (18, 85, 1297, 805)]
        with self.assertRaisesRegex(RuntimeError, "exact D3 client"), doom3.frame_review(self.out, target) as review:
            doom3.first_frame(review, target, 9, source, self.out, carrier)
        self.read.assert_not_called()

    def test_reject_duplicate_missing_fullscreen_or_other_profile_data(self):
        for raw in (RAW + b'set r_windowWidth "1024"', RAW.replace(b"r_windowWidth", b"other"),
                    RAW.replace(b'r_fullscreen "0"', b'r_fullscreen "1"')):
            with self.assertRaises(ValueError):
                doom3.display_config(raw, 3840, 2160)
        for path in (self.cfg.parent / "savegames", self.cfg.parents[1] / "unknown"):
            path.mkdir()
            with self.assertRaisesRegex(ValueError, "saves"):
                self.config()
            path.rmdir()
        (self.cfg.parents[2] / "copy").hardlink_to(self.cfg)
        with self.assertRaisesRegex(ValueError, "independent"):
            self.config()

    def deployment(self):
        staged = self.out / doom3.PROXY
        staged.write_bytes(b"synthetic official proxy")
        cfg = dict(carrier=dict(hashes={str(staged): runner.sha(staged)}))
        self.enterContext(patch.object(doom3, "content_directory", return_value=self.content))
        return doom3.deploy_host(self.content, self.out, cfg)

    def test_only_two_temporary_files_and_no_links_to_game(self):
        with self.assertRaisesRegex(RuntimeError, "interruption"), self.deployment():
            self.assertEqual({p.name for p in self.content.iterdir()}, {"ReShade.ini", doom3.PROXY})
            proxy = self.content / doom3.PROXY
            self.assertFalse(proxy.samefile(self.out / doom3.PROXY))
            self.assertEqual((self.content / "ReShade.ini").read_text().splitlines(),
                             ["[INSTALL]", "BasePath=" + str(self.out)])
            with self.assertRaises(PermissionError):
                proxy.unlink()
            raise RuntimeError("interruption")
        self.assertEqual(list(self.content.iterdir()), [])
        self.assertEqual(json.loads((self.out / "deployment.json").read_text())["phase"], "restored")

    def test_preexisting_proxy_kept_and_partial_redirect_recovered(self):
        proxy = self.content / doom3.PROXY
        proxy.write_bytes(b"external")
        with self.assertRaises(FileExistsError), self.deployment():
            self.fail("unexpected deployment")
        self.assertEqual(proxy.read_bytes(), b"external")
        self.assertEqual(list(self.content.iterdir()), [proxy])

    def test_store_alias_bound_to_current_package_and_locked_content_identity(self):
        package = "Synthetic_1.0.0.0_x64__id"
        registered = self.out.parent / "registered" / package
        current = dict(full=package, family=doom3.FAMILY, location=str(registered))
        with (self.deployment(), patch.object(doom3, "registration", return_value=current),
              patch.object(doom3, "check_store_source") as held):
            target = dict(package=package, roots=[str(self.content), str(registered)],
                          bridge=dict(host=dict(dllSha256=runner.sha(self.content / doom3.PROXY))))
            pair = doom3.store_source_alias(target, 42, dict(pid=48), self.out)
            self.assertEqual(pair, (registered / doom3.PROXY, registered / doom3.GAME))
            self.assertEqual(held.call_count, 2)
            self.assertFalse(registered.exists())
            for change in (dict(full="other"), dict(family="wrong"), dict(location=str(self.out / package))):
                with patch.object(doom3, "registration", return_value=current | change), self.assertRaises(ValueError):
                    doom3.store_source_alias(target, 42, dict(pid=48), self.out)
            target["bridge"]["host"]["dllSha256"] = "0" * 64
            with self.assertRaisesRegex(ValueError, "protected deployment"):
                doom3.store_source_alias(target, 42, dict(pid=48), self.out)

    def test_official_only_base_rejects_other_modules_and_addon_search_overrides(self):
        host = self.out.parent / "ReShade64.dll"
        host.write_bytes(b"test")
        (self.out / doom3.PROXY).hardlink_to(host)
        receipt = dict(host=dict(path=str(host), dllSha256=runner.sha(host)))
        cfg = doom3.setup_control(self.out, receipt)
        self.assertEqual(cfg["carrier"]["hashes"], {str(self.out / doom3.PROXY): runner.sha(host)})
        ini = self.out / "ReShade.ini"
        original = ini.read_text()
        for setting in ("[ADDON]\nAddonPath=other\n", "[PROXY]\nEnableProxyLibrary=1\n", "[INSTALL]\nBasePath=..\n"):
            ini.write_text(original + setting)
            with self.assertRaisesRegex(ValueError, "Non-isolated"):
                doom3.check_control_base(self.out)
        ini.write_text(original)
        for name in ("other.addon64", "other.addon", "nexus-wgl64.dll", "NR-Nexus-Carrier"):
            path = self.out / name
            path.touch()
            with self.assertRaisesRegex(ValueError, "Non-isolated"):
                doom3.check_control_base(self.out)
            path.unlink()
        with self.assertRaisesRegex(ValueError, "ReShade-only"):
            doom3.control_plan(SimpleNamespace(official=host.parent, candidate="other", wgl=None, ini=None,
                                             fullscreen_mode=None, reflex=False))

    def test_official_wgl_pairs_package_alias_and_records_failed_main_context(self):
        package = doom3.FAMILY + "_fixture"
        registered = self.out.parent / "WindowsApps" / package
        target = dict(roots=[str(self.content), str(registered)], package=package, aumid=doom3.AUMID,
                      reshade_only=dict(host=dict(architecture="x64", edition="full-addon", fileVersion="6.9.1.2251",
                                                 dllSha256="0" * 64)))
        (self.out / "ReShade.ini").write_text("[GENERAL]\n")
        log = self.out / "ReShade.log"
        header = (f"ReShade version '6.9.1.2251' (64-bit) loaded from '{registered / 'OPENGL32.dll'}' "
                  f"into '{registered / doom3.GAME}'\n")
        log.write_text(header + "Redirecting wglCreateContext(hdc = 01)\nRedirecting wglDeleteContext(hglrc = 0)\n"
                       "wglChoosePixelFormatARB failed with error code 6.\n"
                       "Redirecting wglSetPixelFormat(hdc = FFFFFFFFA20120B1, iPixelFormat = -1, ppfd = 00)\n"
                       "wglSetPixelFormat failed with error code 87.\n")
        result = doom3.official_evidence(target, self.out)
        self.assertEqual(result["context_sizes"], [])
        self.assertEqual(result["formats"][0]["index"], -1)
        self.assertEqual([item["code"] for item in result["failures"]], [6, 87])
        log.write_text(header + "Loading add-on from 'other.addon64'\n")
        with self.assertRaisesRegex(ValueError, "Unexpected add-on"):
            doom3.official_evidence(target, self.out)
        log.write_text(header.replace(str(registered / doom3.GAME), str(self.content / doom3.GAME)))
        with self.assertRaisesRegex(ValueError, "same-package"):
            doom3.official_evidence(target, self.out)

    def test_main_window_never_selects_console_fake_or_ambiguous_windows(self):
        game = dict(hwnd=1, window_class="D3", visible=True, hung=False, minimized=False, client_size=[1280, 720])
        auxiliary = [dict(game, hwnd=2, window_class="D3_WinConsole"), dict(game, hwnd=3, window_class="D3_WGL_FAKE")]
        self.assertIsNone(doom3.main_window(auxiliary))
        self.assertEqual(doom3.main_window([*auxiliary, game]), game)
        self.assertIsNone(doom3.main_window([game, dict(game, hwnd=4)]))
        for change in (dict(hung=True), dict(minimized=True), dict(visible=False), dict(client_size=[64, 64])):
            self.assertIsNone(doom3.main_window([*auxiliary, game | change]))

    def test_window_timeline_tracks_only_owned_geometry_and_graphics_changes(self):
        import desktop
        owner = dict(path=str(self.content / doom3.GAME), pid=77, created=22)
        probe = doom3.WindowTimeline(8, owner, self.out)
        main = dict(hwnd=11, window_class="D3", visible=True, minimized=False, hung=False, client_size=[3840, 2160])
        console = dict(main, hwnd=10, window_class="D3_WinConsole", client_size=[1280, 720])
        with (patch.object(desktop, "_same_handle", side_effect=[True] * 6 + [False]),
              patch.object(desktop, "modules", side_effect=[[], ["irrelevant.dll"], ["opengl32.dll"]]),
              patch.object(doom3, "owned_windows", side_effect=[[console], [console], [console, main]]),
              patch.object(probe.stop, "wait")):
            probe.watch()
        self.assertIsNone(probe.error)
        rows = [json.loads(line) for line in (self.out / "window-timeline.jsonl").read_text().splitlines()]
        self.assertEqual([row["windows"] for row in rows], [[console], [console, main]])
        self.assertEqual(rows[-1]["graphics_modules"], ["opengl32.dll"])
        self.assertEqual((rows[-1]["pid"], rows[-1]["created"]), (77, 22))

    def test_exit_code_uses_original_held_handle_and_verified_lifetime(self):
        import desktop
        kernel = Mock()
        kernel.GetProcessId.return_value = 40

        def read(handle, value):
            self.assertEqual(handle, 11)
            value._obj.value = 0xC0000005
            return True
        kernel.GetExitCodeProcess.side_effect = read
        with (patch.object(desktop, "k", kernel), patch.object(desktop, "_running", return_value=False),
              patch.object(desktop, "_process_times", return_value=(100, 200, 0, 0))):
            result = doom3.exit_receipt(11, dict(pid=40, created=100))
            self.assertEqual(result["exit_hex"], "0xC0000005")
            for target in (dict(pid=40, created=101), dict(pid=41, created=100)):
                with self.assertRaisesRegex(RuntimeError, "held process"):
                    doom3.exit_receipt(11, target)

    def test_wrong_transfer_or_client_fails_even_if_both_have_displayed_frames(self):
        cfg = self.config()
        for actual in ([1280, 720], [3840, 2160]):
            with self.assertRaises(RuntimeError):
                doom3.verify_resolution(cfg, dict(source_geometry=dict(client_size=actual),
                                                    transfer=dict(width=1280, height=720)))
        good = dict(source_geometry=dict(client_size=[3840, 2160]), output_geometry=dict(client_size=[3840, 2160]),
                    transfer=dict(width=3840, height=2160, output_width=3840, output_height=2160))
        doom3.verify_resolution(cfg, good)
        good["transfer"]["output_width"] = 1280
        with self.assertRaisesRegex(RuntimeError, "Carrier output"):
            doom3.verify_resolution(cfg, good)

    def test_system_data_opaque_and_only_exact_managed_names_accepted(self):
        local = self.out / "Local"
        package = local / "Packages" / doom3.FAMILY
        system = package / "SystemAppData"
        for name in ("AppData", "LocalState", "LocalCache", "RoamingState", "Settings",
                     "SystemAppData/Helium", "SystemAppData/wgs"):
            (package / name).mkdir(parents=True)
        opaque = system / "wgs/managed"
        opaque.write_bytes(b"untouched")
        (package / "Settings/settings.dat").write_bytes(b"untouched")
        identity = dict(sid="test", documents=str(self.out / "Docs"))
        with patch.dict(os.environ, LOCALAPPDATA=str(local), APPDATA=str(self.out / "Roaming")):
            data = doom3.user_data(self.content, identity)
            self.assertEqual(data["SystemAppData"], ["Helium", "wgs"])
            self.assertEqual(data["config"], str(self.cfg))
            (system / "unknown").mkdir()
            with self.assertRaisesRegex(ValueError, "system data"):
                doom3.user_data(self.content, identity)
        self.assertEqual(opaque.read_bytes(), b"untouched")
        self.assertEqual((package / "Settings/settings.dat").read_bytes(), b"untouched")
