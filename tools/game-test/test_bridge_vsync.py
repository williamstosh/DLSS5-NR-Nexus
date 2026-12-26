"""DRS transaction tests with an in-memory store. No real driver writes or processes."""

from contextlib import contextmanager, nullcontext, redirect_stdout
from copy import deepcopy
from io import StringIO
import json
from pathlib import Path
import sys
import unittest
from unittest.mock import Mock, patch

import bridge_vsync as tool

sys.path.insert(0, str(tool.ROOT / "tools"))
from project_temp import project_temporary_directory


SHARED = "Metrologic X4Metrolog"


def entry(name, predefined=False):
    return dict(name=tool.key(name), predefined=predefined, conditional=False, metadata=tool.digest(["test", str(name)]))


def vsync(value, location=0):
    return dict(value=value, location=location, predefined=False)


class Store:
    def __init__(self):
        self.shared = dict(name=SHARED, predefined=True, protected=False, settings=1, settings_hash="other",
                           only_vsync=False, vsync=vsync(tool.VALUES["on"], 1), applications=[
                               entry("x*metrolog.exe", True), entry("x4.exe", True), entry("x4viewer.exe", True)])
        self.profiles = {SHARED: deepcopy(self.shared)}
        self.global_profile = dict(current=dict(vsync=vsync(tool.VALUES["on"])), base=dict(settings_hash="baseline"))
        self.events = []
        self.side_effect = self.on_save = None

    @contextmanager
    def session(self, access="read"):
        self.events.append(access)
        yield FakeDRS(self, access)


class FakeDRS:
    def __init__(self, store, access):
        self.store, self.access = store, access
        self.profiles, self.global_profile = deepcopy(store.profiles), deepcopy(store.global_profile)

    def globals(self):
        return deepcopy(self.global_profile)

    def profile(self, name):
        return deepcopy(self.profiles.get(name))

    def application(self, path):
        path = Path(path)
        for p in reversed(list(self.profiles.values())):
            for app in p["applications"]:
                if app["name"] in (tool.key(path), path.name.lower()) or (
                        app["name"] == "x*metrolog.exe" and path.name.lower() in tool.XONOTIC | {"x4metrolog.exe"}):
                    return dict(profile=p["name"], match=deepcopy(app), vsync=deepcopy(p["vsync"]))
        return None

    def create(self, name, image, value):
        assert self.access in ("probe", "apply") and name not in self.profiles
        self.store.events.append("create")
        self.profiles[name] = dict(name=name, gpu=0, predefined=False, protected=False, applications=[entry(image)],
                                   settings=1, only_vsync=True, vsync=vsync(value))
        if self.store.side_effect:
            self.store.side_effect(self, self.profiles[name])

    def remove(self, target, value):
        assert self.access == "restore" and tool.owned(self.profiles[target["name"]], target, value)
        self.store.events.append("remove")
        del self.profiles[target["name"]]

    def save(self):
        assert self.access in ("apply", "restore")
        self.store.events.append("save")
        self.store.profiles = deepcopy(self.profiles)
        self.store.global_profile = deepcopy(self.global_profile)
        if self.store.on_save:
            self.store.on_save(self.access)


