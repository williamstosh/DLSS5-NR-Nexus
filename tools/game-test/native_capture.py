"""Native reference pixels inside the existing protected gameplay capture hold."""
import csv
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time

import camera_sweep
import desktop
import runner
from static_capture import context, read
import vfg_capture as vfg

ROOT = Path(__file__).resolve().parents[2]
SAMPLER = ROOT / ".local/game-test/native-frame-sequence.exe"
SOURCE = Path(__file__).with_name("native-frame-sequence.cpp")
SCHEMA = "nexus-native-fg-capture/1"
WIDTH, HEIGHT, MAX_ROWS = 3840, 2160, 37
BPP = {10: 8, 24: 4, 28: 4, 87: 4}
NATIVE_SETTINGS = {"NeuralUplift": 0, "NRIndependentFG": 0, "NRTemporalGuideEstimation": 0,
                   "NRUnifiedDLSSSR": 0, "NRVideoSRMode": 0,
                   "UiMonitorVisible": 0, "UiMonitorKeepVisible": 0}
STEPS = ("slow", "fast")
EXTRA_PROVIDERS = (
    "{AE4F8626-8265-40D1-A70B-11B64240E8E9} 0x1000000000000000 4\n"
    "{0D216F06-82A6-4D49-BC4F-8F38AE56EFAB} 0xFFFFFFFFFFFFFFFF 5\n"
)


def digest(path):
    with Path(path).open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def native_ini_bytes(raw):
    """Change only the Nexus runtime section, preserving the original file encoding/layout."""
    bom = bytes((0xef, 0xbb, 0xbf)) if raw.startswith(bytes((0xef, 0xbb, 0xbf))) else b""
    raw = raw[len(bom):]
    headers = list(re.finditer(rb"(?m)^\[[^\r\n\]]+\][ \t]*\r?$", raw))
    indexes = [i for i, h in enumerate(headers) if h.group().strip() == b"[RenoDX.DLSS5]"]
    if len(indexes) != 1:
        raise ValueError("Native reference requires the installed [RenoDX.DLSS5] settings section")
    i = indexes[0]
    start = headers[i].end()
    end = headers[i+1].start() if i+1 < len(headers) else len(raw)
    section = raw[start:end]
    newline = b"\r\n" if b"\r\n" in raw else b"\n"
    for key in NATIVE_SETTINGS:
        pattern = rb"(?m)^" + re.escape(key.encode("ascii")) + rb"=[^\r\n]*"
        matches = list(re.finditer(pattern, section))
        if len(matches) > 1:
            raise ValueError(f"Ambiguous native reference setting: {key}")
        replacement = key.encode("ascii") + b"=0"
        if matches:
            section = re.sub(pattern, replacement, section)
        else:
            if not section.endswith(b"\n"):
                section += newline
            section += replacement + newline
    return bom + raw[:start] + section + raw[end:]


def verify_ini(path):
    raw = Path(path).read_bytes()
    if native_ini_bytes(raw) != raw:
        raise ValueError("Native reference settings changed during capture")
    return hashlib.sha256(raw).hexdigest()


def stage_native_settings(target, out):
    """Called only after the existing runner has backed up its restorable files."""
    policy = target["native_capture"]
    ini = Path(policy["ini"])
    if ini != Path(target["executable"]).parent / "ReShade.ini":
        raise ValueError("Native capture INI identity changed")
    raw = ini.read_bytes()
    if hashlib.sha256(raw).hexdigest() != policy["ini_before_sha256"]:
        raise ValueError("Native source configuration changed before protected staging")
    staged = native_ini_bytes(raw)
    if hashlib.sha256(staged).hexdigest() != policy["ini_staged_sha256"]:
        raise ValueError("Native source staging policy changed")
    if staged != raw:
        ini.write_bytes(staged)
    verified = verify_ini(ini)
    runner.dump(out / "native-settings.json", dict(path=str(ini), settings=NATIVE_SETTINGS.copy(),
        original_sha256=policy["ini_before_sha256"], staged_sha256=verified))

