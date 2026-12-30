"""Check cold DX11 engine hints on recorded scene-feed/1 passes without a GPU."""
import argparse
import hashlib
import json
from pathlib import Path, PureWindowsPath
import subprocess
import uuid

import numpy as np

from scene_feed import _capture_path, extent, load_frames, read_texture, ue4_velocity

ROOT = Path(__file__).resolve().parents[2]


def digest(path):
    with Path(path).open("rb") as stream:
        sha = hashlib.sha256()
        for block in iter(lambda: stream.read(1 << 20), b""):
            sha.update(block)
        return sha.hexdigest()


def one(rows, label):
    if len(rows) != 1:
        raise ValueError(f"expected one {label}, found {len(rows)}")
    return rows[0]


def compare_gpu(folder, decoded, candidate, pixels, mask, hashes):
    coverage, uv = decoded["coverage_plane"], decoded["motion_plane"]
    if coverage["format"] != 62 or uv["format"] != 34 or any(
            t[k] != candidate[k] for t in (coverage, uv) for k in ("x", "y", "width", "height")):
        raise ValueError("expected aligned R8_UINT coverage and RG16F motion")
    for t in (coverage, uv):
        t["file"] = _capture_path(folder, t["file"])
        hashes[Path(t["file"]).name] = digest(t["file"])
    labels = np.memmap(coverage["file"], mode="r", dtype=np.uint8)
    labels = labels.reshape(coverage["height"], coverage["row_pitch"])[:, :coverage["width"]]
    actual = read_texture(uv)
    if labels.shape != mask.shape or not np.isfinite(actual).all():
        raise ValueError("invalid saved GPU planes")
    # Compare only game-written texels. The engine prior has no camera fill.
    written = mask & (labels == 2)
    delta = actual[written] * extent(candidate)[0] - pixels[written]
    return {"mask_errors": int(((labels == 2) != mask).sum()), "camera": int((labels == 1).sum()),
            "written": int((labels == 2).sum()), "other": int(((labels != 1) & (labels != 2)).sum()),
            "max_abs_delta_px": float(np.max(np.abs(delta))) if delta.size else None}


def replay(args, frame, entry, receipt, sample):
    manifest = Path(_capture_path(args.sample, entry["file"]))
    if digest(manifest) != entry["sha256"]:
        raise ValueError("capture manifest digest mismatch")
    meta = one(load_frames(manifest), "recorded pass")
    if (meta["api"] != "d3d11" or meta["stage"] not in ("cs", "ps") or
            any(str(entry[k]) != str(meta[k]) for k in ("session", "stream", "frame", "pass", "shader", "qpc"))):
        raise ValueError("expected matching DX11 capture identity")
    motion = one([c for c in meta["candidates"] if c["kind"] == "motion" and c["source"] == "d3d11.srv"
                  and (args.slot is None or c["slot"] == args.slot)], "motion SRV (use --slot to disambiguate)")
    if motion["format"] not in (11, 34, 35):
        raise ValueError("expected RG16F, RG16 or RGBA16 UNORM motion")
    index, = [i for i, v in enumerate(meta["inputs"]) if v["binding"] == motion["binding"]]
    raw = read_texture(motion)
    rg = np.ascontiguousarray(raw[..., :2], dtype="<f4")
    engine = ((sample.get("after") or {}).get("dx11") or {}).get("engine") or {}
    request = {k: meta[k] for k in ("frame", "stage", "shader", "shader_bytes", "bindings_complete", "inputs", "outputs")}
    request.update(engine=engine, executable=PureWindowsPath(receipt["identity"]["path"]).name, motion_index=index)
    command = [args.reader, args.snapshot]
    if args.shader:
        command.append(args.shader)
    payload = json.dumps(request).encode() + b"\n" + rg.tobytes()
    result = subprocess.run(command, input=payload, stdout=subprocess.PIPE, check=True)
    header, _, values = result.stdout.partition(b"\n")
    report = json.loads(header)
    hashes = {manifest.name: entry["sha256"], Path(motion["file"]).name: digest(motion["file"])}
    report.update({k: meta[k] for k in ("session", "stream", "stage", "pass", "shader", "shader_bytes", "qpc")})
    grid = extent(motion)[0].astype(int)
    report.update(frame=frame, slot=motion["slot"], format=motion["format"], grid=grid.tolist(), sha256=hashes)
    cold = report["cold"]
    if "selected" in cold:
        typed = np.frombuffer(values, dtype="<f4").reshape(*rg.shape[:2], 3)
        pixels, mask = typed[..., :2], typed[..., 2].astype(bool)
        if not np.isfinite(pixels).all():
            raise ValueError("non-finite decoded motion")
        report.update(written=int(mask.sum()), missing=int((~mask).sum()),
                      written_zero=int(np.sum(mask & np.all(pixels == 0, axis=2))))
        if cold["selected"] == "unreal/ndc/x-/y+":
            expected = ue4_velocity(rg[mask], grid)
            report["max_abs_delta_px"] = float(np.abs(pixels[mask] - expected).max()) if expected.size else None
            report["mask_errors"] = int((mask != (rg[..., 0] != 0)).sum())
            report["unwritten_nonzero"] = int(np.count_nonzero(np.any(pixels[~mask] != 0, axis=-1)))
            decoded = meta.get("decoded") or {}
            if args.compare_gpu and decoded.get("type") == "ue4" and "coverage_plane" in decoded and "motion_plane" in decoded:
                report["gpu"] = compare_gpu(args.sample, decoded, motion, pixels, mask, hashes)
    for name, recorded in entry.get("guide_sha256", {}).items():
        if name in hashes and recorded != hashes[name]:
            raise ValueError("guide digest mismatch")
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for field in ("reader", "snapshot", "sample", "receipt"):
        parser.add_argument("--" + field, type=Path, required=True)
    parser.add_argument("--shader", type=Path)
    parser.add_argument("--slot", type=int)
    parser.add_argument("--compare-gpu", action="store_true", help="compare saved UE4 decoded planes when present")
    parser.add_argument("--frames", nargs="+", type=int, required=True)
    args = parser.parse_args()
    args.sample = args.sample.resolve(strict=True)
    inputs = {key: value for key, value in vars(args).items() if isinstance(value, Path) and value.is_file()}
    sources = {key: digest(value) for key, value in inputs.items()}
    receipt = json.loads(args.receipt.read_text(encoding="utf-8-sig"))
    sample = one([s for s in receipt["samples"] if s["name"] == args.sample.name], "matching sample")
    frames = []
    for frame in args.frames:
        entry = one([f for f in sample["frames"] if f["frame"] == frame], f"pass for frame {frame}")
        frames.append(replay(args, frame, entry, receipt, sample))
    if any(digest(path) != sources[key] for key, path in inputs.items()):
        raise ValueError("input changed during replay")
    report = {"schema": "scene-motion-family/1", "level": "CPU", "sha256": sources, "frames": frames}
    directory = ROOT / "tmp" / "scene-feed" / "family" / uuid.uuid4().hex
    if not directory.resolve().is_relative_to(ROOT / "tmp"):
        raise ValueError("unsafe output location")
    directory.mkdir(parents=True)
    path = directory / "result.json"
    with path.open("x", encoding="utf-8") as stream:
        json.dump(report, stream, indent=2, allow_nan=False)
    print(path)


if __name__ == "__main__":
    try:
        main()
    except (KeyError, ValueError, OSError, subprocess.CalledProcessError) as error:
        raise SystemExit(str(error)) from error
