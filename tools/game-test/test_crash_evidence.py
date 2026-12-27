"""Offline evidence tests; all inputs are synthetic."""
import json
import os
import sys
import unittest
from datetime import datetime, timezone
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from project_temp import project_temporary_directory

import crash_evidence


class CrashEvidenceTests(unittest.TestCase):
    def test_owned_dump_is_a_failure_signal_even_when_copy_budget_skips_it(self):
        process = dict(path="C:/synthetic/game.exe", pid=123)
        copied = dict(source="C:/dumps/game.exe.123.dmp", bytes=32)
        oversized = dict(source="C:/dumps/game.exe.123.dmp", bytes=429321636,
                         status="skipped", reason="copy_budget_or_file_size_limit")
        unrelated = [
            dict(source="C:/dumps/game.exe.456.dmp", bytes=32),
            dict(source="C:/dumps/game.exe.123.dmp", status="skipped", reason="outside_attempt_time"),
            dict(source="C:/dumps/game.exe.123.dmp", bytes=32, error="copy failed"),
            dict(source="C:/dumps/other.exe.123.dmp", bytes=32),
        ]
        self.assertEqual(crash_evidence.owned_process_dumps([copied, oversized, *unrelated], process),
                         [copied, oversized])
        self.assertEqual(crash_evidence.owned_process_dumps([copied], None), [])

    def setUp(self):
        self.temp = project_temporary_directory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.install = self.root / 'install'
        self.install.mkdir()
        self.cfg = {'executable': str(self.install / 'game.exe')}
        self.started = datetime.now(timezone.utc).isoformat()

    def ue_fixture(self, game='bridge-curse-dx12'):
        app, project, stem = crash_evidence.UE_TARGETS[game]
        exe = self.install / project / 'Binaries/Win64' / (stem + '.exe')
        cfg = dict(game=game, app_id=app, install=str(self.install), executable=str(exe))
        now = datetime.now(timezone.utc).timestamp()
        owner = dict(pid=42, created=int((now - 2) * 10**7) + 116444736000000000,
                     path=str(exe), termination_authorized=True)
        folder = self.root / project / 'Saved/Crashes' / ('UE4CC-Windows-' + 'F' * 32 + '_0000')
        folder.mkdir(parents=True)
        path = folder / 'CrashContext.runtime-xml'
        from xml.etree import ElementTree as ET
        root = ET.Element('FGenericCrashContext')
        props = ET.SubElement(root, 'RuntimeProperties')
        for key, value in dict(ProcessId='42', BaseDir=str(exe.parent), RootDir=str(self.install), GameName='UE4-' + project,
                               CrashGUID=folder.name, ExecutableName=stem, CrashType='Crash', IsEnsure='false',
                               SecondsSinceStart='1', ErrorMessage='EXCEPTION_ACCESS_VIOLATION reading address private',
                               PCallStack='dxgi 0x1122334455667788 + 1ab\nsecret 0x1234 + 9').items():
            ET.SubElement(props, key).text = value
        path.write_bytes(ET.tostring(root, encoding='UTF-8'))
        start, end = (datetime.fromtimestamp(t, timezone.utc).isoformat() for t in (now-3, now+30))

        def detect():
            with mock.patch.dict(os.environ, LOCALAPPDATA=str(self.root)):
                return crash_evidence.owned_ue_crash(cfg, owner, start, end)
        return detect, path, owner

    def test_ue_context_is_bound_and_discloses_only_an_allowlisted_frame(self):
        for game in ('bridge-curse-dx12', 'stray'):
            detect, path, owner = self.ue_fixture(game)
            self.assertEqual(detect(), dict(owned=True, kind='access_violation_read', module='dxgi', offset='0x1ab'))
            path.write_bytes(path.read_bytes().replace(b'dxgi ', b'private '))
            self.assertEqual(detect(), dict(owned=True, kind='access_violation_read'))
            for changed in (dict(path='other.exe'), dict(pid=43), dict(termination_authorized=False)):
                with mock.patch.dict(owner, changed):
                    self.assertIsNone(detect())
            with mock.patch.dict(owner, created=owner['created'] + 10**8), \
                    mock.patch.object(crash_evidence, '_ue_context', side_effect=AssertionError('stale context opened')):
                self.assertIsNone(detect())

    def test_ue_context_rejects_malformed_unrelated_and_redirected_evidence(self):
        detect, path, _ = self.ue_fixture('bridge-curse-dx11')
        xml = path.read_bytes()
        for bad in (xml[:-3], b'x' * (crash_evidence.UE_XML_LIMIT + 1),
                    xml.replace(b'<FGenericCrashContext>', b'<!DOCTYPE FGenericCrashContext><FGenericCrashContext>'),
                    xml.replace(b'TBC-Win64-Shipping', b'other'), xml.replace(b'UE4CC-Windows-', b'other-'),
                    xml.replace(b'<ProcessId>', b'<ProcessId>1</ProcessId><ProcessId>'),
                    xml.replace(b'<IsEnsure>false', b'<IsEnsure>true'),
                    xml.replace(b'<SecondsSinceStart>1', b'<SecondsSinceStart>1000')):
            path.write_bytes(bad)
            self.assertIsNone(detect())
        path.write_bytes(xml)
        lstat = Path.lstat
        for redirected in (path, path.parent, path.parents[2]):
            with mock.patch.object(Path, 'lstat', lambda p: mock.Mock(st_file_attributes=0x400)
                                   if p == redirected else lstat(p)):
                self.assertIsNone(detect())
        with mock.patch.object(crash_evidence, 'SCAN_LIMIT', 0):
            self.assertIsNone(detect())

    def test_pre_window_has_complete_ini_and_unavailable_modules(self):
        data = b'[GENERAL]\r\nKey=123\r\n'
        (self.install / 'ReShade.ini').write_bytes(data)
        crash_evidence.configurations(self.cfg, self.root / 'config')
        self.assertEqual((self.root / 'config/ReShade.ini').read_bytes(), data)
        self.assertEqual(crash_evidence.modules(None, mock.Mock())['status'], 'unavailable')

    def test_existing_dump_preserved_and_no_overwrite(self):
        source = self.install / 'game.dmp'
        source.write_bytes(b'dump')
        run = mock.Mock(return_value=mock.Mock(stdout='<Event/>'))
        with mock.patch.dict('os.environ', {'LOCALAPPDATA': str(self.root / 'local')}):
            crash_evidence.collect(self.cfg, self.root, self.started, 'first', run)
        target = self.root / 'crash-evidence/first/install-dumps/game.dmp'
        self.assertEqual(target.read_bytes(), b'dump')
        source.write_bytes(b'new')
        with self.assertRaises(FileExistsError):
            crash_evidence.copy_snapshot(source, target)
        self.assertEqual(target.read_bytes(), b'dump')
        self.assertEqual(source.read_bytes(), b'new')

    def test_query_failure_is_explicit(self):
        with mock.patch.dict('os.environ', {'LOCALAPPDATA': str(self.root / 'local')}):
            records = crash_evidence.collect(self.cfg, self.root, self.started, 'failed',
                                             mock.Mock(side_effect=OSError('query failed')))
        self.assertIn('query failed', records[0]['error'])
        self.assertEqual(json.loads((self.root / 'crash-evidence/failed/manifest.json').read_text())[0], records[0])

    def test_module_query_failure_is_not_loaded(self):
        result = crash_evidence.modules({'pid': 1}, mock.Mock(side_effect=OSError('gone')))
        self.assertEqual(result['status'], 'unavailable')
        self.assertEqual(result['modules'], [])

    def test_module_hash_budget_prioritizes_required_and_retains_paths(self):
        paths = [self.root / name for name in ('other.dll', 'sl.interposer.dll', 'required.addon64')]
        for path in paths:
            path.write_bytes(b'abcd')
        with mock.patch.object(crash_evidence, 'MAX_BYTES', 8):
            result = crash_evidence.modules({'pid': 1}, lambda _: [str(p) for p in paths], 'required.addon64')
        entries = result['modules']
        self.assertEqual([x['path'] for x in entries], [str(p) for p in paths])
        self.assertEqual([x['hash_status'] for x in entries], ['budget_skipped', 'hashed', 'hashed'])
        self.assertIn('disk_sha256', entries[2])
        self.assertNotIn('sha256', entries[2])
        self.assertEqual(result['hash_bytes_reserved'], 8)

    def test_module_path_limit_is_explicit(self):
        paths = [str(self.root / f'missing-{index}') for index in range(4097)]
        result = crash_evidence.modules({'pid': 1}, lambda _: paths)
        self.assertEqual(result['total'], 4097)
        self.assertEqual(len(result['modules']), 4096)
        self.assertTrue(result['paths_truncated'])

    def test_programdata_only_target_and_zero_events(self):
        shared = self.root / 'shared'
        archive = shared / 'Microsoft/Windows/WER/ReportArchive'
        target = archive / 'AppCrash_game.exe_abc'
        unrelated = archive / 'AppCrash_other.exe_abc'
        streamline = shared / 'NVIDIA/Streamline/game/run1'
        other_streamline = shared / 'NVIDIA/Streamline/other/run1'
        for directory in (target, unrelated, streamline, other_streamline):
            directory.mkdir(parents=True)
        (target / 'Report.wer').write_text('target')
        os.utime(target / 'Report.wer', (1, 1))
        (target / 'current.wer').write_text('current')
        (unrelated / 'Report.wer').write_text('other')
        (streamline / 'sl-sha.dmp').write_bytes(b'dump')
        (other_streamline / 'sl-sha.dmp').write_bytes(b'other')
        run = mock.Mock(return_value=mock.Mock(stdout=''))
        with mock.patch.dict('os.environ', {'PROGRAMDATA': str(shared), 'LOCALAPPDATA': str(self.root / 'local')}):
            records = crash_evidence.collect(self.cfg, self.root, self.started, 'shared', run)
        dest = self.root / 'crash-evidence/shared'
        self.assertEqual(records[0]['status'], 'zero_events')
        self.assertFalse((dest / 'shared-wer-archive/AppCrash_game.exe_abc/Report.wer').exists())
        self.assertEqual((dest / 'shared-wer-archive/AppCrash_game.exe_abc/current.wer').read_text(), 'current')
        self.assertEqual((dest / 'streamline/run1/sl-sha.dmp').read_bytes(), b'dump')
        self.assertNotIn('other', json.dumps(records))
        self.assertEqual(json.loads(run.call_args.kwargs['input'])['started'], self.started)

    def test_old_dumps_do_not_use_current_copy_budget(self):
        shared = self.root / 'shared'
        folder = shared / 'NVIDIA/Streamline/game/run'
        folder.mkdir(parents=True)
        for index in range(70):
            old = folder / f'old-{index}.dmp'
            old.write_bytes(b'old')
            os.utime(old, (1, 1))
        (folder / 'current.dmp').write_bytes(b'current')
        with mock.patch.dict('os.environ', {'PROGRAMDATA': str(shared), 'LOCALAPPDATA': str(self.root / 'local')}), \
             mock.patch.object(crash_evidence, 'MAX_FILES', 1):
            records = crash_evidence.collect(self.cfg, self.root, self.started, 'budget',
                                             mock.Mock(return_value=mock.Mock(stdout='')))
        self.assertEqual((self.root / 'crash-evidence/budget/streamline/run/current.dmp').read_bytes(), b'current')
        self.assertEqual(sum(r.get('reason') == 'outside_attempt_time' for r in records), 70)

    def test_budgets_and_configuration_settings(self):
        profile = self.root / 'profile'
        profile.mkdir()
        (profile / 'user.settings').write_bytes(b'config')
        (self.install / 'ReShade.ini').write_bytes(b'ini')
        self.cfg['profile'] = str(profile)
        records = crash_evidence.configurations(self.cfg, self.root / 'config')
        self.assertEqual((self.root / 'config/profile/user.settings').read_bytes(), b'config')
        self.assertEqual(len(records), 2)
        with mock.patch.object(crash_evidence, 'MAX_BYTES', 3):
            records = crash_evidence.configurations(self.cfg, self.root / 'limited')
        self.assertTrue(any(r.get('status') == 'skipped' for r in records))
        with mock.patch.object(crash_evidence, 'MAX_FILES', 1):
            records = crash_evidence.configurations(self.cfg, self.root / 'file-limited')
        self.assertTrue(any(r.get('status') == 'skipped' for r in records))

    def test_existing_partial_configuration_and_manifest_are_preserved(self):
        (self.install / 'ReShade.ini').write_bytes(b'new')
        dest = self.root / 'config'
        dest.mkdir()
        (dest / 'ReShade.ini').write_bytes(b'partial')
        (dest / 'manifest.json').write_text('historical')
        with self.assertRaises(FileExistsError):
            crash_evidence.configurations(self.cfg, dest)
        self.assertEqual((dest / 'ReShade.ini').read_bytes(), b'partial')
        self.assertEqual((dest / 'manifest.json').read_text(), 'historical')


if __name__ == '__main__':
    unittest.main()
