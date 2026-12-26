"""Only the isolated Python inheritance check changes its own CPU mask."""
from contextlib import ExitStack
import json
from pathlib import Path
import subprocess
import sys
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

import steam_game as game

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from project_temp import project_temporary_directory


class AffinityTests(unittest.TestCase):
    def setUp(self):
        self.stack = ExitStack()
        self.addCleanup(self.stack.close)
        self.out = Path(self.stack.enter_context(project_temporary_directory()))
        self.cfg = dict(game="just-cause-2", test_affinity_mask=0xfe, direct_steam_environment=True,
                        steam=str(self.out / "steam.exe"), executable=str(self.out / "JustCause2.exe"),
                        app_id="8190", startup_timeout=10)
        self.stack.enter_context(patch.object(sys, "argv", [game.runner.__file__, "--worker", str(self.out)]))
        self.group = self.mock(game.desktop.k, "GetActiveProcessorGroupCount", return_value=1)
        self.allowed = 0xffff
        self.current = self.allowed
        self.set_mask = self.mock(game, "_set_worker_affinity", side_effect=lambda value: setattr(self, "current", value))
        self.observed = {33: 0xfe, 44: 0xfe}
        self.read = self.mock(game, "_affinity_masks",
                              side_effect=lambda h: (self.current if h == -1 else self.observed[h], 0xffffffff))

    def mock(self, obj, name, **kwargs):
        return self.stack.enter_context(patch.object(obj, name, **kwargs))

    def receipt(self):
        return json.loads((self.out / "launch-affinity.json").read_text(encoding="utf-8"))

    def launch(self, stub=False):
        self.child = Mock(pid=20, _handle=44)
        self.child.poll.return_value = None
        original = self.child
        if stub:
            self.cfg.update(game="crysis64-dx10", app_id="17300", executable=str(self.out / "Crysis64.exe"),
                            crysis_launcher=dict(path=str(self.out / "Crysis.exe"), sha256="launcher"))
            original = Mock(pid=13, _handle=33)
            self.mock(game, "crysis_handoff", return_value=self.child)
            self.mock(game.runner, "sha", return_value="launcher")
        exe = self.cfg["executable"]
        self.mock(game.runner, "process_inventory", side_effect=lambda p: (
            [{"ExecutablePath": self.cfg["steam"]}] if Path(p) == Path(self.cfg["steam"]) else []))
        self.mock(game, "child_environment", return_value={"SteamAppId": self.cfg["app_id"]})
        self.mock(game.desktop, "_path", side_effect=lambda h: exe if h == 44 else self.cfg["crysis_launcher"]["path"])
        created = game.FILETIME_EPOCH + game.time.time_ns() // 100 + 10000000
        self.mock(game.desktop, "_process_times", return_value=(created, 0, 0, 0))
        self.mock(game.desktop, "process_path", return_value=exe)
        self.mock(game.desktop, "process_metrics", return_value={"created": created})
        self.mock(game.desktop, "same_process", return_value=True)
        self.mock(game.desktop, "window_alive", return_value=True)
        self.mock(game, "bound_windows", return_value=[dict(hwnd=55, title="fixture")])

        def start(*args, **kwargs):
            self.assertEqual(self.current, self.cfg.get("test_affinity_mask", self.allowed))
            return original

        self.mock(game.subprocess, "Popen", side_effect=start)
        self.session = SimpleNamespace(cfg=self.cfg, out=self.out, status={}, event=Mock())
        game.SteamSession.launch_direct_steam_game(self.session)

    def test_decimal_and_hex_only(self):
        for bad in ("", "-2", "0x0", "0", "0x100000000", "4294967296", "8_0", " 8", "1;2"):
            with self.assertRaises(ValueError):
                game.parse_test_affinity(bad)
        self.assertEqual(game.parse_test_affinity("0xFE"), 254)
        self.assertEqual(game.parse_test_affinity("254"), 254)
        self.assertEqual(game.parse_test_affinity("0XFFFFFFFE"), 4294967294)

    def test_default_no_access(self):
        self.cfg.pop("test_affinity_mask")
        self.launch()
        self.read.assert_not_called()
        self.set_mask.assert_not_called()
        self.assertFalse((self.out / "launch-affinity.json").exists())

    def test_worker_only_and_subset(self):
        for override in (dict(test_affinity_mask=0), dict(test_affinity_mask=True), dict(test_affinity_mask=0x10000),
                         dict(game="portal2"), dict(direct_steam_environment=False)):
            with self.assertRaises(ValueError), game.launch_affinity(self.cfg | override, self.out):
                self.fail("unexpected launch")
        with self.assertRaises(ValueError), game.launch_affinity(self.cfg, self.out / "foreign"):
            self.fail("unexpected worker")
        self.group.return_value = 2
        with self.assertRaises(RuntimeError), game.launch_affinity(self.cfg, self.out):
            self.fail("unexpected multi-group mask")
        self.set_mask.assert_not_called()

    def test_spawn_failure_restores_restricted_worker(self):
        with self.assertRaisesRegex(OSError, "spawn"), game.launch_affinity(self.cfg, self.out):
            raise OSError("spawn")
        self.assertEqual(self.current, self.allowed)
        self.assertTrue(self.receipt()["worker_restored"])

    def test_direct_game_and_window(self):
        self.launch()
        receipt = self.receipt()
        self.assertEqual(receipt["game"]["processors"], list(range(1, 8)))
        self.assertEqual(receipt["window"]["mask"], 0xfe)
        self.assertEqual(receipt["worker_after"], self.allowed)
        self.assertFalse(receipt["carrier_may_inherit"])

    def test_launcher_and_renderer_separate(self):
        self.cfg["carrier"] = dict(executable="mock")
        self.launch(stub=True)
        receipt = self.receipt()
        self.assertEqual((receipt["launcher"]["pid"], receipt["game"]["pid"]), (13, 20))
        self.assertTrue(receipt["carrier_may_inherit"])
        self.assertEqual(self.session.steam_game_child, self.child)

    def test_retains_bound_child_when_renderer_did_not_inherit(self):
        self.observed[44] = 0xffff
        with self.assertRaisesRegex(RuntimeError, "Unverified renderer"):
            self.launch(stub=True)
        self.assertEqual(self.receipt()["game"]["mask"], 0xffff)
        self.assertEqual(self.session.window["pid"], self.child.pid)
        self.assertTrue((self.out / "owned-process.json").is_file())

    def test_restore_error_never_orphans_game(self):
        def reject_restore(value):
            if value == self.allowed:
                raise OSError("restore")
            self.current = value
        self.set_mask.side_effect = reject_restore
        with self.assertRaisesRegex(RuntimeError, "worker restoration"):
            self.launch()
        self.assertFalse(self.receipt()["worker_restored"])
        self.assertEqual(self.session.steam_game_child, self.child)
        self.assertTrue((self.out / "owned-process.json").is_file())

    def test_stale_or_exited_handle_does_not_authorize_a_measurement(self):
        self.mock(game.desktop, "_process_times", return_value=(9, 10, 0, 0))
        self.mock(game.desktop, "_path", return_value=self.cfg["executable"])
        record = dict(requested=0xfe, worker_restored=True)
        game.observe_launch_affinity(record, "game", Mock(pid=20, _handle=44), self.cfg["executable"], 8)
        self.read.assert_not_called()
        self.assertIsNone(record["game"]["mask"])
        with self.assertRaises(RuntimeError):
            game.verify_launch_affinity(record, "game", dict(pid=20, created=9, path=self.cfg["executable"]))


