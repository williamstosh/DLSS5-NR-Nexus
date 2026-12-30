"""Protected RE4 deployment. The PowerShell entry owns the external read-only fixture."""
import argparse
from contextlib import nullcontext
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
from types import SimpleNamespace

import bridge_deploy
from carrier_guard import fixed_hashes
import guard
import normal_process
import runner
import scene_feed_capture
import steam_game


GAME = 're4-dx12'
MOD_NAMES = ('dinput8.dll', 'd3d12.dll', 'XAPOFX1_5.dll', 'renodx-re4remake.addon64')
TOOLS = Path(__file__).resolve().parent


def read(path):
    return json.loads(guard._plain_path(path, file=True).read_text(encoding='utf-8-sig'))


def digest(data):
    return hashlib.sha256(data).hexdigest()


def limiter_path(exe):
    # streamline_driver_takeover::JournalPath hashes wchar_t units, not bytes.
    value = 14695981039346656037
    for unit in memoryview(str(exe).lower().encode('utf-16-le')).cast('H'):
        value = ((value ^ unit) * 1099511628211) & 0xffffffffffffffff
    return exe.with_name(f'NR-Nexus-Streamline-Limiter-{value}.state')


def archive_limiter(exe, record, out):
    # Called on the verified backup while guard still holds the original
    # exclusively. Only a new untouched OBSERVED_OFF record may be cleared.
    path = limiter_path(exe)
    backup = Path(record['observed_backup_path'])
    archive = out / path.name
    with backup.open('rb') as source, archive.open('xb') as dest:
        shutil.copyfileobj(source, dest)
    if runner.sha(archive) != record['observed_sha256']:
        raise RuntimeError('RE4 limiter evidence changed')
    text = archive.read_bytes().decode('utf-16-le', errors='replace') if archive.stat().st_size <= 1024 * 1024 else ''
    phase = re.match(r'NRNexusLimiter/1 ([0-9]+) ', text)
    match = re.fullmatch(r'NRNexusLimiter/1 3 [01] 0 [01] 0 0 0 0 "((?:[^"\\]|\\.)*)" '
                         r'"(?:[^"\\]|\\.)*" "(?:[^"\\]|\\.)*" "" 4294967295 0', text)
    observed = bool(match and '\ufffd' not in text and Path(match[1].replace('\\\\', '\\')) == exe)
    runner.dump(out / 'observer-journal.json', dict(archived=archive.name, sha256=record['observed_sha256'],
                phase=phase[1] if phase else None, observed_off=observed, keep_in_game=not observed))
    if not observed:
        raise RuntimeError('RE4 driver state needs review. The original limiter journal was kept in place.')


def fingerprint(path):
    return runner.sha(guard._plain_path(path, file=True)) if path.exists() else None


def seals(paths):
    return {str(path): fingerprint(path) for path in paths}


def idle():
    names = ('re4.exe', 'nexus-vfg-worker.exe', 'CrashReport.exe', 'CrashReporter.exe')
    if runner.query_processes(' OR '.join(f"Name='{name}'" for name in names)):
        raise RuntimeError('Cannot deploy or restore while the game, worker or crash reporter is active')


def game_settings(data, fsr2, window_mode):
    changes = {}
    if fsr2 is not None:
        changes.update(AppUpScalingTypeFSR1=0, AppUpScalingTypeFSR2=fsr2)
    if window_mode is not None:
        changes['AppWindowMode'] = window_mode
    for key, value in changes.items():
        data, count = re.subn(rb'(?m)^' + key.encode('ascii') + rb'=[^\r\n]*', f'{key}={value}'.encode('ascii'), data)
        if count != 1:
            raise ValueError('Expected one existing RE4 setting: ' + key)
    return data


def reshade_settings(stage, settings):
    lines = ['[ADDON]', f'AddonPath={stage}', 'DisabledAddons=', '[GENERAL]', 'NoReloadOnInit=1',
             'PerformanceMode=1', f'PresetPath={stage / "ReShadePreset.ini"}', f'EffectSearchPaths={stage / "effects"}',
             f'TextureSearchPaths={stage / "textures"}', f'IntermediateCachePath={stage / "cache"}',
             '[OVERLAY]', 'ShowFPS=0', 'ShowClock=0', 'ShowFrameTime=0', 'ShowSplash=0', 'TutorialProgress=4',
             '[RenoDX.DLSS5.Update]', 'AutoCheck=0', '[RenoDX.DLSS5]']
    for key, value in settings.items():
        if not re.fullmatch(r'[a-zA-Z0-9]+', key) or not re.fullmatch(r'-?[0-9]+(\.[0-9]+)?', str(value)):
            raise ValueError('Expected a numeric Nexus setting: ' + key)
        lines.append(f'{key}={value}')
    return ('\r\n'.join(lines) + '\r\n').encode('utf-8')


