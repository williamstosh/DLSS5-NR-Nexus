"""Collect one bounded DEV phase sample inside a protected CaptureScript."""
import hashlib
from pathlib import Path
import re
import time
import uuid

from static_capture import ROOT, context, integer, read

CHUNK = 24576
CAPTURE_DRIVE = 'D:'


def validate_batch(data, frames, roi):
    integer(frames, 'phase_frames', 1, 12)
    pixels = {10: 8, 24: 4, 28: 4, 87: 4}.get(data['format'])
    if (not pixels or (data['width'], data['height']) != (192, 96)
            or data['plane_bytes'] != 192 * 96 * pixels or data['chunk_bytes'] != CHUNK
            or data['groups'] != frames or len(data['records']) != frames
            or any(not 0 <= data[k] <= 16384 or data[k] != roi.get(k, data[k]) for k in ('x', 'y'))):
        raise ValueError('Unexpected phase capture geometry')
    first, epoch, previous = 0, data['records'][0]['epoch'], 0
    for record in data['records']:
        count = record['count']
        if (not 1 <= count <= 5 or record['first'] != first or record['mask'] != (1 << count) - 1
                or record['epoch'] != epoch or epoch <= 0 or record['sequence'] <= previous):
            raise ValueError('Invalid source or phase order')
        first += count + 1
        previous = record['sequence']
    if data['planes'] != first:
        raise ValueError('Unexpected phase plane count')


def capture_phases(run, entry_script, step, settings):
    """Return a periods.json row for a sealed step, inside the caller's ETL scope."""
    import camera_sweep
    import desktop
    import runner
    from vfg_capture import Client, clock

    out, owner, _, remaining = context(run, entry_script, static_budget=False)
    stop = time.monotonic() + remaining - 12
    target = read(out / 'target.json')
    plan = target['phase_capture']
    path = Path(__file__).resolve()
    review = out / runner.output_lifecycle.CAPTURE_REVIEW
    if (out.drive.upper() != CAPTURE_DRIVE or not out.is_relative_to(ROOT / 'tmp')
            or review.resolve() != review or not review.is_dir()
            or target['game'] not in ('bridge-curse-dx12', 'bridge-curse-dx11', 'stray')
            or runner.sha(path) != plan['sha256'].lower() or step not in plan['steps']
            or not re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9_-]{0,63}', step['name'])
            or type(step.get('continuous', False)) is not bool):
        raise ValueError('Unexpected phase capture source, destination or step')
    frames = integer(step['phase_frames'], 'phase_frames', 1, 12)
    roi = {k: integer(step['phase_' + k], k, 0, 16384) for k in ('x', 'y') if 'phase_' + k in step}
    if len(roi) == 1:
        raise ValueError('Supply both phase ROI coordinates or neither')
    if time.monotonic() + 6 >= stop:
        raise TimeoutError('Insufficient phase capture time')

    def check():
        if time.monotonic() >= stop or (out / 'capture-cancel.json').exists():
            raise TimeoutError('Phase capture cancelled or deadline reached')
        desktop.require_foreground(owner, 'Streamline phase sample')

    def wait(seconds):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            check()
            time.sleep(min(.05, max(0., end - time.monotonic())))

    check()
    camera_sweep.verify_scene(out, owner)
    bounds = desktop.client_screen_rect(owner)
    if (bounds[2] - bounds[0], bounds[3] - bounds[1]) != (3840, 2160):
        raise ValueError('Phase camera movements require the verified 4K client')
    # No client journal: chunk receipts contain raw game pixels.
    client = Client(owner['pid'], str(owner['created']), timeout=2)
    check()
    state = client.status(deadline=min(stop, time.monotonic() + client.timeout))['state']
    if (not state.get('available') or not settings
            or any(key not in state['settings'] or state['settings'][key] != value for key, value in settings.items())):
        raise RuntimeError('Unexpected phase settings')
    events = []
    continuous = step.get('continuous') is True
    count, delta, interval = (36, 4, .006) if continuous else (3, 180, .045)

    def pulse(dx):
        check()
        t = clock()
        desktop.move_camera(owner, dx, 0)
        events.append(dict(dx=dx, begin_qpc=t, end_qpc=clock()))
        wait(interval)

    def move_camera(forward):
        for _ in range(count):
            pulse(delta if forward else -delta)
        if forward:
            wait(.75)

    return record_batch(client, owner, out, review, step['name'] + '_phases', settings, frames, roi,
                        events, stop, check, wait, move_camera)