class PythonInheritanceTest(unittest.TestCase):
    def test_disposable_worker_and_child(self):
        # Never change the unittest host. Both processes below are new
        # Python interpreters, with no game configuration or Steam launcher.
        script = """
import subprocess, sys, steam_game as game
old, system = game._affinity_masks(-1)
if game.desktop.k.GetActiveProcessorGroupCount() != 1 or old.bit_count() < 2:
    sys.exit(77)
requested = old & (old - 1)
try:
    game._set_worker_affinity(requested)
    child = subprocess.Popen([sys.executable, '-B', '-c',
                              'import steam_game; print(steam_game._affinity_masks(-1)[0])'],
                             stdout=subprocess.PIPE, creationflags=subprocess.CREATE_NO_WINDOW)
finally:
    game._set_worker_affinity(old)
value = child.communicate(timeout=15)[0]
if child.returncode or int(value) != requested or game._affinity_masks(-1) != (old, system):
    raise RuntimeError('Python affinity did not match')
"""
        result = subprocess.run([sys.executable, "-B", "-c", script], cwd=Path(__file__).parent,
                                creationflags=subprocess.CREATE_NO_WINDOW, timeout=30)
        if result.returncode == 77:
            self.skipTest("Requires at least two allowed processors in one group")
        self.assertEqual(result.returncode, 0)


if __name__ == "__main__":
    unittest.main()