class BridgeVSyncTest(unittest.TestCase):
    def setUp(self):
        scratch = project_temporary_directory()
        self.addCleanup(scratch.cleanup)
        self.root = Path(scratch.name)
        self.run = self.root / "journal"
        self.receipt = self.run / "vsync.json"
        self.game = self.root / "xonotic-x86-wgl.exe"
        self.game.touch()
        self.carrier = self.root / "NR-Nexus-Carrier" / "nexus-carrier.exe"
        self.images = ["--image", str(self.game), "--image", str(self.carrier)]
        self.args = ["--vsync", "off", *self.images]
        self.command = ["pwsh.exe", "-NoProfile", "-File", "fixture.ps1", "--"]
        self.store = Store()
        self.enterContext(patch.object(tool, "session", self.store.session))
        self.enterContext(patch.object(tool, "exclusive", nullcontext))
        self.idle = self.enterContext(patch.object(tool, "require_idle"))
        self.birth = self.enterContext(patch.object(tool, "runner_birth", return_value=763142))
        self.process = Mock(pid=33)
        self.process.wait.return_value = 0
        self.spawn = self.enterContext(patch.object(tool.subprocess, "Popen", return_value=self.process))
        self.output = self.enterContext(redirect_stdout(StringIO()))

    def execute(self, args=None):
        return tool.main([*(args if args is not None else self.args), "--run", str(self.run), "--", *self.command])

    def read(self):
        return json.loads(self.receipt.read_text(encoding="utf-8"))

    def assert_baseline(self):
        self.assertEqual(self.store.profiles, {SHARED: self.store.shared})

    def test_preview_never_opens_a_writable_session(self):
        self.assertEqual(tool.main(["--preview", *self.args]), 0)
        self.assertEqual(self.store.events, ["read"])
        data = json.loads(self.output.getvalue())
        self.assertEqual([t["action"] for t in data["targets"]], ["shadow", "create"])
        self.assertEqual(len(data["guards"]["probes"]), 5)
        self.spawn.assert_not_called()

    def test_probe_discards_all_before_exit(self):
        self.assertEqual(tool.main(["--probe", *self.args]), 0)
        self.assertEqual(self.store.events, ["probe", "create", "create", "read", "read"])
        self.assertEqual(json.loads(self.output.getvalue())["phase"], "discarded")
        self.spawn.assert_not_called()
        self.assert_baseline()

    def test_existing_shared_profile_is_not_reassigned_or_modified(self):
        self.store.profiles[SHARED]["applications"][0] = entry(self.game, True)
        with self.assertRaisesRegex(RuntimeError, "not eligible"):
            self.execute()
        self.assertEqual(self.store.events, ["apply"])
        self.spawn.assert_not_called()

    def test_existing_requested_value_is_a_noop(self):
        self.assertEqual(self.execute(["--vsync", "on", *self.images]), 0)
        for action in ("save", "create", "remove"):
            self.assertNotIn(action, self.store.events)
        self.assertEqual(self.read()["phase"], "restored")
        self.assert_baseline()

    def test_unsafe_staging_is_never_saved(self):
        def lose_absolute_path(db, p):
            p["applications"][0]["name"] = Path(p["applications"][0]["name"]).name

        def mutate_global(db, p):
            db.global_profile["base"]["settings_hash"] = "modified"

        def detach_wildcard(db, p):
            db.profiles[SHARED]["applications"] = []

        def attach_sibling(db, p):
            p["applications"].append(entry("unrelated.exe"))

        def no_priority(db, p):
            db.profiles[SHARED] = db.profiles.pop(SHARED)

        for effect in (lose_absolute_path, mutate_global, detach_wildcard, attach_sibling, no_priority):
            with self.subTest(effect=effect.__name__):
                self.store.side_effect = effect
                with self.assertRaises(RuntimeError):
                    tool.main(["--probe", *self.args])
                self.assertNotIn("save", self.store.events)
                self.assert_baseline()
        self.spawn.assert_not_called()

    def test_nonzero_command_status_restores_and_preserves_external_changes(self):
        def wait():
            data = self.read()
            self.assertEqual((data["phase"], data["command_pid"]), ("active", 33))
            self.assertEqual(len(self.store.profiles), 3)
            self.assertEqual(self.store.profiles[SHARED], self.store.shared)
            for target in data["targets"]:
                self.assertTrue(tool.owned(self.store.profiles[target["name"]], target, tool.VALUES["off"]))
            self.store.global_profile["base"]["settings_hash"] = "concurrent"
            return 17

        self.process.wait.side_effect = wait
        self.assertEqual(self.execute(), 17)
        self.assertEqual(self.store.events.count("save"), 2)
        self.spawn.assert_called_once_with(self.command, creationflags=tool.subprocess.CREATE_NO_WINDOW)
        self.assertEqual(self.store.global_profile["base"]["settings_hash"], "concurrent")
        self.assert_baseline()
        report = self.read()
        self.assertEqual((report["phase"], report["exit_code"]), ("restored", 17))
        self.assertFalse(report["restoration"]["original_guards"])
        self.assertTrue(report["restoration"]["original_routes"])

    def test_spawn_failure_restores_profiles(self):
        self.spawn.side_effect = FileNotFoundError("fake runner")
        with self.assertRaisesRegex(FileNotFoundError, "fake runner"):
            self.execute()
        self.assertTrue(self.read()["restoration"]["original_associations"])
        self.assert_baseline()

    def test_interruption_waits_for_protected_runner(self):
        self.process.wait.side_effect = [KeyboardInterrupt(), KeyboardInterrupt(), 1]
        with self.assertRaises(KeyboardInterrupt):
            self.execute()
        self.assertEqual(self.process.wait.call_count, 3)
        self.assertEqual(self.read()["exit_code"], 1)
        self.assert_baseline()

    def test_save_error_with_persistent_effect_rolls_back(self):
        def save(access):
            if access == "apply":
                self.assertEqual(self.read()["phase"], "prepared")
                raise RuntimeError("uncertain save")
        self.store.on_save = save
        with self.assertRaisesRegex(RuntimeError, "uncertain save"):
            self.execute()
        self.spawn.assert_not_called()
        self.assert_baseline()

    def test_shared_or_edited_temporary_profiles_are_not_deleted(self):
        def wait():
            target, other = self.read()["targets"]
            self.store.profiles[target["name"]]["applications"].append(entry("other.exe"))
            self.store.profiles[other["name"]]["settings"] += 1
            return 0
        self.process.wait.side_effect = wait
        with self.assertRaisesRegex(RuntimeError, "incomplete cleanup"):
            self.execute()
        self.assertEqual(self.read()["phase"], "conflict")
        self.assertEqual(len(self.read()["restoration"]["conflicts"]), 2)
        with self.assertRaisesRegex(RuntimeError, "incomplete cleanup"):
            tool.main(["--recover", "--run", str(self.run)])
        self.assertNotIn("remove", self.store.events)
        self.assertEqual(self.store.events.count("save"), 1)

    def test_changed_vsync_retains_edited_profile_only(self):
        def wait():
            target = self.read()["targets"][0]
            self.store.profiles[target["name"]]["vsync"] = vsync(tool.VALUES["on"])
            return 0
        self.process.wait.side_effect = wait
        with self.assertRaisesRegex(RuntimeError, "incomplete cleanup"):
            self.execute()
        report = self.read()
        first, second = report["targets"]
        self.assertEqual(report["restoration"]["conflicts"], [first["name"]])
        self.assertEqual(report["restoration"]["retired"], [second["name"]])
        self.assertEqual(self.store.profiles[first["name"]]["vsync"], vsync(tool.VALUES["on"]))
        self.assertEqual(self.store.profiles[SHARED], self.store.shared)

    def test_change_after_save_blocks_launch_and_reverts_own_targets_only(self):
        def save(access):
            if access == "apply":
                self.store.global_profile["base"]["settings_hash"] = "external"
        self.store.on_save = save
        with self.assertRaisesRegex(RuntimeError, "global"):
            self.execute()
        self.spawn.assert_not_called()
        self.assertEqual(self.store.global_profile["base"]["settings_hash"], "external")
        self.assert_baseline()

    def test_recovery_waits_for_orphaned_runner_but_ignores_reused_pid(self):
        self.process.wait.side_effect = OSError("wait failed")
        with self.assertRaisesRegex(RuntimeError, "still running"):
            self.execute()
        self.assertEqual(self.read()["phase"], "active")
        with self.assertRaisesRegex(RuntimeError, "still running"):
            tool.main(["--recover", "--run", str(self.run)])
        self.assertEqual(self.store.events.count("save"), 1)
        self.birth.return_value += 1
        self.assertEqual(tool.main(["--recover", "--run", str(self.run)]), 0)
        self.assert_baseline()

    def test_recover_after_active_game_block_is_idempotent(self):
        self.idle.side_effect = [None, RuntimeError("still running"), None]
        with self.assertRaisesRegex(RuntimeError, "still running"):
            self.execute()
        self.assertEqual(self.read()["phase"], "finished")
        for _ in range(2):
            self.assertEqual(tool.main(["--recover", "--run", str(self.run)]), 0)
        self.assert_baseline()
        self.assertEqual(self.store.events.count("save"), 2)
        self.assertEqual(self.read()["phase"], "restored")

    def test_reject_corrupted_recovery_target(self):
        self.idle.side_effect = [None, RuntimeError("still running")]
        with self.assertRaises(RuntimeError):
            self.execute()
        data = self.read()
        data["targets"][0]["name"] = SHARED
        for update_digest in (False, True):
            if update_digest:
                data["plan_sha256"] = tool.plan_digest(data)
            self.receipt.write_text(json.dumps(data), encoding="utf-8")
            with self.assertRaises(ValueError):
                tool.main(["--recover", "--run", str(self.run)])
        self.assertNotIn("remove", self.store.events)

    def test_reject_ineligible_images(self):
        for path in ("relative.exe", self.root / "wild*.exe", self.root / "missing.exe", self.game.with_suffix(".dll")):
            with self.subTest(path=path), self.assertRaises(ValueError):
                tool.executable(path)
        self.assertEqual(tool.executable(self.root / "future" / "source_app.exe").name, "source_app.exe")
        self.assertEqual(self.store.events, [])


if __name__ == "__main__":
    unittest.main()