def prepare_target(target, encoding, *, sampler=SAMPLER):
    """Seal the sampler and actual protected INI before runner starts the game."""
    if encoding not in ("srgb", "pq"):
        raise ValueError("Native capture encoding must be srgb or pq")
    if target.get("steam_scene") not in ("continue", "dead-city", "inside-wall-slot-2",
                                         "hammerhead-05", "continue-103", "day-00", "continue-save"):
        raise ValueError("Native capture needs a confirmed gameplay scene")
    if target.get("capture_hold_seconds", 0) < 65:
        raise ValueError("Native capture requires at least a 65 second protected hold")
    ini = Path(target["executable"]).parent / "ReShade.ini"
    if ini not in [Path(p) for p in target["restorable_files"]]:
        raise ValueError("Native reference INI must belong to the existing protected configuration")
    original = ini.read_bytes()
    staged = native_ini_bytes(original)
    sampler = Path(sampler).resolve(strict=True)
    build = read(sampler.with_suffix(".json"))
    if (build["source_sha256"] != digest(SOURCE) or build["exe_sha256"] != digest(sampler)
            or build["cpu_check"] != "passed"):
        raise ValueError("Build the current native frame sampler with build-native-frame-sequence.ps1")
    target["native_capture"] = dict(schema=SCHEMA, source_only=True, encoding=encoding,
        settings=NATIVE_SETTINGS.copy(), ini=str(ini), sampler=str(sampler),
        ini_before_sha256=hashlib.sha256(original).hexdigest(), ini_staged_sha256=hashlib.sha256(staged).hexdigest(),
        sampler_sha256=build["exe_sha256"], source_sha256=build["source_sha256"],
        steps=list(STEPS), width=WIDTH, height=HEIGHT, max_frames=MAX_ROWS)


def check_capture_records(rows, identity, status, owner, output_bytes):
    """Validate actual sampler clock, full-frame layout, and exact output extent."""
    if not 13 <= len(rows) <= MAX_ROWS or [row["index"] for row in rows] != list(range(len(rows))):
        raise ValueError("Incomplete native frame capture")
    first = rows[0]
    bpp = BPP.get(first["format"])
    if bpp is None or output_bytes != len(rows)*WIDTH*HEIGHT*bpp:
        raise ValueError("Unsupported or incomplete native frame bytes")
    for i, row in enumerate(rows):
        if ((row["roi_x"], row["roi_y"], row["roi_w"], row["roi_h"]) != (0, 0, WIDTH, HEIGHT)
                or row["format"] != first["format"] or row["bytes_per_pixel"] != bpp
                or row["row_bytes"] != WIDTH*bpp or row["bytes"] != WIDTH*HEIGHT*bpp
                or row["masked_total"] or row["offset"] != i*row["bytes"]
                or row["qpc_hz"] != first["qpc_hz"] or row["qpc_hz"] <= 0
                or any(row[key] != first[key] for key in ("start_qpc", "deadline_qpc", "stop_qpc"))
                or not row["start_qpc"] <= row["last_present_qpc"] <= row["acquire_qpc"] <= row["copy_submit_qpc"] <= row["stop_qpc"]
                or (i and rows[i-1]["last_present_qpc"] >= row["last_present_qpc"])):
            raise ValueError("Native sample clock/layout mismatch")
    if (len(identity) != 20
            or identity[:4] != ["identity", str(owner["pid"]), str(owner["hwnd"]), str(owner["created"])]
            or list(map(int, identity[11:15])) != [0, 0, WIDTH, HEIGHT]
            or int(identity[15]) != first["qpc_hz"] or int(identity[16]) != first["start_qpc"]
            or int(identity[17]) != first["deadline_qpc"]
            or not status.startswith(f"capture-status,{first['format']},{len(rows)},0,0,{first['stop_qpc']},")
            or not 1 <= int(identity[19]) <= 12):
        raise ValueError("Native sampler identity mismatch")
    return first