def record_batch(client, owner, out, review, label, settings, frames, roi, events, stop, check, wait, move=None):
    """Read a bounded DEV sample after the caller has verified process identity and scene."""
    import runner
    from vfg_capture import clock

    path = Path(__file__).resolve()
    folder = review / label
    receipt = out / (label + '.json')
    if receipt.exists() or receipt.is_symlink():
        raise FileExistsError('Phase receipt already exists')
    folder.mkdir()
    raw = folder / 'planes.raw'
    capture_id = uuid.uuid4().hex
    meta = dict(name=label, pid=owner['pid'], created=str(owner['created']), hwnd=owner['hwnd'],
                capture_id=capture_id, requested=frames, roi=roi, settings=dict(settings),
                script_sha256=runner.sha(path), inputs=events, plane_sha256=[], complete=False)

    def command(action, **values):
        check()
        request = dict(id=uuid.uuid4().hex, op='dlss_mfg_phase_probe', action=action,
                       capture_id=capture_id, **values)
        response = client._request(request, min(stop, time.monotonic() + client.timeout))
        if not response['ok'] or response.get('status') != 'observed':
            meta['rejected'] = dict(action=action, reason=response.get('reason', 'unknown'))
            raise RuntimeError('Phase command rejected: ' + str(meta['rejected']))
        data = response['capture']
        if data['capture_id'] != capture_id:
            raise RuntimeError('Phase capture identity changed')
        return data

    attempted = False
    try:
        if move:
            move(True)
        meta['start'] = clock()
        attempted = True
        meta['arm'] = command('arm', frames=frames, **roi)
        if meta['arm']['phase'] != 'recording':
            raise RuntimeError('Unexpected arm receipt')
        if move:
            move(False)
        deadline = min(stop, time.monotonic() + 7)
        while True:
            data = meta['capture'] = command('status')
            if data['phase'] == 'ready':
                break
            if data['phase'] not in ('recording', 'draining') or time.monotonic() >= deadline:
                raise RuntimeError('Phase capture failed: ' + data['phase'] + '/' + data['reason'])
            wait(.03)
        meta['end'] = clock()
        validate_batch(data, frames, roi)
        with raw.open('xb') as f:
            for plane in range(data['planes']):
                digest = hashlib.sha256()
                for offset in range(0, data['plane_bytes'], CHUNK):
                    piece = command('read', plane=plane, offset=offset)
                    if (piece['phase'] != 'ready' or piece['plane'] != plane or piece['offset'] != offset
                            or len(piece['hex']) != CHUNK * 2):
                        raise ValueError('Unexpected phase chunk')
                    payload = bytes.fromhex(piece['hex'])
                    if len(payload) != CHUNK or f.write(payload) != CHUNK:
                        raise ValueError('Incomplete phase payload')
                    digest.update(payload)
                meta['plane_sha256'].append(digest.hexdigest())
        meta.update(raw_sha256=runner.sha(raw), raw_bytes=raw.stat().st_size, read_end=clock())
    except BaseException as exc:
        meta['error'] = type(exc).__name__
        raise
    finally:
        try:
            if attempted:
                meta['cancel'] = command('cancel')
                if meta['cancel']['phase'] != 'cancelled' or meta['cancel']['pending']:
                    raise RuntimeError('Unretired phase capture')
                meta['complete'] = 'error' not in meta
        except Exception as exc:
            meta['release_error'] = type(exc).__name__
            if 'error' not in meta:
                raise
        finally:
            runner.dump(receipt, meta)
    check()
    return dict(name=label, start=meta['start'], end=meta['end'], settings=dict(settings), inputs=events,
                probe='phases', capture_id=capture_id, receipt_sha256=runner.sha(receipt))