def capture_options(args, dev):
    script, folder = args.capture_script, args.output
    if args.samples or args.capture_plan:
        if not dev:
            raise ValueError('Scene Feed diagnostics require the DEV candidate')
        script = TOOLS / 'scene_feed_capture.py'
        if args.capture_plan:
            source = guard._plain_path(args.capture_plan)
            if source.is_file():
                if source.name != 'scene-feed-plan.json':
                    raise ValueError('Use the prepared Scene Feed plan or its containing directory')
                source = source.parent
            plan = scene_feed_capture.load_plan(source / 'run', GAME, steam_scene=args.scene)
            data = json.dumps(plan, sort_keys=True, indent=2).encode('utf-8')
            folder = runner.local_output_root(args.output / ('plan-' + digest(data)[:16]))
            if not args.seal:
                with (folder / 'scene-feed-plan.json').open('xb') as stream:
                    stream.write(data)
        else:
            folder = scene_feed_capture.prepare(['--mode', 'read', '--sr-status', '--output-root', str(args.output),
                                                  '--samples', *(['static'] * args.samples)])
        scene_feed_capture.load_plan(folder / 'run', GAME, steam_scene=args.scene)
    if (script is None and args.seconds != 0) or (script is not None and not 10 <= args.seconds <= 360):
        raise ValueError('Timed capture requires a script with a 10 to 360 second hold')
    return script, folder / 'run'


def deployment(args, inputs):
    out = args.output
    stage = guard._plain_path(out / 'fixture')
    script, run = capture_options(args, inputs['devControl'])
    if run.exists() or (out / 'started.json').exists():
        raise FileExistsError('RE4 requires a fresh output directory')
    options = SimpleNamespace(game=GAME, scene=args.scene, launch_arg=[], candidate_dir=None,
                              reference_dir=guard._plain_path(args.reference_dir) if args.reference_dir else None,
                              input_mode='controller' if args.scene != 'window' else 'auto', controller_path=None,
                              external_addon_path=stage / steam_game.MODULES[0], capture_seconds=args.seconds,
                              capture_script=script)
    location = steam_game.locate_install(options)
    _, binary, exe, manifest, _ = location
    if (binary.drive.upper() != out.drive.upper() or exe.parent != binary or exe.name.lower() != 're4.exe'
            or binary != guard._plain_path(manifest).parent / 'common' / steam_game.PROFILES[GAME]['install_dir']):
        raise ValueError('Expected the Steam RE4 installation on the same drive as the protected output')
    idle()
    cfg = steam_game.resolve_target(options, location=location)
    steam_game.preflight_steam_launch(cfg['steam'], cfg['app_id'])
    host = bridge_deploy._official_host(inputs, Path(inputs['officialDirectory']), False)
    fixed = {}
    for name, sha in inputs['sha256'].items():
        path = guard._plain_path(stage / name, file=True)
        if not path.is_relative_to(stage) or runner.sha(path) != sha.lower():
            raise ValueError('Unexpected candidate input: ' + name)
        fixed[str(path)] = sha.lower()
    mods = [binary / name for name in MOD_NAMES if (binary / name).exists()]
    for path in mods:
        if guard._plain_path(path, file=True).stat().st_nlink != 1:
            raise ValueError('Expected an independent mod entry: ' + path.name)
    if any(p not in mods for pattern in ('*.addon', '*.addon64') for p in binary.glob(pattern)):
        raise ValueError('An unrecognized ReShade add-on is present. No files changed.')
    payloads = {binary / 'dxgi.dll': host.read_bytes(),
                binary / 'ReShade.ini': reshade_settings(stage, inputs['settings'])}
    if args.fsr2 is not None or args.window_mode is not None:
        config = guard._plain_path(binary / 'local_config.ini', file=True)
        payloads[config] = game_settings(config.read_bytes(), args.fsr2, args.window_mode)
    overlays = [*payloads, binary / 'ReShade.log', binary / 'shader.cache2', binary / 'RenoDX-DLSS5-crash.log']
    journal = limiter_path(exe)
    if journal.exists():
        cfg['lock_files'].append(str(journal))
    else:
        overlays.append(journal)
    controls = set(map(Path, cfg['lock_files'] + cfg['restorable_files'])) | set(overlays) | set(mods)
    sources = [manifest, exe, host, out / 'inputs.json', Path(__file__), TOOLS / 're4_deploy.ps1',
               *(Path(module.__file__) for module in (steam_game, guard, runner, bridge_deploy, scene_feed_capture))]
    if script == TOOLS / 'scene_feed_capture.py':
        sources.append(run.parent / 'scene-feed-plan.json')
    plan = dict(game=cfg, run=str(run), inputs=seals(sources), baseline=seals(controls), disabled=list(map(str, mods)),
                staged={str(k): digest(v) for k, v in payloads.items()}, fsr2=args.fsr2, window_mode=args.window_mode,
                original_names=sorted(p.name for p in binary.iterdir() if p.is_file()))
    plan['seal'] = digest(json.dumps(plan, sort_keys=True).encode('utf-8'))
    return plan, payloads, overlays, fixed


