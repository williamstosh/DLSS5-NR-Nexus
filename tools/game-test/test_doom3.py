"""Synthetic activation, data protection, capture and teardown tests. No desktop or package operations."""

from argparse import Namespace
from contextlib import ExitStack, nullcontext
import json
from pathlib import Path
import sys
import unittest
from unittest.mock import Mock, patch
from xml.etree import ElementTree as ET

import doom3 as d


class Doom3Tests(unittest.TestCase):
    def setUp(self):
        self.root = Path("X:/XboxGames/DOOM 3/Content")
        self.activation = dict(before=100, after=110, pid=50)
        self.helper = dict(path=str(self.root / d.LAUNCHER), pid=50, created=103)
        self.game = dict(path=str(self.root / d.GAME), pid=60, created=120)
        self.runner = Mock()
        self.desktop = Mock()
        self.capture = Mock()
        self.enterContext(patch.dict(sys.modules, runner=self.runner, desktop=self.desktop,
                                     normal_process=Mock(), carrier_capture=self.capture))

    def test_same_registered_package_and_exact_game(self):
        package = dict(version="1.0.0.0", publisher="test")
        identity = '<Identity Name="BethesdaSoftworks.Doom32004" Publisher="test" Version="1.0.0.0" ProcessorArchitecture="x64"/>'
        appx = ('<Package xmlns="urn:test">' + identity + '<Applications><Application Id="Game" '
                'Executable="GameLaunchHelper.exe"/></Applications></Package>')
        game = ('<Game>' + identity + '<ExecutableList><Executable Id="Game" Name="Doom3.exe"/></ExecutableList>'
                '<DesktopRegistration><ProcessorArchitecture>x64</ProcessorArchitecture></DesktopRegistration></Game>')
        with patch.object(d.guard, "_plain_path", side_effect=lambda path, **kwargs: path):
            for launcher, exe, expected in ((appx, game, True), (appx.replace("Helper", "Other"), game, False),
                                             (appx, game.replace("Doom3.exe", "Doom3BFG.exe"), False),
                                             (appx, game.replace("1.0.0.0", "1.1.0.0"), False)):
                trees = [ET.ElementTree(ET.fromstring(s)) for s in (launcher, exe)]
                with patch.object(d.ET, "parse", side_effect=trees):
                    if expected:
                        self.assertEqual(len(d.manifests(self.root, package)), 2)
                    else:
                        with self.assertRaises(ValueError):
                            d.manifests(self.root, package)

    def test_only_exact_store_mapping(self):
        target = Path("X:/WpSystem/test-user/AppData/Local/Packages") / d.FAMILY / "LocalState"
        d.verify_data_root(Path("unused"), target, "\\\\?\\" + str(target))
        for wrong in (target.parent / "LocalCache", str(target).replace("test-user", "other-user"),
                      str(target).replace(d.FAMILY, "other-package"), "C:/other"):
            with self.assertRaises(ValueError):
                d.verify_data_root(Path("unused"), target, str(wrong))

    def test_reject_existing_data_before_any_activation(self):
        with (patch.object(d.guard, "_plain_path", side_effect=lambda p, **kw: p),
              patch.object(d, "registration", return_value={}), patch.object(d, "manifests", return_value=[]),
              patch.object(Path, "iterdir", return_value=[]), patch.object(d, "activate") as activate,
              patch.object(d, "user_data", return_value={"SystemAppData": 1})):
            with self.assertRaisesRegex(ValueError, "protection plan"):
                d.plan(self.root)
            activate.assert_not_called()

    def test_activation_identity_and_overlap(self):
        direct = dict(self.game, pid=50, created=102)
        self.assertTrue(d.proven(self.activation, direct, direct))
        self.assertTrue(d.proven(self.activation, self.helper, self.game, 50, 121))
        for root, leaf, parent, exited in (
            (direct, dict(direct, created=103), None, 0),
            (dict(self.helper, created=99), self.game, 50, 0),
            (dict(self.helper, created=111), self.game, 50, 0),
            (self.helper, self.game, 49, 0),
            (self.helper, self.game, 50, 119),
            (self.helper, dict(self.game, created=100), 50, 0),
            (self.helper, dict(self.game, path="unrelated.exe"), 50, 0),
        ):
            self.assertFalse(d.proven(self.activation, root, leaf, parent, exited))

    def test_recheck_child_after_inventory_and_require_unique_match(self):
        self.runner.process_inventory.return_value = [dict(ProcessId=60)]
        row = dict(ProcessId=60, ParentProcessId=50, ExecutablePath=self.game["path"])
        self.desktop._process_times.return_value = (103, 121, 0, 0)
        self.desktop.same_process.return_value = True
        with (ExitStack() as stack, patch.object(d, "activate", return_value=(self.activation, (11, self.helper))),
              patch.object(d, "hold", return_value=(12, self.game))):
            self.runner.steam_launch_parent.return_value = (row, dict(created=120))
            self.assertEqual(d.bind(stack, {}, Path("out")), (12, self.game))
            self.runner.steam_launch_parent.return_value = (row, dict(created=121))
            with self.assertRaisesRegex(RuntimeError, "overlap"):
                d.bind(stack, {}, Path("out"))
            self.runner.process_inventory.return_value *= 2
            with self.assertRaisesRegex(RuntimeError, "Ambiguous"):
                d.bind(stack, {}, Path("out"))

    def test_cim_package_alias_keeps_the_verified_desktop_path(self):
        package = "BethesdaSoftworks.Doom32004_1.0.0.0_x64__3275kfvn8vcwc"
        registered = Path("C:/Program Files/WindowsApps") / package
        target = dict(package=package, aumid=d.AUMID, roots=[str(self.root), str(registered)])
        alias = str(registered / d.GAME)
        row = dict(ProcessId=60, ParentProcessId=50, ExecutablePath=alias)
        self.runner.process_inventory.return_value = [dict(ProcessId=60)]
        self.runner.steam_launch_parent.return_value = row, dict(created=120)
        self.desktop.k.OpenProcess.return_value = 12
        self.desktop.k.GetPackageFullName.side_effect = lambda _, size, name: setattr(name, "value", package) or 0
        self.desktop._path.return_value = self.game["path"]
        self.desktop._process_times.side_effect = lambda h: (103, 121, 0, 0) if h == 11 else (120, 0, 0, 0)
        self.desktop.same_process.return_value = self.desktop._same_handle.return_value = True

        with (ExitStack() as stack, patch.object(d, "activate", return_value=(self.activation, (11, self.helper)))):
            self.assertEqual(d.bind(stack, target, Path("out")), (12, self.game))
            self.desktop._same_handle.assert_called_once_with(12, self.game)
            for change in (dict(ProcessId=61), dict(ParentProcessId=49), dict(ExecutablePath=None),
                           dict(ExecutablePath=str(registered / d.LAUNCHER)),
                           dict(ExecutablePath=str(registered / "subdir" / d.GAME)),
                           dict(ExecutablePath=str(registered.parent / "other" / d.GAME)),
                           dict(ExecutablePath=str(self.root.parent / d.GAME))):
                self.runner.steam_launch_parent.return_value = row | change, dict(created=120)
                with self.assertRaisesRegex(RuntimeError, "overlap"):
                    d.bind(stack, target, Path("out"))
            self.runner.steam_launch_parent.return_value = row, dict(created=120)
            self.desktop._same_handle.return_value = False
            with self.assertRaisesRegex(RuntimeError, "overlap"):
                d.bind(stack, target, Path("out"))
            self.desktop._same_handle.return_value = True
            self.desktop.same_process.return_value = False
            with self.assertRaisesRegex(RuntimeError, "overlap"):
                d.bind(stack, target, Path("out"))
            self.desktop.same_process.return_value = True
            self.desktop._process_times.side_effect = lambda h: (103, 119, 0, 0) if h == 11 else (120, 0, 0, 0)
            with self.assertRaisesRegex(RuntimeError, "overlap"):
                d.bind(stack, target, Path("out"))
            self.desktop.k.GetPackageFullName.side_effect = lambda _, size, name: setattr(name, "value", "other") or 0
            with self.assertRaisesRegex(ValueError, "registered package"):
                d.bind(stack, target, Path("out"))
        self.desktop.close_owned_or_terminate.assert_not_called()

    def test_alias_requires_exact_preverified_pair(self):
        registered = Path("C:/Program Files/WindowsApps/registered_package")
        target = dict(package=registered.name, aumid=d.AUMID, roots=[str(self.root), str(registered)])
        actual, alias = self.game["path"], str(registered / d.GAME)
        self.assertTrue(d.game_image_matches(target, alias, actual))
        for change in (dict(package="other"), dict(aumid="Other!Game"), dict(roots=[str(self.root)]),
                       dict(roots=[*target["roots"], "C:/other"])):
            self.assertFalse(d.game_image_matches(target | change, actual, alias))

    def test_modules_do_not_imply_rendering_api(self):
        def machine(handle, process, native):
            process._obj.value, native._obj.value = 0, 0x8664
            return True
        self.desktop.k.IsWow64Process2.side_effect = machine
        self.desktop.modules.return_value = ["opengl32.dll", "D3D11.dll", "other.dll"]
        self.capture.collector.return_value = nullcontext(Mock())
        self.capture.clock.side_effect = [1000, 1, 4000, 4001]
        self.capture.output_packets.side_effect = RuntimeError("No unique displayed swapchain")
        result = d.observe(11, dict(self.game, hwnd=200), Path("out"), 3)
        self.assertEqual(result["bits"], 64)
        self.assertEqual(result["graphics_modules"], ["d3d11.dll", "opengl32.dll"])
        self.assertIsNone(result["graphics_api"])
        self.assertIsNone(result["displayed_route"])

    def test_exit_authority_only_after_binding(self):
        out = d.ROOT / "tmp/cross-api/doom3/synthetic"
        marker = dict(status="Running", entry=str(Path(d.__file__).with_name("run-doom3.ps1")), ownerPid=9)
        target = {"hashes": {}}
        self.runner.runner_lock.side_effect = nullcontext
        self.runner.acceptance_owner_is_parent.return_value = True
        self.desktop._same_handle.return_value = True
        self.desktop.windows.return_value = [dict(self.game, hwnd=200)]
        self.desktop.u.IsIconic.return_value = self.desktop.u.IsHungAppWindow.return_value = False
        self.desktop._wait_exit.return_value = True
        with (patch.object(d.guard, "_plain_path", side_effect=lambda p, **kw: p),
              patch.object(d.guard, "ProtectedFiles", side_effect=lambda *a: nullcontext(Mock(manifest=[]))),
              patch.object(d.guard, "_open_reader", return_value=(1, None)),
              patch.object(d.guard, "_kernel", Mock()), patch.object(d, "registration"),
              patch.object(d, "plan", return_value=target), patch.object(d, "user_data", return_value={}),
              patch.object(d, "WindowTimeline", return_value=Mock(wait_main=Mock(return_value=dict(self.game, hwnd=200)))),
              patch.object(d, "exit_receipt", return_value=dict(exit_code=0)),
              patch.object(Path, "read_text", side_effect=[json.dumps(marker), json.dumps(target)] * 2),
              patch.object(d, "bind", side_effect=[RuntimeError("unowned"), (11, self.game)]),
              patch.object(d, "observe", side_effect=RuntimeError("capture failed"))):
            args = Namespace(content=self.root, output=out, seconds=3)
            with self.assertRaisesRegex(RuntimeError, "unowned"):
                d.run(args)
            self.desktop.close_owned_or_terminate.assert_not_called()
            with self.assertRaisesRegex(RuntimeError, "capture failed"):
                d.run(args)
            self.desktop.close_owned_or_terminate.assert_called_once_with(self.game, dict(self.game, hwnd=200))
            self.assertEqual(self.runner.wait_for_fixture_exit.call_count, 2)


if __name__ == "__main__":
    unittest.main()