def record(out, owner, step, exe, deadline):
    review = out / runner.output_lifecycle.CAPTURE_REVIEW
    review.mkdir(exist_ok=True)
    if review.resolve(strict=True) != review:
        raise RuntimeError("Managed capture review directory must stay inside this run")
    folder = review / step
    folder.mkdir()
    log = out / (step + "-native-sequence.log")
    events = []
    def check():
        if time.monotonic() > deadline or (out / "capture-cancel.json").exists():
            raise TimeoutError("Capture deadline or cancellation")
        desktop.require_foreground(owner, "native ground-truth sequence")
    def pulse(dx):
        check()
        qpc = vfg.clock()
        desktop.move_camera(owner, dx, 0)
        events.append(dict(dx=dx, begin_qpc=qpc, end_qpc=vfg.clock()))
    delay, delta = (.006, 5) if step == "slow" else (.009, -36)
    for _ in range(12):
        pulse(delta)
        time.sleep(delay)
    time.sleep(.2)
    cmd = [str(exe), str(owner["hwnd"]), str(owner["pid"]), str(owner["created"]),
           str(folder), "2000", "0", "0", str(WIDTH), str(HEIGHT)]
    env = dict(os.environ, TEMP=str(folder), TMP=str(folder), TMPDIR=str(folder), PYTHONDONTWRITEBYTECODE="1")
    with log.open("x", encoding="utf8") as f:
        proc = subprocess.Popen(cmd, cwd=folder, env=env, stdin=subprocess.DEVNULL, stdout=f,
                                stderr=subprocess.STDOUT, creationflags=subprocess.CREATE_NO_WINDOW)
        try:
            ready = time.monotonic() + 15
            while not (folder / "capture.ready").exists():
                check()
                if proc.poll() is not None:
                    raise RuntimeError(f"Sampler exited before ready: {proc.returncode}")
                if time.monotonic() >= ready:
                    raise TimeoutError("Sampler readiness")
                time.sleep(.002)
            motion_end = time.monotonic() + .75
            while time.monotonic() < motion_end and proc.poll() is None:
                pulse(delta)
                time.sleep(delay)
            while proc.poll() is None:
                check()
                time.sleep(.04)
            if proc.returncode:
                raise RuntimeError(f"Native sampler exited: {proc.returncode}")
        finally:
            if proc.poll() is None:
                (folder / "capture.stop").touch(exist_ok=False)
                try:
                    proc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    proc.terminate()
                    proc.wait(timeout=5)
    raw, csv_path = folder / "sequence.raw", folder / "sequence.csv"
    rows = [{k: int(v) for k, v in row.items()} for row in csv.DictReader(csv_path.read_text(encoding="ascii").splitlines())]
    lines = log.read_text(encoding="utf8").splitlines()
    identity = lines[1].split(",")
    first = check_capture_records(rows, identity, lines[-1], owner, raw.stat().st_size)
    intervals = [(b["last_present_qpc"]-a["last_present_qpc"])*1000/first["qpc_hz"] for a,b in zip(rows,rows[1:])]
    rec = dict(name=step, owner=owner, phase=step, source_only=True, source_path=str(raw),
        csv=str(csv_path), source_sha256=digest(raw), csv_sha256=digest(csv_path), rows=len(rows),
        dxgi_format=first["format"], display_colorspace=int(identity[7]), display_bpc=int(identity[8]),
        sdr_white_level=int(identity[18]), warmup_copies=int(identity[19]), adapter_luid=identity[4:6],
        qpc_hz=first["qpc_hz"], start=first["start_qpc"], end=first["stop_qpc"],
        intervals_ms=intervals, accumulated=[row["accumulated"] for row in rows],
        inputs=events, sampler_sha256=digest(exe), output_size=raw.stat().st_size)
    runner.dump(out / (step + "-native.json"), rec)
    return rec


