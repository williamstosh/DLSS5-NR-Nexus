from pathlib import Path
import struct
import sys
import unittest
from unittest.mock import patch

from PIL import Image

import steam_game
import stray_scene

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from project_temp import project_temporary_directory


class SteamLaunchTests(unittest.TestCase):
    def test_resolves_second_library_for_stray(self):
        profile = steam_game.PROFILES["stray"]
        with project_temporary_directory() as temporary:
            root = Path(temporary)
            steam = root / "Steam"
            (steam / "steamapps").mkdir(parents=True)
            lib = root / "Game library"
            (steam / "steamapps/libraryfolders.vdf").write_text(
                '"libraryfolders" { "1" { "path" "' + str(lib).replace("\\", "\\\\") + '" } }',
                encoding="utf-8")
            install = lib / "steamapps/common/Stray"
            exe = install / profile["exe"]
            exe.parent.mkdir(parents=True)
            exe.touch()
            manifest = lib / "steamapps/appmanifest_1332010.acf"
            manifest.write_text('"appid" "1332010" "installdir" "Stray" "buildid" "1"', encoding="utf-8")
            self.assertEqual(steam_game.discover_install(steam, profile), (install, exe, manifest, "1"))
            manifest.write_text('"appid" "1332010" "installdir" "AnotherGame"', encoding="utf-8")
            with self.assertRaisesRegex(RuntimeError, "Unexpected Steam"):
                steam_game.discover_install(steam, profile)

    def test_nonce_must_appear_once_as_an_argument(self):
        flag = "-NRNexusGameplayDiag=example"
        for cmd, valid in (("Game.exe " + flag, True), ('Game.exe "' + flag + '"', True),
                           ("Game.exe " + flag + flag, False), ("Game.exe " + flag + " " + flag, False),
                           ("Game.exe Other" + flag, False), (None, False)):
            with self.subTest(cmd=cmd):
                self.assertEqual(steam_game.has_flag(cmd, flag), valid)

    def test_binding_rechecks_exe_nonce_and_birth_before_authorizing_exit(self):
        exe = r"D:\Fixture\Stray.exe"
        cfg = dict(executable=exe)
        launch = dict(nonce="-proof=unique", after=100)
        row = dict(ProcessId=42, ExecutablePath=exe, CommandLine="game.exe -proof=unique")
        with (
            patch.object(steam_game.runner, "process_inventory", return_value=[row]),
            patch.object(steam_game.runner, "steam_launch_parent") as reread,
            patch.object(steam_game.desktop, "same_process", return_value=True),
        ):
            for leaf, created in ((row, 99), (row | {"CommandLine": "game.exe"}, 101),
                                  (row | {"ExecutablePath": r"D:\Other\Stray.exe"}, 101)):
                reread.return_value = (leaf, dict(created=created))
                self.assertIsNone(steam_game.find_owned(cfg, launch))
            reread.return_value = (row, dict(created=101))
            self.assertEqual(steam_game.find_owned(cfg, launch),
                             dict(pid=42, created=101, path=exe, hwnd=0, termination_authorized=True))


    def test_steam_uri_must_prove_request_ownership_before_live_launch(self):
        with (
            patch.object(sys, "argv", ["steam_game", "--game", "bridge-curse-dx12"]),
            patch.object(steam_game, "verify_write_scope") as verify,
            patch("sys.stderr"),
            self.assertRaises(SystemExit) as blocked,
        ):
            steam_game.main()
        self.assertEqual(blocked.exception.code, 2)
        verify.assert_not_called()

    def test_expired_launch_still_checks_for_late_owned_child(self):
        with project_temporary_directory() as temporary:
            out = Path(temporary)
            (out / "startup-pending.json").write_text('{"deadline": 1}', encoding="utf-8")
            with (
                patch.object(steam_game.time, "monotonic", return_value=2),
                patch.object(steam_game, "find_owned", return_value={"pid": 42}) as find_owned,
                patch.object(steam_game, "bound_windows", return_value=[]),
            ):
                self.assertEqual(steam_game.recover_launch({}, out, None), {"pid": 42})
            find_owned.assert_called_once_with({}, {"deadline": 1})


class StraySceneTests(unittest.TestCase):
    def test_gvas_zone_and_truncation(self):
        with project_temporary_directory() as temporary:
            save = Path(temporary) / "Data.sav"
            zone = stray_scene.DEAD_CITY.encode("utf-8") + b"\x00"
            marker = b"\x09\x00\x00\x00ZoneName\x00\x0d\x00\x00\x00NameProperty\x00"
            payload = b"GVAS" + marker + struct.pack("<IIBi", len(zone) + 4, 0, 0, len(zone)) + zone
            save.write_bytes(payload)
            self.assertEqual(stray_scene.saved_zone(save), stray_scene.DEAD_CITY)
            save.write_bytes(payload[:-1])
            with self.assertRaisesRegex(ValueError, "malformed"):
                stray_scene.saved_zone(save)

    def test_correlation_is_brightness_offset_invariant_and_flat_frames_fail(self):
        box = (0, 0, 64, 24)
        original, brighter = Image.new("L", (64, 24)), Image.new("L", (64, 24))
        original.putdata([i % 144 for i in range(64 * 24)])
        brighter.putdata([i % 144 + 45 for i in range(64 * 24)])
        first = stray_scene.vector(original, box)
        second = stray_scene.vector(brighter, box)
        self.assertAlmostEqual(sum(a * b for a, b in zip(first, second)), 1)
        self.assertFalse(any(stray_scene.vector(Image.new("L", (64, 24)), box)))

    def test_single_positive_frame_never_sends_input(self):
        now = [0]
        presses = []
        observations = iter([True, False, False])
        with patch.object(stray_scene, "matches", side_effect=lambda *_: (next(observations), [1])):
            with self.assertRaisesRegex(TimeoutError, "start-game"):
                stray_scene.navigate({}, lambda: Image.new("L", (2, 2)), lambda: presses.append(True),
                                     self.fail, .9, tick=lambda: now[0],
                                     sleep=lambda seconds: now.__setitem__(0, now[0] + seconds))
        self.assertFalse(presses)

    def test_confirm_once_per_recognized_menu_and_never_after_gameplay(self):
        now = [0]
        received = []
        matches = {name: [1] for name in stray_scene.REGIONS}
        def record(stage, _img, _result):
            received.append(stage)
        with (
            patch.object(stray_scene, "matches", return_value=(True, [1])),
            patch.object(stray_scene, "scores", return_value=[0]),
        ):
            stray_scene.navigate(matches, lambda: Image.new("L", (2, 2)),
                                 lambda: received.append("press"), record, 4,
                                 tick=lambda: now[0],
                                 sleep=lambda seconds: now.__setitem__(0, now[0] + seconds))
        self.assertEqual(received, ["start-game", "press", "slot", "press", "continue", "press", "gameplay"])


if __name__ == "__main__":
    unittest.main()
