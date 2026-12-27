"""Verify the pinned Scene Feed subset or stage a reviewed upstream update offline."""

import argparse
import hashlib
import json
import posixpath
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
VENDOR = ROOT / 'third_party/mfg-unlocker'
NATIVE = 'source/native/'
INCLUDE = re.compile(rb'(?m)^([ \t]*#[ \t]*include[ \t]*")([^"\r\n]+)(")')
TESTS = ('scene_graph', 'live_policy', 'mip_bias_policy', 'census_policy',
         'engine_fingerprint', 'constant_copies')


def digest(data):
    return hashlib.sha256(data).hexdigest()


def subset(tree):
    """Keep tests byte-for-byte. Localize includes only inside native headers."""
    pending = ['LICENSE', 'tests/analyze_scenefeed_census.py',
               NATIVE + 'scene_feed/shaders/compose.hlsl', NATIVE + 'scene_feed/frame_snapshot.h']
    pending.extend(f'tests/scene_feed/{test}_tests.cpp' for test in TESTS)
    files = {}
    while pending:
        name = pending.pop()
        if name in files:
            continue
        if not (name in ('LICENSE', 'tests/analyze_scenefeed_census.py')
                or (name.startswith((NATIVE, 'tests/scene_feed/'))
                    and name.endswith(('.h', '.cpp', '.hlsl', '.hlsli')))):
            raise ValueError(f'Unexpected upstream dependency {name}')
        source = (tree / name).resolve(strict=True)
        if not source.is_relative_to(tree) or not source.is_file():
            raise ValueError(f'Unsafe source path {name}')
        data = source.read_bytes()
        data.decode('utf-8-sig')
        parent = posixpath.dirname(name)

        def resolve(match):
            key = match[2].decode('ascii')
            if not re.fullmatch(r'[A-Za-z0-9_./-]+', key) or key.startswith('/') or '..' in key.split('/'):
                raise ValueError(f'Unexpected include {key}')
            child = f'{parent}/{key}' if (tree / parent / key).is_file() else NATIVE + key
            pending.append(child)
            if not name.startswith(NATIVE):
                return match[0]
            relative = posixpath.relpath(child, parent)
            return match[1] + relative.encode('ascii') + match[3]

        local = INCLUDE.sub(resolve, data) if name.endswith(('.h', '.cpp', '.hlsl', '.hlsli')) else data
        files[name] = (data, local)
    return files


def stage(tree, destination, tag, commit):
    if not re.fullmatch(r'[a-f0-9]{40}', commit) or not re.fullmatch(r'v\d+\.\d+\.\d+', tag):
        raise ValueError('Supply the reviewed release tag and full commit')
    files = subset(tree.resolve(strict=True))
    manifest = dict(repo='https://github.com/dashdogy/MFG-Unlocker', version=tag, commit=commit,
                    files={name: dict(upstream_sha256=digest(raw), sha256=digest(local))
                           for name, (raw, local) in sorted(files.items())})
    destination.mkdir(parents=True, exist_ok=False)
    for name, (_, local) in files.items():
        target = destination / name
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(local)
    (destination / 'upstream.lock.json').write_bytes((json.dumps(manifest, indent=2) + '\n').encode())
    return manifest


def verify(directory):
    manifest = json.loads((directory / 'upstream.lock.json').read_bytes())
    expected = manifest['files']
    paths = {file.relative_to(directory).as_posix() for prefix in ('source', 'tests')
             for file in (directory / prefix).rglob('*') if file.is_file() and '__pycache__' not in file.parts}
    if paths | {'LICENSE'} != set(expected):
        raise ValueError('Scene Feed upstream file list mismatch')
    for name, pins in expected.items():
        if digest((directory / name).read_bytes()) != pins['sha256']:
            raise ValueError(f'Vendored file differs from its pin: {name}')
    print(f"Verified {len(expected)} Scene Feed files from {manifest['version']} @ {manifest['commit']}")


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--stage', type=Path, help='new, non-existing staging directory')
    parser.add_argument('--source', type=Path, help='reviewed upstream release tree')
    parser.add_argument('--tag')
    parser.add_argument('--commit')
    args = parser.parse_args()
    if any(vars(args).values()):
        if not all(vars(args).values()):
            parser.error('--stage, --source, --tag and --commit must be given together')
        stage(args.source, args.stage, args.tag, args.commit)
    verify(args.stage or VENDOR)
