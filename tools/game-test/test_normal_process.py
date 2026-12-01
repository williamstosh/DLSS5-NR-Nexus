"""Real synthetic filesystem/process tests; no game, UI, or user clipboard."""
import ctypes
import json
import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys
import time
import unittest
from unittest import mock
import uuid

import normal_process as normal


@unittest.skipUnless(os.name == 'nt', 'Windows shell parent required')
class NormalProcessTests(unittest.TestCase):
    def setUp(self):
        self.scratch = normal._job_directory() / uuid.uuid4().hex
        self.scratch.mkdir()
        self.addCleanup(shutil.rmtree, self.scratch)
        self.helper = str(Path(normal.__file__).resolve())

    def invoke(self, *args, cwd=None):
        return subprocess.run([sys.executable, '-B', self.helper, *args], cwd=cwd or normal.ROOT,
                              capture_output=True, encoding='utf-8', timeout=30)

    def test_probe_uses_real_unique_file_and_cleans_it(self):
        with mock.patch.object(Path, 'open', autospec=True, side_effect=Path.open) as file_open, \
                mock.patch.object(Path, 'mkdir', autospec=True, side_effect=Path.mkdir) as mkdir, \
                mock.patch.object(normal.kernel, 'CreateFileW', wraps=normal.kernel.CreateFileW) as native_open:
            result = normal.probe()
        probe_path = Path(result['expected'])
        self.assertEqual(probe_path.parent, normal.JOBS)
        self.assertTrue(normal._same_path(result['actual'], probe_path))
        self.assertEqual([call.args for call in file_open.call_args_list], [(probe_path, 'xb')])
        self.assertEqual([call.args[0] for call in mkdir.call_args_list], [normal.JOBS.parent, normal.JOBS])
        user_paths = (result['local_appdata']['expected'], result['nexus_appdata']['expected'])
        user_opens = [call.args for call in native_open.call_args_list if call.args[0] in user_paths]
        self.assertEqual([args[0] for args in user_opens], list(user_paths))
        self.assertTrue(all(args[1] == 0x80 and args[4] == 3 for args in user_opens))
        self.assertIn('redirected', result)
        self.assertFalse(probe_path.exists())
        cli = self.invoke('--probe')
        receipt = json.loads(cli.stdout)
        self.assertEqual(cli.returncode, 2 if receipt['redirected'] else 0)
        self.assertEqual(Path(receipt['expected']).parent, normal.JOBS)
        self.assertFalse(Path(receipt['expected']).exists())

    def test_missing_profile_stays_absent_and_packaged_context_requires_relay(self):
        local = self.scratch / 'synthetic-local-appdata'
        local.mkdir()
        with mock.patch.dict(os.environ, {'LOCALAPPDATA': str(local)}), \
                mock.patch.object(normal.kernel, 'GetCurrentPackageFullName', return_value=122):
            result = normal.probe()
            self.assertTrue(result['packaged'])
            self.assertTrue(result['redirected'])
            self.assertIsNone(result['nexus_appdata']['actual'])
            self.assertFalse((local / 'NR Nexus').exists())
            with self.assertRaisesRegex(RuntimeError, 'normal-context protected entry point'):
                normal.require_normal_context()

    def test_probe_refuses_output_outside_designated_project_directory(self):
        outside = self.scratch / 'other-directory'
        with mock.patch.object(normal, 'JOBS', outside):
            with self.assertRaisesRegex(ValueError, 'verified project workspace'):
                normal.probe()
        self.assertFalse(outside.exists())

    def test_standalone_probe_without_b_does_not_cache_guard(self):
        source = self.scratch / 'source'
        source.mkdir()
        for name in ('normal_process.py', 'guard.py'):
            shutil.copyfile(Path(self.helper).with_name(name), source / name)
        cache = self.scratch / 'cache'
        result = subprocess.run([sys.executable, '-E', '-S', '-X', f'pycache_prefix={cache}',
                                 str(source / 'normal_process.py'), '--probe'],
                                cwd=self.scratch, capture_output=True, encoding='utf-8', timeout=15)
        self.assertIn(result.returncode, (0, 2), result.stdout + result.stderr)
        self.assertFalse(list(self.scratch.rglob('guard.*.pyc')))

    def test_worker_refuses_junction_before_opening_outputs(self):
        jobs = self.scratch / 'tmp/normal-process'
        jobs.parent.mkdir()
        redirected = self.scratch / 'redirected'
        directory = redirected / uuid.uuid4().hex
        directory.mkdir(parents=True)
        (directory / 'job.json').write_text('{}', encoding='utf-8')
        junction, target = ("'" + str(path).replace("'", "''") + "'" for path in (jobs, redirected))
        subprocess.run(['pwsh.exe', '-NoProfile', '-NonInteractive', '-Command',
                        f'New-Item -ItemType Junction -Path {junction} -Target {target} -ErrorAction Stop | Out-Null'],
                       capture_output=True, check=True, timeout=15)
        self.addCleanup(jobs.rmdir)
        with mock.patch.multiple(normal, ROOT=self.scratch, JOBS=jobs):
            with self.assertRaisesRegex(ValueError, 'Reparse points are forbidden'):
                normal.worker(jobs / directory.name / 'job.json')
        self.assertEqual(list(directory.iterdir()), [directory / 'job.json'])

    def test_worker_refuses_linked_output_before_opening_logs(self):
        job = self.scratch / 'job.json'
        job.write_text('{}', encoding='utf-8')
        original = self.scratch / 'original.json'
        original.write_text('keep', encoding='utf-8')
        os.link(original, self.scratch / 'result.json')
        with self.assertRaisesRegex(ValueError, 'independent worker output file'):
            normal.worker(job)
        self.assertEqual(original.read_text(encoding='utf-8'), 'keep')
        self.assertFalse((self.scratch / 'stdout.log').exists())
        self.assertFalse((self.scratch / 'stderr.log').exists())

    def test_worker_accepts_plain_job_and_writes_receipt(self):
        job = self.scratch / 'job.json'
        stdout = self.scratch / 'stdout.log'
        stderr = self.scratch / 'stderr.log'
        stdout.touch()
        stderr.touch()
        code = "import sys; print('relay stdout'); print('relay stderr', file=sys.stderr); sys.exit(7)"
        job.write_text(json.dumps(dict(argv=[sys.executable, '-B', '-c', code], cwd=str(self.scratch))),
                       encoding='utf-8')
        self.assertEqual(normal.worker(job), 7)
        receipt = json.loads((self.scratch / 'result.json').read_text(encoding='utf-8'))
        self.assertEqual(receipt['exitcode'], 7)
        self.assertEqual(Path(receipt['filesystem_context']['actual']).parent, normal.JOBS)
        self.assertEqual(stdout.read_text(encoding='utf-8'), 'relay stdout\n')
        self.assertEqual(stderr.read_text(encoding='utf-8'), 'relay stderr\n')

    def test_redirected_parent_to_normal_shell_worker_and_descendant(self):
        parent = normal.probe()
        if not parent['redirected']:
            self.skipTest('Current process already has the normal filesystem view.')
        code = ("import json,os,sys; sys.path.insert(0," + repr(str(Path(self.helper).parent)) + "); "
                "import normal_process; print(json.dumps(dict(context=normal_process.require_normal_context(), "
                "marker=os.environ.get(normal_process.MARKER), argv=sys.argv[1:], cwd=os.getcwd()),ensure_ascii=False))")
        arguments = ['中文 空格', 'quote" and trailing\\', "literal ' $(never-execute)"]
        result = self.invoke('--run', sys.executable, '-B', '-X', 'utf8', '-c', code, *arguments, cwd=self.scratch)
        self.assertEqual(result.returncode, 0, result.stderr)
        receipt = json.loads(result.stdout)
        self.assertFalse(receipt['context']['redirected'])
        self.assertEqual(receipt['marker'], '1')
        self.assertEqual(receipt['argv'], arguments)
        self.assertEqual(Path(receipt['cwd']), self.scratch)
        self.assertFalse(Path(receipt['context']['expected']).exists())

    def test_run_forwards_exit_seven_and_both_logs(self):
        code = "import sys; print('中文 stdout'); print('中文 stderr',file=sys.stderr); sys.exit(7)"
        result = self.invoke('--run', sys.executable, '-B', '-c', code)
        self.assertEqual(result.returncode, 7, result.stderr)
        self.assertEqual(result.stdout, '中文 stdout\n')
        self.assertEqual(result.stderr, '中文 stderr\n')

    def test_direct_worker_refuses_redirected_context_even_with_marker(self):
        if not normal.probe()['redirected']:
            self.skipTest('Requires the redirected parent view.')
        sentinel = self.scratch / 'must-not-run.txt'
        job = self.scratch / 'job.json'
        code = 'from pathlib import Path; Path(' + repr(str(sentinel)) + ").write_text('unexpected')"
        job.write_text(json.dumps(dict(argv=[sys.executable, '-c', code], cwd=str(self.scratch))), encoding='utf-8')
        environment = os.environ.copy()
        environment[normal.MARKER] = '1'
        child = subprocess.run([sys.executable, '-B', self.helper, '--worker', str(job)],
                               env=environment, capture_output=True, encoding='utf-8', timeout=15)
        self.assertEqual(child.returncode, 1)
        self.assertFalse(sentinel.exists())
        result = json.loads((self.scratch / 'result.json').read_text(encoding='utf-8'))
        self.assertIn('normal-context protected entry point', result['error'])
        self.assertEqual(result['exitcode'], 1)

    def test_streams_capture_ready_before_command_can_exit_and_decodes_split_utf8(self):
        acknowledgment = self.scratch / 'ack.txt'
        code = ("import sys,time; from pathlib import Path; "
                "sys.stdout.buffer.write(b'CAPTURE_READY='); sys.stdout.buffer.flush(); "
                "data='中文'.encode('utf-8'); sys.stdout.buffer.write(data[:1]); sys.stdout.buffer.flush(); "
                "time.sleep(.3); sys.stdout.buffer.write(data[1:]+b'\\n'); sys.stdout.buffer.flush(); "
                "ack=Path(" + repr(str(acknowledgment)) + "); deadline=time.monotonic()+8; "
                "exec('while not ack.exists() and time.monotonic()<deadline: time.sleep(.05)'); "
                "sys.stdout.buffer.write('尾部😀'.encode('utf-8')); sys.stdout.buffer.flush(); "
                "sys.exit(0 if ack.exists() else 9)")
        child = subprocess.Popen([sys.executable, '-B', self.helper, '--run', sys.executable, '-B', '-c', code],
                                 stdout=subprocess.PIPE, stderr=subprocess.PIPE, encoding='utf-8')
        try:
            line = child.stdout.readline()
            self.assertEqual(line, 'CAPTURE_READY=中文\n')
            self.assertIsNone(child.poll(), 'Capture-ready must be forwarded while command is still alive')
            acknowledgment.write_text('synthetic acknowledgment', encoding='utf-8')
            stdout, stderr = child.communicate(timeout=20)
            self.assertEqual(child.returncode, 0, stderr)
            self.assertEqual(stdout, '尾部😀')
        finally:
            acknowledgment.touch(exist_ok=True)
            child.communicate(timeout=20)
            child.stdout.close()
            child.stderr.close()

    def test_entry_quotes_paths_and_splats_json_without_execution(self):
        entry = self.scratch / "入口 ' with space.ps1"
        parameters = self.scratch / "参数 ' input.json"
        (self.scratch / 'relative.txt').write_text('relative-data', encoding='utf-8')
        entry.write_text("param([string]$Text,[switch]$Enabled,[string]$Relative)\n"
                         "[ordered]@{text=$Text;enabled=[bool]$Enabled;"
                         "relative=(Get-Content -LiteralPath $Relative -Raw);"
                         "cwd=(Get-Location).Path;marker=$env:NR_NEXUS_NORMAL_USER_CONTEXT} | ConvertTo-Json -Compress\n",
                         encoding='utf-8')
        payload = "中文 ' ; $(throw 'must remain data')"
        parameters.write_text(json.dumps(dict(Text=payload, Enabled=True, Relative='relative.txt'), ensure_ascii=False), encoding='utf-8')
        result = self.invoke('--entry', str(entry), '--parameters', str(parameters), cwd=self.scratch)
        self.assertEqual(result.returncode, 0, result.stderr)
        receipt = json.loads(result.stdout)
        self.assertEqual(receipt['text'], payload)
        self.assertTrue(receipt['enabled'])
        self.assertEqual(receipt['relative'], 'relative-data')
        self.assertEqual(Path(receipt['cwd']), self.scratch)
        self.assertEqual(receipt['marker'], '1')
        parameters.write_text(json.dumps(dict(Text=payload, Enabled=False, Relative='relative.txt'), ensure_ascii=False), encoding='utf-8')
        with entry.open('a', encoding='utf-8') as stream:
            stream.write('\nexit 7\n')
        result = self.invoke('--entry', str(entry), '--parameters', str(parameters), cwd=self.scratch)
        self.assertEqual(result.returncode, 7, result.stderr)
        self.assertFalse(json.loads(result.stdout)['enabled'])

    def test_entry_streams_out_host_marker_before_external_signal(self):
        entry = self.scratch / '实时入口.ps1'
        parameters = self.scratch / 'parameters.json'
        acknowledgment = self.scratch / 'continue.signal'
        entry.write_text("param([string]$Signal,[switch]$Enabled,[string]$Text)\n"
                         "'CAPTURE_READY=' + $Text | Out-Host\n"
                         "$deadline=[DateTime]::UtcNow.AddSeconds(8)\n"
                         "while (!(Test-Path -LiteralPath $Signal) -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Milliseconds 50 }\n"
                         "if (!(Test-Path -LiteralPath $Signal)) { exit 9 }\n"
                         "if (!$Enabled) { exit 8 }\n"
                         "'结束中文' | Out-Host\n", encoding='utf-8')
        parameters.write_text(json.dumps(dict(Signal=str(acknowledgment), Enabled=True, Text='中文 空格'), ensure_ascii=False), encoding='utf-8')
        child = subprocess.Popen([sys.executable, '-B', self.helper, '--entry', str(entry), '--parameters', str(parameters)],
                                 stdout=subprocess.PIPE, stderr=subprocess.PIPE, encoding='utf-8')
        try:
            self.assertEqual(child.stdout.readline(), 'CAPTURE_READY=中文 空格\n')
            self.assertIsNone(child.poll())
            acknowledgment.write_text('synthetic signal', encoding='utf-8')
            stdout, stderr = child.communicate(timeout=20)
            self.assertEqual(child.returncode, 0, stderr)
            self.assertEqual(stdout, '结束中文\n')
        finally:
            acknowledgment.touch(exist_ok=True)
            child.communicate(timeout=20)
            child.stdout.close()
            child.stderr.close()

    def test_creation_failure_releases_parent_and_attributes_without_fallback(self):
        def fail(*args):
            ctypes.set_last_error(5)
            return 0
        with mock.patch.object(normal.kernel, 'CreateProcessW', side_effect=fail) as create, \
                mock.patch.object(normal.kernel, 'CloseHandle', wraps=normal.kernel.CloseHandle) as close, \
                mock.patch.object(normal.kernel, 'DeleteProcThreadAttributeList', wraps=normal.kernel.DeleteProcThreadAttributeList) as delete:
            with self.assertRaises(OSError):
                normal.launch([sys.executable, '-c', 'pass'])
            self.assertEqual(create.call_count, 1)
            self.assertEqual(close.call_count, 1)
            self.assertEqual(delete.call_count, 1)

    def test_launch_failure_restores_ctrl_c_handler(self):
        before = signal.getsignal(signal.SIGINT)
        observed = []
        def fail(*args, **kwargs):
            observed.append(signal.getsignal(signal.SIGINT))
            raise OSError('synthetic launch failure')
        with mock.patch.object(normal, 'launch', side_effect=fail):
            with self.assertRaisesRegex(OSError, 'synthetic launch failure'):
                normal.run([sys.executable, '-c', 'pass'])
        self.assertEqual(observed, [signal.SIG_IGN])
        self.assertEqual(signal.getsignal(signal.SIGINT), before)


if __name__ == '__main__':
    unittest.main()
