"""Isolated RE4 deployment tests. No Steam client, game, desktop or driver calls."""
import json
from pathlib import Path
import sys
from types import SimpleNamespace
import unittest
from unittest.mock import patch

import re4_deploy as re4

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from project_temp import project_temporary_directory


class DeploymentTests(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(project_temporary_directory()))
        self.out = self.root / 'output'
        self.out.mkdir()
        steam = self.root / 'Steam'
        profile = re4.steam_game.PROFILES[re4.GAME]
        self.binary = steam / 'steamapps/common' / profile['install_dir']
        self.exe = self.binary / 're4.exe'
        self.journal = re4.limiter_path(self.exe)
        self.mods = [self.binary / name for name in re4.MOD_NAMES]
        self.ini = self.binary / 'ReShade.ini'
        self.loader = self.binary / 'dxgi.dll'
        self.config = self.binary / 'local_config.ini'
        self.host = self.root / 'official/ReShade64.dll'
        saves = steam / 'userdata/123/2050650/remote/win64_save'
        self.slot = saves / 'data100Slot.bin'
        for path in [self.host, self.exe, self.loader, self.ini, *self.mods, self.slot, saves / 'data00-1.bin',
                     steam / 'steam.exe', *(self.out / 'fixture' / p for p in re4.steam_game.MODULES)]:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(path.name.encode())
        self.host.write_bytes(b'official fixture')
        self.original = b'AppWindowMode=1\r\nAppUpScalingTypeFSR2=0\r\nAppUpScalingTypeFSR1=1\r\nOther=5\r\n'
        self.config.write_bytes(self.original)
        (steam / 'steamapps/appmanifest_2050650.acf').write_text(
            f'"appid" "2050650" "installdir" "{self.binary.name}" "buildid" "123"', encoding='utf-8')
        location = steam, *re4.steam_game.discover_install(steam, profile)
        self.args = SimpleNamespace(output=self.out, scene='window', reference_dir=None, capture_script=None, capture_plan=None,
                                    samples=None, seconds=0, fsr2=1, window_mode=2, seal=None)
        self.inputs = dict(officialDirectory=str(self.host.parent), devControl=False, settings=dict(NRSceneFeed=1),
                           sha256={p: re4.runner.sha(self.out / 'fixture' / p) for p in re4.steam_game.MODULES})
        re4.runner.dump(self.out / 'inputs.json', self.inputs)
        for owner, name, result in ((re4, 'idle', None), (re4.bridge_deploy, '_official_host', self.host),
                                    (re4.steam_game, 'preflight_steam_launch', None),
                                    (re4.steam_game, 'locate_install', location)):
            self.enterContext(patch.object(owner, name, return_value=result))
        self.run_trials = self.enterContext(patch.object(re4.runner, 'run_trials'))

    def simulate(self, cfg, run, retries):
        self.assertEqual(retries, 0)
        self.assertFalse(any(p.exists() for p in self.mods))
        self.assertEqual(self.loader.read_bytes(), self.host.read_bytes())
        self.assertIn('AddonPath=' + str(self.out / 'fixture'), self.ini.read_text())
        self.assertFalse((self.binary / re4.steam_game.MODULES[0]).exists())
        self.assertNotEqual(self.loader.stat().st_ino, self.host.stat().st_ino)
        run.mkdir()
        with re4.runner.protected_game_run(cfg, run, re4.runner.protected_game_files(cfg)):
            with self.assertRaises(PermissionError):
                self.slot.write_bytes(b'unexpected')
            self.on_run()
        re4.runner.dump(run / 'guard-complete.json', dict(collectors_stopped=True, owned_process_exited=True,
                                                         verified=True))
        return 0

    def launch(self, on_run):
        self.on_run = on_run
        self.run_trials.side_effect = self.simulate
        return re4.perform(self.out, {}, *re4.deployment(self.args, self.inputs))

    def test_observed_off_is_archived_after_exit_and_originals_restored(self):
        def simulated_output():
            self.assertEqual(self.config.read_bytes(),
                             b'AppWindowMode=2\r\nAppUpScalingTypeFSR2=1\r\nAppUpScalingTypeFSR1=0\r\nOther=5\r\n')
            self.journal.write_text(f'NRNexusLimiter/1 3 1 0 1 0 0 0 0 "{self.exe.as_posix()}" '
                                    '"Game" "Profile" "" 4294967295 0', encoding='utf-16-le')
            (self.binary / 'ReShade.log').write_bytes(b'fixture log')

        self.assertEqual(self.launch(simulated_output), 0)
        self.assertFalse(self.journal.exists())
        self.assertTrue(re4.read(self.out / 'observer-journal.json')['observed_off'])
        self.assertTrue((self.out / self.journal.name).is_file())
        self.assertEqual((self.out / 'ReShade.log').read_bytes(), b'fixture log')
        self.assertEqual(self.config.read_bytes(), self.original)
        for path in [self.loader, self.ini, *self.mods]:
            self.assertEqual(path.read_bytes(), path.name.encode())
        self.assertTrue(re4.read(self.out / 'verified.json')['restored'])

    def test_driver_change_preserves_original_journal_and_marks_incomplete(self):
        state = f'NRNexusLimiter/1 2 1 0 1 60 60 0 0 "{self.exe.as_posix()}" "Game" "Profile" "Managed" 4294967295 0'
        with self.assertRaisesRegex(RuntimeError, 'recovery incomplete'):
            self.launch(lambda: self.journal.write_text(state, encoding='utf-16-le'))
        self.assertEqual(self.journal.read_text(encoding='utf-16-le'), state)
        self.assertTrue(re4.read(self.out / 'observer-journal.json')['keep_in_game'])
        self.assertFalse(re4.read(self.out / 'verified.json')['restored'])
        self.assertTrue(all(p.exists() for p in self.mods))
        self.assertEqual(self.config.read_bytes(), self.original)

    def test_existing_journal_is_locked_and_missing_files_remain_absent(self):
        self.args.fsr2 = self.args.window_mode = None
        self.loader.unlink()
        self.ini.unlink()
        self.mods[0].unlink()
        self.journal.write_bytes(b'player state')

        def check_existing():
            self.assertEqual(self.config.read_bytes(), self.original)
            with self.assertRaises(PermissionError):
                self.journal.write_bytes(b'overwrite')

        self.assertEqual(self.launch(check_existing), 0)
        self.assertFalse(any(p.exists() for p in [self.loader, self.ini, self.mods[0]]))
        self.assertEqual(self.journal.read_bytes(), b'player state')

    def test_interrupted_staging_restores_parked_mods_and_loader(self):
        stage = re4.stage_file

        def interrupt(path, *args):
            if path == self.ini:
                raise OSError('injected stage failure')
            stage(path, *args)

        with patch.object(re4, 'stage_file', side_effect=interrupt), self.assertRaisesRegex(OSError, 'injected'):
            self.launch(lambda: None)
        self.run_trials.assert_not_called()
        self.assertTrue(re4.read(self.out / 'verified.json')['restored'])
        self.assertEqual(self.loader.read_bytes(), self.loader.name.encode())
        self.assertTrue(all(p.exists() for p in self.mods))

    def test_unconfirmed_exit_does_not_restore_or_release_originals(self):
        def pending(cfg, run, retries):
            run.mkdir()
            re4.runner.dump(run / 'startup-pending.json', dict(pending=True))
            return 1

        self.run_trials.side_effect = pending
        with self.assertRaises(FileNotFoundError):
            re4.perform(self.out, {}, *re4.deployment(self.args, self.inputs))
        self.assertTrue(all((self.out / 'protection/parked' / p.name).exists() for p in self.mods))
        self.assertFalse(re4.read(self.out / 'verified.json')['restored'])
        self.assertEqual(re4.read(self.out / 'protection/artifact-lifecycle.json')['status'], 'AwaitingRecovery')

    def test_existing_scene_feed_plan_and_candidate_drift(self):
        plan = re4.scene_feed_capture.prepare(['--output-root', str(self.root / 'plans'), '--mode', 'read',
                                               '--sr-status', '--samples', 'static', 'static'])
        self.args.capture_plan, self.args.seconds = plan / 'scene-feed-plan.json', 50
        self.inputs['devControl'] = True
        first = re4.deployment(self.args, self.inputs)[0]
        self.args.seal = first['seal']
        self.assertEqual(re4.deployment(self.args, self.inputs)[0]['seal'], first['seal'])
        actual = re4.scene_feed_capture.load_plan(Path(first['run']), re4.GAME, steam_scene=self.args.scene)
        self.assertEqual(actual['samples'], ['static'] * 2)
        (self.out / 'fixture' / re4.steam_game.MODULES[0]).write_bytes(b'drift')
        with self.assertRaisesRegex(ValueError, 'Unexpected candidate'):
            re4.deployment(self.args, self.inputs)
        self.assertTrue(all(p.exists() for p in self.mods))

    def test_gameplay_plan_never_substitutes_for_passive_window_capture(self):
        self.args.capture_plan = re4.scene_feed_capture.prepare(
            ['--output-root', str(self.root / 'plans'), '--mode', 'read', '--toggle', 'sr'])
        self.args.seconds = 50
        with self.assertRaisesRegex(ValueError, 'Unexpected target'):
            re4.capture_options(self.args, True)
        self.args.scene = 'checkpoint'
        _, run = re4.capture_options(self.args, True)
        actual = re4.scene_feed_capture.load_plan(run, re4.GAME, steam_scene=self.args.scene)
        self.assertEqual(actual['options'], {'toggle': 'sr'})


if __name__ == '__main__':
    unittest.main()