def stage_file(path, content, expected, written):
    # Verify and stage under one exclusive handle. Remember a partial write
    # for recovery without accepting a subsequent unrelated modification.
    import msvcrt
    handle = guard._config_handle(path, guard.GENERIC_READ | guard.GENERIC_WRITE,
                                  guard.OPEN_EXISTING if expected else guard.CREATE_NEW)
    try:
        fd = msvcrt.open_osfhandle(handle, os.O_BINARY | os.O_RDWR)
    except BaseException:
        guard._kernel.CloseHandle(handle)
        raise
    with os.fdopen(fd, 'r+b', buffering=0) as stream:
        if expected and digest(stream.read()) != expected:
            raise RuntimeError('RE4 target changed after backup: ' + path.name)
        try:
            stream.seek(0)
            if stream.write(content) != len(content):
                raise OSError('Incomplete RE4 staging write')
            stream.truncate()
            os.fsync(stream.fileno())
        finally:
            stream.seek(0)
            written[path] = digest(stream.read())
        if written[path] != digest(content):
            raise RuntimeError('RE4 staging hash mismatch: ' + path.name)


def perform(out, context, plan, payloads, overlays, fixed):
    cfg = dict(plan['game'], filesystem_context=context)
    run, binary = Path(plan['run']), Path(cfg['executable']).parent
    mods = list(map(Path, plan['disabled']))
    baseline = plan['baseline']
    controls = list(map(Path, baseline))
    life = runner.output_lifecycle
    area = life.open_game_capture(runner.ROOT, out / 'protection')
    work = area / life.CAPTURE_WORK
    # Park originals outside disposable capture-work until every name and
    # byte has been restored. No dependency is linked to the game.
    hold = area / 'parked'
    parked, written = {}, {}
    result, proof = 1, None
    stopped = exited = restored = True

    def before_restore():
        nonlocal proof, stopped, exited
        if any((run / name).exists() for name in ('owned-process.json', 'startup-pending.json',
                                                   'capture-ready.json', 'guard-complete.json')):
            proof = read(run / 'guard-complete.json')
            if not proof['collectors_stopped'] or not proof['owned_process_exited']:
                raise RuntimeError('Preserve RE4 backups until the collector and game have exited')
        stopped = True
        idle()
        exited = True
        for src, dst in reversed(list(parked.items())):
            if not src.exists() and fingerprint(dst) == baseline[str(src)] and dst.stat().st_nlink == 1:
                dst.rename(src)
        log = binary / 'ReShade.log'
        if log.is_file() and fingerprint(log) != baseline[str(log)]:
            with log.open('rb') as source, (out / 'ReShade.log').open('xb') as output:
                shutil.copyfileobj(source, output)

    def verify_held(entry, record, handle):
        path = Path(entry['path'])
        if path == limiter_path(Path(cfg['executable'])) and handle is not None:
            if entry['status'] != 'absent' or not proof:
                raise RuntimeError('Unattributed RE4 limiter journal. Keep the original in place.')
            archive_limiter(Path(cfg['executable']), record, out)
        elif path in payloads and record['observed_sha256'] not in (entry.get('sha256'), written.get(path, entry.get('sha256'))):
            raise RuntimeError('Unexpected concurrent RE4 loader or configuration update: ' + path.name)

    try:
        hold.mkdir()
        with guard.ProtectedFiles(mods, work / 'loader-backup') as snapshot:
            if any(entry['sha256'] != baseline[entry['path']] for entry in snapshot.manifest):
                raise RuntimeError('RE4 mod changed before backup')
        if cfg['steam_scene'] != 'window':
            cfg['ocr_executable'] = runner.prepare_ocr(cfg, run.parent)
        runner.dump(out / 'started.json', dict(seal=plan['seal'], started=runner.stamp(), game=str(run)))
        restored = False
        try:
            with guard.restorable_settings(overlays, work / 'original', before_restore=before_restore,
                                           verify_held=verify_held):
                if seals(controls) != baseline:
                    raise RuntimeError('RE4 files changed since preflight')
                idle()
                for src in mods:
                    dst = guard._plain_path(hold / src.name)
                    if dst.exists() or fingerprint(src) != baseline[str(src)]:
                        raise RuntimeError('Unexpected RE4 isolation target: ' + src.name)
                    src.rename(dst)
                    parked[src] = dst
                isolated = {str(dst): baseline[str(src)] for src, dst in parked.items()}
                runner.dump(out / 'isolated-mods.json', isolated)
                with fixed_hashes(isolated | fixed):
                    for path, content in payloads.items():
                        stage_file(path, content, baseline[str(path)], written)
                    if any((binary / name).exists() for name in MOD_NAMES) or seals(payloads) != plan['staged']:
                        raise RuntimeError('RE4 isolation or staging changed')
                    loader = str(binary / 'dxgi.dll')
                    with fixed_hashes({loader: plan['staged'][loader]}):
                        runner.dump(out / 'deployed.json', dict(seal=plan['seal'], stage=plan['staged'], game=str(run)))
                        stopped = exited = False
                        result = runner.run_trials(cfg, run, retries=0)
        finally:
            after = seals(controls)
            changed = [key for key in after if baseline[key] != after[key]]
            extra = sorted({p.name for p in binary.iterdir() if p.is_file()} - set(plan['original_names']))
            checks = work / 'original/after.json'
            restored = (stopped and exited and not changed and not any(hold.iterdir())
                        and (proof is None or proof['verified']) and checks.is_file()
                        and all(item['restored'] for item in read(checks)))
            runner.dump(out / 'verified.json', dict(after=after, changed=changed, restored=restored, guard=proof,
                        seal=plan['seal'], runner_result=result, extra=extra, game=str(run)))
        if not restored or proof is None:
            raise RuntimeError('RE4 restoration or exit could not be verified. Keep the fixture for recovery.')
        print('RESTORED', len(controls), 'extra', extra, flush=True)
        return result
    finally:
        life.finish_game_capture(area, 'Passed' if result == 0 and proof and restored else 'Failed',
                                 collectors_stopped=stopped, game_exited=exited, originals_restored=restored)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--scene', choices=steam_game.PROFILES[GAME]['scenes'], default='window')
    parser.add_argument('--reference-dir', type=Path)
    parser.add_argument('--fsr2', type=int, choices=range(5))
    parser.add_argument('--window-mode', type=int, choices=range(3))
    parser.add_argument('--seconds', type=int, default=0)
    capture = parser.add_mutually_exclusive_group()
    capture.add_argument('--samples', type=int, choices=range(1, 91))
    capture.add_argument('--capture-plan', type=Path)
    capture.add_argument('--capture-script', type=Path)
    parser.add_argument('--seal')
    args = parser.parse_args()
    out = args.output = guard._plain_path(args.output)
    steam_game.verify_write_scope(out)
    context = normal_process.require_normal_context()
    with runner.runner_lock() if args.seal else nullcontext():
        plan, payloads, overlays, fixed = deployment(args, read(out / 'inputs.json'))
        if not args.seal:
            runner.dump(out / 'preflight.json', plan)
            print('PREFLIGHT', plan['seal'], 'mods', [Path(p).name for p in plan['disabled']], flush=True)
            return 0
        if args.seal != plan['seal'] or read(out / 'preflight.json')['seal'] != args.seal:
            raise RuntimeError('RE4 preflight inputs changed')
        return perform(out, context, plan, payloads, overlays, fixed)


if __name__ == '__main__':
    raise SystemExit(main())
