import json
import os
from pathlib import Path
import sys
import subprocess
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from project_temp import project_temporary_directory
from unittest.mock import patch


OFFLINE = Path(__file__).resolve().parents[1] / "tools" / "offline"
sys.path.insert(0, str(OFFLINE))
import output_lifecycle


class OutputLifecycleTests(unittest.TestCase):
    def setUp(self):
        environment = patch.dict(output_lifecycle.os.environ, {"NR_NEXUS_TEST_KEEP_RAW": "0",
                                                              "NR_NEXUS_TEST_BUDGET_BYTES": "0"})
        environment.start()
        self.addCleanup(environment.stop)

    def test_game_capture_requires_a_fresh_repository_output(self):
        with project_temporary_directory() as temp:
            root = Path(temp)
            with self.assertRaises(ValueError):
                output_lifecycle.open_game_capture(root, root / 'unmanaged/run')
            run = output_lifecycle.open_game_capture(root, root / 'tmp/capture')
            self.assertEqual(output_lifecycle._read(run)['artifactKind'], output_lifecycle.GAME_CAPTURE_KIND)
            with self.assertRaises(FileExistsError):
                output_lifecycle.open_game_capture(root, run)

    def test_game_capture_cleanup_keeps_unlisted_data_and_pinned_raw(self):
        for keep_raw in ('0', '1'):
            with self.subTest(keep_raw=keep_raw), project_temporary_directory() as temp:
                root = Path(temp)
                run = root / 'tmp/capture'
                with patch.dict(output_lifecycle.os.environ, {'NR_NEXUS_TEST_KEEP_RAW': keep_raw}):
                    output_lifecycle.open_game_capture(root, run)
                work = run / output_lifecycle.CAPTURE_WORK
                work.mkdir()
                raw, sample = work / 'raw.rgba', work / 'key-frame.rgba'
                raw.write_bytes(b'transient')
                sample.write_bytes(b'necessary sample')
                (run / 'trace.etl').write_bytes(b'unique raw source')
                (run / 'result.json').write_text('{}')
                with self.assertRaisesRegex(RuntimeError, 'verified capture'):
                    output_lifecycle.finish(run, 'Passed')
                self.assertTrue(output_lifecycle.finish_game_capture(run, 'Passed',
                    collectors_stopped=True, game_exited=True, originals_restored=True, retained=[sample]))
                state = output_lifecycle._read(run)
                self.assertEqual(state['status'], 'Passed')
                self.assertEqual([record['path'] for record in state['cleanup']],
                                 ['capture-work/raw.rgba'] if keep_raw == '0' else [])
                state['ownerPid'] = 2**31 - 1
                output_lifecycle._write(run, state)
                output_lifecycle.maintain_workspace(root)
                output_lifecycle.maintain(root / 'tmp', limit=1)
                self.assertEqual(raw.exists(), keep_raw == '1')
                for name in (sample, run / 'trace.etl', run / 'result.json'):
                    self.assertTrue(name.exists(), name)

    def test_game_capture_interruption_never_compresses_orphan_or_nested_runs(self):
        for missing in ('collectors_stopped', 'game_exited', 'originals_restored', 'controller_died'):
            with self.subTest(missing=missing), project_temporary_directory() as temp:
                root = Path(temp)
                parent = root / 'tmp/acceptance'
                output_lifecycle.initialize(parent)
                output_lifecycle.finish(parent, 'Passed')
                parent_state = output_lifecycle._read(parent)
                parent_state['ownerPid'] = 2**31 - 1
                output_lifecycle._write(parent, parent_state)
                run = parent / 'capture'
                output_lifecycle.open_game_capture(root, run)
                work = run / output_lifecycle.CAPTURE_WORK
                work.mkdir()
                raw = work / 'trace.etl'
                raw.write_bytes(b'still needed for recovery')
                output_lifecycle.register_disposable(run, [raw])
                if missing != 'controller_died':
                    checks = dict(collectors_stopped=True, game_exited=True, originals_restored=True)
                    checks[missing] = False
                    self.assertFalse(output_lifecycle.finish_game_capture(run, 'Failed', **checks))
                state = output_lifecycle._read(run)
                state['ownerPid'] = 2**31 - 1
                output_lifecycle._write(run, state)
                output_lifecycle._compact(parent, parent_state)
                output_lifecycle.maintain(parent, limit=1)
                self.assertTrue(raw.exists())
                self.assertEqual(output_lifecycle._read(run)['status'],
                                 'Running' if missing == 'controller_died' else 'AwaitingRecovery')

    @unittest.skipUnless(os.name == 'nt', 'Windows case-insensitive paths')
    def test_early_disposable_registration_cannot_override_review_or_retained_case(self):
        with project_temporary_directory() as temp:
            root = Path(temp)
            run = output_lifecycle.open_game_capture(root, root / 'tmp/capture')
            output_lifecycle.register_disposable(run, [
                Path('CAPTURE-REVIEW/Foo.etl'), Path('PRODUCER.bin'), Path('CAPTURE-WORK/Keep.RGBA')])
            work = run / 'capture-work'
            review = run / 'capture-review'
            work.mkdir()
            review.mkdir()
            raw = (review / 'foo.etl', run / 'producer.bin')
            keep = work / 'keep.rgba'
            for entry in (*raw, keep):
                entry.write_bytes(b'exact filesystem identity')
            output_lifecycle.finish_game_capture(run, 'Passed', collectors_stopped=True,
                game_exited=True, originals_restored=True, review_only=[raw[1]], retained=[keep])
            self.assertTrue(all(entry.is_file() for entry in (*raw, keep)))
            state = output_lifecycle._read(run)
            state['ownerPid'] = 2**31 - 1
            output_lifecycle._write(run, state)
            close = output_lifecycle.close_game_capture_review(run)
            self.assertEqual((close['status'], close['releasedFiles']), ('Released', 2))
            self.assertFalse(any(entry.exists() for entry in raw))
            self.assertTrue(keep.is_file())

    def test_review_closure_releases_only_the_closed_runs_review_bucket(self):
        with project_temporary_directory() as temp:
            root = Path(temp)
            run = output_lifecycle.open_game_capture(root, root / 'tmp/capture')
            work, review = (run / name for name in (output_lifecycle.CAPTURE_WORK, output_lifecycle.CAPTURE_REVIEW))
            work.mkdir()
            review.mkdir()
            (work / 'repeat.bin').write_bytes(b'derived copy')
            (review / 'raw.etl').write_bytes(b'original')
            legacy_named = run / 'source-capture.bin'
            legacy_named.write_bytes(b'raw')
            (run / 'fixed-sample.etl').write_bytes(b'necessary evidence')
            self.assertEqual(output_lifecycle.require_open_game_capture(run), run)
            output_lifecycle.register_disposable(run, [legacy_named, review / 'raw.etl'])
            decoded_after_exit = run / 'legacy-reducer/events.jsonl'
            with self.assertRaises(ValueError):
                output_lifecycle.finish_game_capture(run, 'Passed', collectors_stopped=True, game_exited=True,
                                                    originals_restored=True, review_only=[review])
            output_lifecycle.finish_game_capture(run, 'Passed', collectors_stopped=True, game_exited=True,
                                                originals_restored=True, review_only=[legacy_named, decoded_after_exit])
            decoded_after_exit.parent.mkdir()
            decoded_after_exit.write_bytes(b'raw decode still used for review')
            self.assertFalse((work / 'repeat.bin').exists())
            self.assertTrue((review / 'raw.etl').exists())
            self.assertEqual(output_lifecycle._read(run)['captureReviewStatus'], 'AwaitingReview')
            with self.assertRaisesRegex(RuntimeError, 'exited controller'):
                output_lifecycle.close_game_capture_review(run)
            state = output_lifecycle._read(run)
            state['ownerPid'] = 2**31 - 1
            output_lifecycle._write(run, state)
            self.assertEqual(output_lifecycle.close_game_capture_review(run),
                             {'status': 'Released', 'releasedFiles': 3, 'releasedBytes': 43, 'errors': []})
            self.assertEqual(output_lifecycle.close_game_capture_review(run)['releasedFiles'], 0)
            self.assertFalse((review / 'raw.etl').exists())
            self.assertFalse(legacy_named.exists())
            self.assertFalse(decoded_after_exit.exists())
            self.assertTrue((run / 'fixed-sample.etl').exists())

    def test_review_closure_preserves_unverified_data_and_can_retry_failed_unlink(self):
        for recovered in (False, True):
            with self.subTest(recovered=recovered), project_temporary_directory() as temp:
                root = Path(temp)
                run = output_lifecycle.open_game_capture(root, root / 'tmp/capture')
                review = run / output_lifecycle.CAPTURE_REVIEW
                review.mkdir()
                raw = review / 'raw.etl'
                raw.write_bytes(b'original')
                output_lifecycle.finish_game_capture(run, 'Failed', collectors_stopped=True, game_exited=True,
                                                    originals_restored=recovered)
                state = output_lifecycle._read(run)
                state['ownerPid'] = 2**31 - 1
                output_lifecycle._write(run, state)
                if not recovered:
                    with self.assertRaisesRegex(RuntimeError, 'no verified exit and restoration'):
                        output_lifecycle.close_game_capture_review(run)
                    self.assertTrue(raw.exists())
                    continue
                with patch.object(Path, 'unlink', side_effect=OSError('synthetic sharing violation')):
                    failed = output_lifecycle.close_game_capture_review(run)
                self.assertEqual(failed['status'], 'ReleasePending')
                self.assertEqual(failed['releasedFiles'], 0)
                self.assertEqual(len(failed['errors']), 1)
                self.assertTrue(raw.exists())
                self.assertEqual(output_lifecycle.close_game_capture_review(run)['status'], 'Released')
                self.assertFalse(raw.exists())
                self.assertFalse(output_lifecycle._read(run)['disposables'])

    def test_owner_query_does_not_terminate_an_active_process(self):
        process = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(10)"])
        try:
            self.assertTrue(output_lifecycle._owner_active(process.pid))
            self.assertIsNone(process.poll())
        finally:
            process.terminate()
            process.wait(timeout=5)

    def test_tree_bytes_counts_files_and_markers(self):
        with project_temporary_directory() as temp:
            root = Path(temp) / "tree"
            root.mkdir()
            nested = root / "nested"
            nested.mkdir()
            (root / "data.bin").write_bytes(b"12345")
            (nested / "other.bin").write_bytes(b"abc")
            (nested / "artifact-lifecycle.json").write_bytes(b"excluded marker")
            self.assertEqual(output_lifecycle._tree_bytes(root), 8 + len(b"excluded marker"))
            (nested / "other.bin").unlink()
            self.assertEqual(output_lifecycle._tree_bytes(root), 5 + len(b"excluded marker"))

    def test_tree_bytes_skips_directory_symlinks(self):
        with project_temporary_directory() as temp:
            root = Path(temp) / "tree"
            root.mkdir()
            external = Path(temp) / "external"
            external.mkdir()
            (external / "target.bin").write_bytes(b"outside")
            link = root / "linked"
            try:
                link.symlink_to(external, target_is_directory=True)
            except (OSError, NotImplementedError) as error:
                self.skipTest(f"directory symlink unavailable: {error}")
            self.assertEqual(output_lifecycle._tree_bytes(root), 0)

    def test_every_retention_mode_cleans_registered_raw_data(self):
        for mode in ("Standard", "Full", "Acceptance"):
            with self.subTest(mode=mode), project_temporary_directory() as temp:
                previous_mode = output_lifecycle.os.environ.get("NR_NEXUS_TEST_RETENTION")
                output_lifecycle.os.environ["NR_NEXUS_TEST_RETENTION"] = mode
                try:
                    run = Path(temp) / "run"
                    output_lifecycle.initialize(run)
                    raw = run / "backend" / "frame.f32"
                    raw.parent.mkdir()
                    raw.write_bytes(b"raw")
                    output_lifecycle.register_disposable(run, [raw])
                    output_lifecycle.finish(run, "Passed")
                    self.assertFalse(raw.exists())
                    self.assertEqual(json.loads((run / "artifact-lifecycle.json").read_text())["status"], "Passed")
                finally:
                    if previous_mode is None:
                        output_lifecycle.os.environ.pop("NR_NEXUS_TEST_RETENTION", None)
                    else:
                        output_lifecycle.os.environ["NR_NEXUS_TEST_RETENTION"] = previous_mode

    def test_maintenance_protects_active_and_cleans_orphaned_runs(self):
        with project_temporary_directory() as temp:
            root = Path(temp)
            active = root / "active"
            output_lifecycle.initialize(active)
            active_raw = active / "frame.f32"
            active_raw.write_bytes(b"active")
            output_lifecycle.register_disposable(active, [active_raw])

            orphaned = root / "orphaned"
            output_lifecycle.initialize(orphaned)
            orphan_raw = orphaned / "frame.f32"
            orphan_raw.write_bytes(b"orphan")
            output_lifecycle.register_disposable(orphaned, [orphan_raw])
            marker = json.loads((orphaned / "artifact-lifecycle.json").read_text())
            marker["ownerPid"] = 2**31 - 1
            (orphaned / "artifact-lifecycle.json").write_text(json.dumps(marker))

            output_lifecycle.maintain(root)
            self.assertTrue(active_raw.exists())
            self.assertEqual(json.loads((active / "artifact-lifecycle.json").read_text())["status"], "Running")
            self.assertFalse(orphan_raw.exists())
            self.assertEqual(json.loads((orphaned / "artifact-lifecycle.json").read_text())["status"], "Failed")
            child = active / "child"
            output_lifecycle.initialize(child)
            child_raw = child / "still-used.f32"
            child_raw.write_bytes(b"used by active parent")
            output_lifecycle.register_disposable(child, [child_raw])
            state = output_lifecycle._read(child)
            state["ownerPid"] = 2**31 - 1
            output_lifecycle._write(child, state)
            output_lifecycle.maintain(active, limit=1)
            self.assertTrue(child_raw.exists())

    def test_explicit_raw_retention_keeps_registered_data(self):
        with project_temporary_directory() as temp:
            root = Path(temp)
            with patch.dict(output_lifecycle.os.environ, {"NR_NEXUS_TEST_KEEP_RAW": "1",
                                                        "NR_NEXUS_TEST_RETENTION": "Acceptance"}):
                run = root / "run"
                output_lifecycle.initialize(run)
                raw = run / "frame.f32"
                raw.write_bytes(b"raw")
                output_lifecycle.register_disposable(run, [raw])
                output_lifecycle.finish(run, "Failed")
                self.assertTrue(raw.exists())

    def test_budget_compacts_bulk_in_every_mode_and_protects_evidence(self):
        for mode in ("Standard", "Full", "Acceptance"):
            for status in ("Passed", "Failed"):
                with self.subTest(mode=mode, status=status), project_temporary_directory() as temp:
                    root = Path(temp)
                    with patch.dict(output_lifecycle.os.environ, {"NR_NEXUS_TEST_RETENTION": mode}):
                        run = root / "ended"
                        output_lifecycle.initialize(run)
                    # These files were never registered as disposables. An empty
                    # inventory must not make the capacity budget ineffective.
                    (run / "screenshot.png").write_bytes(b"x" * (1024 * 1024))
                    (run / "repro.json").write_text('{"seed":7}')
                    (run / "critical.log").write_text("diagnostic")
                    (run / "failure.f32").write_bytes(b"sample")
                    output_lifecycle.retain(run, [run / "failure.f32"])
                    (run / "inputs").mkdir()
                    (run / "inputs" / "frame.f32").write_bytes(b"input")
                    output_lifecycle.finish(run, status)
                    state = output_lifecycle._read(run)
                    state["ownerPid"] = 2**31 - 1
                    output_lifecycle._write(run, state)
                    # Also exercise backward compatibility with existing markers.
                    if mode == "Acceptance":
                        state.pop("keepRawArtifacts")
                        output_lifecycle._write(run, state)
                    before = output_lifecycle._tree_bytes(root)
                    output_lifecycle.maintain(root, limit=16384)
                    self.assertLess(output_lifecycle._tree_bytes(root), before - 1000000)
                    self.assertFalse((run / "screenshot.png").exists())
                    for name in ("repro.json", "critical.log", "failure.f32", "inputs/frame.f32"):
                        self.assertTrue((run / name).exists(), name)
                    self.assertEqual(output_lifecycle._read(run)["status"], status)

    def test_budget_protects_active_descendants_pins_and_build_inputs(self):
        with project_temporary_directory() as temp:
            root = Path(temp)
            parent = root / "parent"
            output_lifecycle.initialize(parent)
            output_lifecycle.finish(parent, "Passed")
            state = output_lifecycle._read(parent)
            state["ownerPid"] = 2**31 - 1
            output_lifecycle._write(parent, state)
            child = parent / "active"
            output_lifecycle.initialize(child)
            (child / "raw.f32").write_bytes(b"active")
            (parent / "image.png").write_bytes(b"parent")
            with patch.dict(output_lifecycle.os.environ, {"NR_NEXUS_TEST_KEEP_RAW": "1"}):
                pinned = root / "pinned"
                output_lifecycle.initialize(pinned)
                (pinned / "raw.f32").write_bytes(b"pinned")
                output_lifecycle.finish(pinned, "Failed")
            state = output_lifecycle._read(pinned)
            state["ownerPid"] = 2**31 - 1
            output_lifecycle._write(pinned, state)
            build = root / "build"
            output_lifecycle.initialize(build)
            (build / "build-manifest.json").write_text("{}")
            (build / "backend.exe").write_bytes(b"input executable")
            output_lifecycle.finish(build, "Passed")
            state = output_lifecycle._read(build)
            state["ownerPid"] = 2**31 - 1
            output_lifecycle._write(build, state)
            output_lifecycle.maintain(root, limit=1)
            for path in (child / "raw.f32", parent / "image.png", pinned / "raw.f32", build / "backend.exe"):
                self.assertTrue(path.exists(), path)
            self.assertEqual(output_lifecycle._read(child)["status"], "Running")

    def test_budget_keeps_failure_capture_with_shared_atlas(self):
        with project_temporary_directory() as temp:
            root = Path(temp)
            run = root / "ui"
            output_lifecycle.initialize(run)
            menu = run / "menu"
            menu.mkdir()
            for name, content in {"captures.json": "{}", "normal.json": '{"atlas_file":"atlas.rgba"}',
                                  "failure.json": '{"atlas_file":"atlas.rgba"}',
                                  "atlas.rgba": "shared failure atlas", "unused.rgba": "unused"}.items():
                (menu / name).write_text(content)
            output_lifecycle.finish(run, "Failed")
            state = output_lifecycle._read(run)
            state["ownerPid"] = 2**31 - 1
            output_lifecycle._write(run, state)
            output_lifecycle.maintain(root, limit=1)
            self.assertTrue((menu / "failure.json").exists())
            self.assertTrue((menu / "atlas.rgba").exists())
            self.assertFalse((menu / "normal.json").exists())
            self.assertFalse((menu / "unused.rgba").exists())

    def test_workspace_orphan_cleanup_does_not_require_a_capacity_limit(self):
        for limit in ('0', '100000'):
            with self.subTest(limit=limit), project_temporary_directory() as temp:
                root = Path(temp)
                run = root / 'artifacts/run'
                output_lifecycle.initialize(run)
                raw = run / 'orphan.f32'
                raw.write_bytes(b'orphaned')
                output_lifecycle.register_disposable(run, [raw])
                state = output_lifecycle._read(run)
                state['ownerPid'] = 2**31 - 1
                output_lifecycle._write(run, state)
                with patch.dict(output_lifecycle.os.environ, {'NR_NEXUS_TEST_BUDGET_BYTES': limit}):
                    output_lifecycle.maintain_workspace(root)
                self.assertFalse(raw.exists())
                self.assertEqual(output_lifecycle._read(run)['status'], 'Failed')

    def test_maintenance_does_not_follow_a_directory_link_cycle(self):
        with project_temporary_directory() as temp:
            root = Path(temp)
            cycle = root / 'cycle'
            if output_lifecycle.os.name == 'nt':
                script = root / 'junction.ps1'
                script.write_text('param($Link,$Target); New-Item -ItemType Junction -Path $Link -Target $Target | Out-Null')
                subprocess.run(['pwsh.exe', '-NoProfile', '-File', str(script), str(cycle), str(root)], check=True)
            else:
                cycle.symlink_to(root, target_is_directory=True)
            try:
                run = root / 'run'
                output_lifecycle.initialize(run)
                raw = run / 'raw.f32'
                raw.write_bytes(b'intermediate')
                output_lifecycle.register_disposable(run, [raw])
                state = output_lifecycle._read(run)
                state['ownerPid'] = 2**31 - 1
                output_lifecycle._write(run, state)
                output_lifecycle.maintain(root, limit=1)
                self.assertFalse(raw.exists())
                self.assertTrue(cycle.exists())
            finally:
                if output_lifecycle.os.name == 'nt':
                    cycle.rmdir()
                else:
                    cycle.unlink()

    def test_workspace_budget_is_shared_across_tmp_and_artifacts(self):
        with project_temporary_directory() as temp:
            root = Path(temp)
            for name in ('tmp', 'artifacts'):
                run = root / name / 'run'
                output_lifecycle.initialize(run)
                (run / 'bulk.png').write_bytes(b'x' * 65536)
                (run / 'backup').mkdir()
                (run / 'backup/runtime.dll').write_bytes(b'recovery')
                output_lifecycle.finish(run, 'Passed')
                state = output_lifecycle._read(run)
                state['ownerPid'] = 2**31 - 1
                output_lifecycle._write(run, state)
            with patch.dict(output_lifecycle.os.environ, {'NR_NEXUS_TEST_BUDGET_BYTES': '100000'}):
                result = output_lifecycle.maintain_workspace(root)
            self.assertLessEqual(result['bytes'], 100000)
            self.assertTrue((root / 'tmp/run/backup/runtime.dll').exists())
            self.assertTrue((root / 'artifacts/run/backup/runtime.dll').exists())


if __name__ == "__main__":
    unittest.main()