def collect(run):
    out, owner, _, remain = context(run, __file__, static_budget=False)
    stop = time.monotonic() + remain - 10
    if not out.is_relative_to(ROOT / "tmp") or remain < 55:
        raise RuntimeError("Native capture requires remaining protected hold and project tmp")
    if any(not Path(os.environ[k]).resolve(strict=True).is_relative_to(ROOT / "tmp") for k in ("TEMP","TMP","TMPDIR")):
        raise RuntimeError("Project D-only capture")
    target = read(out / "target.json")
    policy = target["native_capture"]
    if (policy["schema"] != SCHEMA or not policy["source_only"] or policy["settings"] != NATIVE_SETTINGS
            or policy["steps"] != list(STEPS) or (policy["width"],policy["height"],policy["max_frames"]) != (WIDTH,HEIGHT,MAX_ROWS)):
        raise RuntimeError("Invalid native capture policy")
    camera_sweep.verify_scene(out, owner)
    ini = Path(policy["ini"])
    if ini != Path(owner["path"]).parent / "ReShade.ini":
        raise RuntimeError("Native reference INI identity changed")
    staged = read(out / "native-settings.json")
    first_ini = verify_ini(ini)
    if staged["settings"] != policy["settings"] or staged["staged_sha256"] != policy["ini_staged_sha256"]:
        raise RuntimeError("Native settings staging receipt mismatch")
    exe = Path(policy["sampler"]).resolve(strict=True)
    if digest(exe) != policy["sampler_sha256"] or digest(SOURCE) != policy["source_sha256"]:
        raise RuntimeError("Sampler identity changed")
    game = Path(owner["path"]).parent
    addon = Path(target.get("external_addon_path") or game / target["required_module"])
    loaded = {str(Path(p)):runner.sha(Path(p)) for p in desktop.modules(owner)
              if Path(p).name.casefold() in {addon.name.casefold(), "nexus-temporal.dll", "dxgi.dll",
                  "nvngx_dlssg.dll", "libxess_fg.dll", "nvvfxvideoframegeneration.dll"}}
    matches = [sha for path,sha in loaded.items() if Path(path) == addon]
    if matches != [target["addon_sha256"]]:
        raise RuntimeError("Loaded candidate identity mismatch")
    runner.dump(out / "native-loaded.json", loaded)
    # Two complete 37-frame sequences can occupy nearly 4.92GB in FP16.
    required = len(STEPS)*MAX_ROWS*WIDTH*HEIGHT*8 + 192*1024*1024
    if shutil.disk_usage(out).free < required:
        raise RuntimeError(f"Native reference capture needs {required} available bytes")
    for _ in range(15):
        desktop.require_foreground(owner, "scene stabilization")
        time.sleep(.16)
    periods = []
    with vfg.trace(out, owner, 192, providers_text=vfg.PROVIDERS + EXTRA_PROVIDERS) as trace:
        runner.dump(out / "live-trace-start.json", dict(trace))
        for step in STEPS:
            periods.append(record(out, owner, step, exe, stop))
            verify_ini(ini)
            runner.dump(out / "periods.json", periods)
            time.sleep(.35)
    if not trace.get("stopped") or not trace.get("etl_sha256"):
        raise RuntimeError("Missing completed display ETL")
    runner.dump(out / "acceptance.json", dict(schema=SCHEMA, owner=owner,
        qpc_hz=trace["qpc_frequency"], native_source_only=True, encoding=policy["encoding"],
        loaded=loaded, settings=NATIVE_SETTINGS.copy(), ini_before_sha256=first_ini,
        ini_after_sha256=verify_ini(ini), sampler_sha256=policy["sampler_sha256"],
        staging_receipt_sha256=digest(out / "native-settings.json"),
        target_sha256=digest(out / "target.json"),
        receipts={step:digest(out / (step+"-native.json")) for step in STEPS}))
    runner.dump(out / "capture-complete.json", dict(pid=owner["pid"], completed=True))


if __name__ == "__main__":
    collect(sys.argv[1])
