"""Read a live bridge session, physical PresentMon receipts and optional Reflex ETW.

Does not launch, activate or terminate either render process. Only opt-in
fixture or protected temporary deployment settings write to the bound DEV Carrier. Pass
raw Windows FILETIME ticks for --source-created. Run bridge_metrics.py against
the original JSONL after Carrier exits for a final, loss-checked report.
As a Steam runner CaptureScript, accept the verified run directory as the
only argument and sample ten seconds with DEV status and Reflex enabled.
Set NR_NEXUS_BRIDGE_TELEMETRY=0 to skip the independent process CPU and
whole-adapter NVML samples stored in capture.json.
For an ObserveRebind run, NR_NEXUS_OBSERVE_SOURCE=1 requests a second,
PID-specific wire on the same DEV ETW collector. To test a separate local
build, supply both NR_NEXUS_DUAL_PRESENTMON and NR_NEXUS_DUAL_PRESENTMON_SHA256.
"""

import argparse
from bisect import bisect_left, bisect_right
from collections import Counter, defaultdict
from contextlib import ExitStack, contextmanager
import ctypes as ct
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import time
import uuid
from xml.etree import ElementTree as ET

import bridge_metrics
import bridge_telemetry
import desktop
import fg_timing
import frayxel_trace
import reflex_timing
import runner
import vfg_capture
from dev_control import Client, ProtocolError
from guard import _plain_path
from output_lifecycle import finish, initialize, recover_orphaned_work, register_disposable, register_private_scratch, retain
from receipt_json import write_json
from static_capture import CARRIER_CAPTURE_MIN_REMAINING, context, read


PCL = "{0d216f06-82a6-4d49-bc4f-8f38ae56efab}"
PROVIDERS = (f"{fg_timing.DXGI_PROVIDER} 0x2 5\n"
             f"{fg_timing.VFG_PROVIDER} 0xffffffffffffffff 5\n"
             f"{PCL} 0xffffffffffffffff 5\n")
clock = vfg_capture.clock
SOURCE_API = {"dx9": 0x9000, "dx10": 0xA000, "dx11": 0xB000, "dx12": 0xC000,
              "opengl": 0x10000, "vulkan": 0x20000}
MONITOR = Path("NR-Nexus/monitor/nexus-presentmon.exe")
SL_POLICY = ("NativeDLSSG", "ReflexLimitUs", "ReflexLimitRefused", "DriverTargetFps", "DriverIntervalUs",
             "DriverTargetUs", "DriverVSync", "VSyncSupported", "SourceSync", "SourceFlags", "ProxySync",
             "ProxyFlags", "DriverVRR", "DriverIFlip")
SL_TEXT = ("Stage", "DisabledBy", "RejectedBy")
SL_RECEIPT = ("NativeDLSSG", "ColorOnly", "Tagged", "Enabled", "Confirmed", "Result", "Status", "SlResult",
              "Reset", "Reported", "FeatureBound", "RequestedPhases", "Evaluations", "RecordedMask",
              "Incomplete", "CallbackTimeout", "Disabled", "Rejected", *SL_TEXT)
SL_GUIDES = ("GuideJitterX4096", "GuideJitterY4096", "GuideMotionJittered", "GuideClipToPrevious", "GuideClip8Q")
VFG_POLICY = ("OutputGeneration", "Multiplier", "SyncInterval", "PresentFlags", "OutputLimitFps", "OutputLimitOwner")

# The development pipe distinguishes JSON booleans from numeric choices.
# SR/HDR have separate settings queries. Some FG fields are receipt-only.
HOT_KEYS = {
    "NRCarrierQueueLimit": (1, 2, "status"),
    "NRFullscreenMode": (0, 2, "status"),
    "NeuralUplift": (0, 1, "status"),
    "NRUnifiedDLSSSR": (0, 1, "sr"),
    "NRSceneFeed": (0, 1, "scene_feed"),
    "NRDLSSSRUnifiedRatio": (0, 1, "sr"),
    "NRDLSSSRGlobalRatio": (0, 10000, "sr"),
    "NRVideoSRMode": (0, 2, "sr"),
    "NRVideoSRQuality": (1, 4, "sr"),
    "NRVideoSRStrength": (0, 100, "sr"),
    "NRVideoSRPassesBefore": (0, 4, "sr"),
    "NRHdrBackend": (0, 3, "hdr"),
    "NRIndependentFG": (0, 2, "status"),
    "NRIndependentFGBackend": (0, 3, "status"),
    "NRDLSSMFGModel": (0, 3, "status"),
    "NRDLSSMFGMultiplier": (2, 6, "status"),
    "NRDLSSMFGDynamic": (0, 1, "status"),
    "NRIndependentVFGMultiplier": (2, 8, "receipt"),
    "NRIndependentVFGDynamic": (0, 1, "receipt"),
    "NRIndependentXeFGFrames": (1, 5, "receipt"),
    "NRIndependentXeFGDynamic": (0, 1, "receipt"),
    frayxel_trace.HUD_KEY: (0, 1, "receipt"),
}

# kDlssMfgModels uses configuration IDs, not the UI's display order or
# the standalone VFG inference model enumeration.
STREAMLINE_MODELS = ("DLSS-G", "XeSS-FG", "NVIDIA VFG", "Frayxel-FG")
STREAMLINE_ROUTE = ("NRIndependentFG", "NRIndependentFGBackend", "NRDLSSMFGModel")


def hot_schedule(entries, seconds):
    """Parse once per preflight or capture, never sort or merge user commands."""
    result = []
    for raw in entries:
        match = re.fullmatch(r"(0|[1-9][0-9]{0,2})(?:\.([0-9]{1,3}))?:([A-Za-z0-9_]+)=(0|[1-9][0-9]{0,4})", raw)
        if not match or match[3] not in HOT_KEYS:
            raise ValueError(f"Expected seconds:known_key=integer for a supported hot setting: {raw!r}")
        offset = 1000 * int(match[1]) + int((match[2] or "").ljust(3, "0"))
        if offset >= seconds * 1000 or (result and offset <= result[-1]["offset_ms"]):
            raise ValueError("Hot setting times must be strictly increasing and inside the capture")
        key, value = match[3], int(match[4])
        minimum, maximum, _ = HOT_KEYS[key]
        if not minimum <= value <= maximum or (key == "NRDLSSSRGlobalRatio" and 0 < value < 3333):
            raise ValueError(f"Invalid hot setting value for {key}")
        if key in ("NeuralUplift", "NRUnifiedDLSSSR", "NRSceneFeed", "NRDLSSSRUnifiedRatio"):
            value = bool(value)
        result.append(dict(offset_ms=offset, key=key, value=value))
    return result


def check_hot_fixture(args, directory, report):
    """Bind hot writes to their launcher's active, private Carrier."""
    run = directory.parent
    if protected := getattr(args, "protected_hot", None):
        if (run != protected.run or args.carrier != protected.exe or args.hot_settings != protected.entries
                or args.jsonl != protected.exe.with_name("NR-Nexus-Bridge.jsonl")):
            raise RuntimeError("Protected hot settings differ from the approved capture")
        check_binding(args.binding, report["source"], report["output"], report["session"])
        protected.require_current()
        report["hot_settings_sha256"] = protected.digest
        return
    if args.carrier != run / "NR-Nexus-Carrier/nexus-carrier.exe" or args.jsonl != args.carrier.with_name("NR-Nexus-Bridge.jsonl"):
        raise ValueError("DEV hot settings require the fixture's own Carrier and diagnostics")
    if getattr(args, "binding", None):
        # The Xonotic launcher has already verified its inputs and parent.
        check_binding(args.binding, report["source"], report["output"], report["session"])
        return
    marker = read(run / "artifact-lifecycle.json")
    request = read(run / "request.json")
    foreground = read(run / "foreground.json")
    if (marker["status"] != "Running" or Path(marker["entry"]) != runner.ROOT / "tests/cross_api/pipeline.ps1"
            or not runner.acceptance_owner_is_parent(marker["ownerPid"])
            or request["dev"] is not True or request.get("hot_settings", []) != args.hot_settings
            or request.get("observe_rebind", False) is not getattr(args, "observe_rebind", False)
            or request["capture_seconds"] != args.seconds or Path(report["source"]["path"]) != run / "source_app.exe"
            or any(foreground[k] != report["source"][k] for k in ("pid", "created", "hwnd"))):
        raise RuntimeError("Missing active source fixture or mismatched hot settings")


def positive(value):
    return type(value) is int and 0 < value < 2**64


def profiles(game, carrier):
    """Read NVAPI DRS for two image paths. No profile or settings mutation APIs."""
    if ct.sizeof(ct.c_void_p) != 8:
        raise OSError("NVAPI profiles require a 64-bit Python process")
    images = {"source": Path(game), "carrier": Path(carrier)}
    if any(not p.is_absolute() or p.suffix.lower() != ".exe" or len(p.as_posix()) >= 2048 for p in images.values()):
        raise ValueError("Specify two absolute EXE paths for driver lookup")
    module = ct.CDLL("nvapi64.dll", winmode=0x800)  # LOAD_LIBRARY_SEARCH_SYSTEM32
    query = module.nvapi_QueryInterface
    handle, uint = ct.c_void_p, ct.c_uint32
    query.argtypes, query.restype = [uint], handle

    def api(key, *args):
        address = query(key)
        if not address:
            raise OSError(f"NVAPI function 0x{key:08X} unavailable")
        return ct.CFUNCTYPE(ct.c_int32, *args)(address)

    # Match the public DRS structure versions used in driver_game_settings.hpp.
    class Setting(ct.Structure):
        _fields_ = [("version", uint), ("name", ct.c_wchar * 2048), ("id", uint), ("kind", uint),
                    ("location", uint), ("predefined", uint), ("valid", uint),
                    ("defaults", uint * 1025), ("current", uint * 1025)]

    class Profile(ct.Structure):
        _fields_ = [("version", uint), ("name", ct.c_wchar * 2048), ("gpu", uint), ("preset", uint),
                    ("applications", uint), ("settings", uint)]

    if ct.sizeof(Setting) != 12320 or ct.sizeof(Profile) != 4116:
        raise OSError("Unexpected NVAPI layout")
    initialize_api, unload = api(0x0150E828), api(0xD22BDD7E)
    create, destroy, load = api(0x0694D52E, handle), api(0xDAD9CFF8, handle), api(0x375DBD6B, handle)
    find = api(0xEEE566B2, handle, ct.c_wchar_p, handle, handle)
    global_profile = api(0x617BFF9F, handle, handle)
    info, get = api(0x61CD6FD6, handle, handle, handle), api(0x73BF8338, handle, handle, uint, handle)
    session = handle()

    def check(code):
        if code:
            raise OSError(f"NVAPI DRS error {code}")

    def inspect(image):
        profile = handle()
        application = (uint * (20492 // 4))()
        application[0] = ct.sizeof(application) | (4 << 16)
        code = find(session, image.as_posix(), ct.byref(profile), application) if image else -166
        if code == -166:  # NVAPI_EXECUTABLE_NOT_FOUND
            check(global_profile(session, ct.byref(profile)))
        else:
            check(code)
        details = Profile(version=ct.sizeof(Profile) | (1 << 16))
        check(info(session, profile, ct.byref(details)))
        result = dict(image=str(image) if image else None, name=details.name, application_count=details.applications,
                      scope="global" if code == -166 else "application")
        for key, identifier in (("fps", 0x10835002), ("vsync", 0x00A879CF),
                                ("gsync_requested", 0x10A879AC), ("gsync_application", 0x1194F158)):
            field = Setting(version=ct.sizeof(Setting) | (1 << 16))
            status = get(session, profile, identifier, ct.byref(field))
            if not status and field.kind != 0:
                status = -5
            result[key] = dict(status=status, value=None if status else field.current[0],
                               location=None if status else field.location,
                               predefined=None if status else bool(field.predefined))
        result["vsync"]["mode"] = {0x60925292: "application", 0x08416747: "off", 0x47814940: "on",
                                   0x18888888: "fast"}.get(result["vsync"]["value"])
        return result

    check(initialize_api())
    try:
        check(create(ct.byref(session)))
        check(load(session))
        return dict(evidence="NVAPI DRS profile values, not observed presentation", global_profile=inspect(None),
                    **{role: inspect(image) for role, image in images.items()})
    finally:
        if session:
            destroy(session)
        unload()


class Feed:
    """Consume complete append-only records. Slots may retire out of order."""
    def __init__(self, path, source_pid, generation, start, hz, stable_seconds=0):
        self.path, self.source_pid, self.generation = path, source_pid, generation
        self.start, self.hz, self.offset, self.file_id = start, hz, 0, None
        self.stable_seconds = stable_seconds
        self.session, self.frames, self.epoch, self.locked = None, [], 0, False
        self.warmup_edge = None
        self.observation = None
        self.hidden_frames = []

    def poll(self):
        try:
            stream = self.path.open("rb")
        except FileNotFoundError:
            if self.file_id is None:
                return
            raise
        with stream:
            info = os.fstat(stream.fileno())
            identity = info.st_dev, info.st_ino
            if self.file_id not in (None, identity) or info.st_size < self.offset:
                raise RuntimeError("Carrier diagnostics were replaced or truncated")
            self.file_id = identity
            stream.seek(self.offset)
            # Bound each poll even if the writer is still appending.
            while self.offset < info.st_size:
                line = stream.readline(65537)
                if len(line) > 65536:
                    raise ValueError("Oversized bridge record")
                if not line.endswith(b"\n"):
                    break
                self.offset = stream.tell()
                self.add(json.loads(line))

    def add(self, row):
        if not isinstance(row, dict) or row.get("schema") != 1:
            raise ValueError("Unknown bridge record")
        if self.locked and self.observation is not None:
            if (any(row.get(k) != self.session[k] for k in bridge_metrics.IDENTITY)
                    or any(k in row and row[k] != self.session[k] for k in ("source_window", "output_window"))):
                raise RuntimeError("Output observation changed process, session or window")
        if self.locked and row.get("processor_pid") == self.session["processor_pid"] and any(
                row.get(k) != self.session[k] for k in bridge_metrics.IDENTITY):
            raise RuntimeError("Carrier PID changed source or session")
        if row.get("source_pid") != self.source_pid:
            return
        if row.get("type") == "session":
            keys = (*bridge_metrics.IDENTITY, "source_window", "output_window", "frequency")
            if (not all(positive(row.get(k)) for k in keys) or row["processor_pid"] == self.source_pid
                    or row["source_window"] == row["output_window"]):
                raise ValueError("Missing or invalid source and output identities")
            if self.locked:
                raise RuntimeError("Carrier session changed during capture")
            if self.generation is not None and row["generation"] != self.generation:
                self.session, self.frames = None, []
                return
            self.session, self.frames, self.epoch = row, [], 0
            self.warmup_edge = None
            return
        if not self.session or any(row.get(k) != self.session[k] for k in bridge_metrics.IDENTITY):
            return
        if row["type"] == "output" and not self.locked:
            # A late game capture starts at the session header, which can
            # include a complete output change during the startup movies.
            bridge_metrics.validate_output(self.session, row)
            bridge_metrics.validate_output_step(self.warmup_edge, row)
            if row["display_epoch"] <= self.epoch or row["qpc"] > clock():
                raise ValueError("Invalid warmup output boundary")
            self.warmup_edge = row
            self.frames, self.epoch = [], row["display_epoch"]
            return
        if row["type"] == "output" and self.observation is not None:
            self.output_boundary(row)
            return
        if row["type"] == "memory":
            if row.get("final") is True or row.get("records_dropped") != 0:
                if self.locked:
                    raise RuntimeError("Carrier stopped or lost diagnostics during capture")
                self.session, self.frames = None, []
            return
        if row["type"] != "frame":
            raise ValueError("Unexpected bridge record")
        if (row.get("presented_qpc") or 0) < self.start:
            return
        times = [row.get(key) for key in bridge_metrics.TIMES]
        epoch = row.get("display_epoch")
        if (self.session["frequency"] != self.hz or not positive(epoch) or not positive(row.get("sequence"))
                or not all(map(positive, times)) or sorted(times) != times or times[0] < self.session["session_qpc"]):
            # Early captures can predate the carrier, but cannot be part of a live sample.
            if not self.locked:
                if self.stable_seconds:
                    self.frames.clear()
                return
            raise ValueError("Invalid live bridge clock, frame or epoch")
        success = (row.get("editing") is False and row.get("redraw") is False
                   and type(row.get("present_result")) is int and row["present_result"] == 0)
        usable = row.get("visible") is True and success
        if (self.locked and self.observation is not None and self.observation["output_rebinds"]
                and success and row.get("visible") is False):
            self.check_epoch(row)
            self.hidden_frames.append(row)
            return
        if self.locked and self.observation is not None and usable:
            begin = self.observation.get("start_qpc")
            # Initial size negotiation can precede the measurement window.
            # Neither a delayed frame nor a resize may erase a measured epoch.
            if begin and (row["submitted_qpc"] >= begin or self.observation["output_rebinds"]
                          or epoch <= self.epoch or any(f["submitted_qpc"] >= begin for f in self.frames)):
                self.check_epoch(row)
                self.frames.append(row)
                return
            if epoch > self.epoch:
                self.frames, self.epoch = [], epoch
                self.observation["display_epoch"] = epoch
            elif epoch < self.epoch:
                return
        if self.locked and (epoch != self.epoch or not usable):
            raise RuntimeError("Output hidden, redrawn, edited, reset or not presented")
        if epoch < self.epoch:
            return
        if not self.locked and self.warmup_edge is not None:
            edge = self.warmup_edge
            if edge.get("phase") in ("source", "created"):
                return
            if usable and (row["submitted_qpc"] < edge["qpc"]
                           or row["sequence"] < edge["sequence"] + (edge.get("phase") == "visible")):
                raise ValueError("Warmup frame predates output visibility")
        if epoch > self.epoch or not usable:
            self.frames, self.epoch = [], epoch
        if usable:
            self.frames.append(row)

    def output_boundary(self, row):
        bridge_metrics.validate_output(self.session, row)
        report = self.observation
        if "start_qpc" not in report or row["qpc"] < report["start_qpc"]:
            if report.get("hot_settings_sha256"):
                raise RuntimeError("Unscheduled output rebuild before protected hot capture")
            return
        preceding = next((e for e in reversed(report["hot_settings"]) if e.get("sent_qpc", 2**64) <= row["qpc"]), None)
        edges = report["output_rebinds"]
        if (not preceding or row["display_epoch"] != self.epoch + 1 or row["qpc"] > clock()
                or row["qpc"] >= self.observation_end):
            raise RuntimeError("Unbound or overlapping output rebuild")
        bridge_metrics.validate_output_step(edges[-1] if edges else None, row)
        phase = row.get("phase")
        if report.get("hot_settings_sha256") and not phase:
            raise RuntimeError("Protected hot capture requires a phased output handoff")
        if phase in ("created", "visible"):
            if preceding["request_id"] != edges[-1]["preceding_request_id"]:
                raise RuntimeError("Interleaved hot request during output handoff")
        else:
            prior = [f for f in self.frames if f["display_epoch"] == self.epoch]
            if (not prior or max(f["sequence"] for f in prior) >= row["sequence"]
                    or max(f["presented_qpc"] for f in prior) >= row["qpc"]):
                raise RuntimeError("Unbound or overlapping output rebuild")
            if phase == "source" and (preceding.get("sent_epoch") != self.epoch
                                      or preceding.get("receipt", {}).get("ok") is not True
                                      or preceding["receipt"].get("id") != preceding["request_id"]
                                      or preceding["receipt"].get("status") != "applied"):
                raise RuntimeError("Source handoff without a matching applied hot request")
        self.epoch = row["display_epoch"]
        edges.append(dict(row, preceding_request_id=preceding["request_id"]))

    def handing_off(self):
        edges = self.observation["output_rebinds"] if self.observation is not None else []
        return bool(edges and edges[-1].get("phase") in ("source", "created"))

    def check_epoch(self, row):
        # GPU slots can retire out of order. A delayed old frame belongs only
        # to the epoch proven by both its source sequence and Present times.
        boundaries = self.observation["output_rebinds"]
        i = row["display_epoch"] - self.observation["display_epoch"]
        if not 0 <= i <= len(boundaries):
            raise RuntimeError("Frame outside a confirmed output epoch")
        lower = boundaries[i - 1] if i else None
        upper = boundaries[i] if i < len(boundaries) else None
        phase = lower.get("phase") if lower else None
        # visible.sequence names the last hidden frame, not the next source.
        if (phase == "source" or row["visible"] != (phase != "created")
                or lower and (row["sequence"] < lower["sequence"] + (phase == "visible")
                              or row["submitted_qpc"] < lower["qpc"])
                or upper and (row["sequence"] >= upper["sequence"] + (upper.get("phase") == "visible")
                              or row["presented_qpc"] >= upper["qpc"])):
            raise RuntimeError("Frame outside a confirmed output epoch")

    def warmup_ready(self, count):
        if self.warmup_edge and self.warmup_edge.get("phase") in ("source", "created"):
            return False
        if len(self.frames) < count or len({f["sequence"] for f in self.frames}) < count:
            return False
        # Slots retire out of order. Measure one visible epoch by its actual
        # Present returns, never by time spent waiting in the polling loop.
        return not self.stable_seconds or self.visible_span() >= self.stable_seconds * self.hz

    def visible_span(self):
        stamps = [f["presented_qpc"] for f in self.frames]
        return max(stamps) - min(stamps) if stamps else 0

    def select(self, start, end):
        rows = sorted((f for f in self.frames if start <= f["source_qpc"] and f["presented_qpc"] < end),
                      key=lambda r: r["acquired_qpc"])
        if len(rows) < 2 or any(b["sequence"] <= a["sequence"] or b["source_qpc"] <= a["source_qpc"]
                                or b["acquired_qpc"] < a["presented_qpc"] for a, b in zip(rows, rows[1:])):
            raise RuntimeError("Insufficient or nonmonotonic source frames")
        if self.observation is not None:
            if self.handing_off():
                raise RuntimeError("Incomplete output handoff at capture end")
            edges = self.observation["output_rebinds"]
            handoffs = []
            for i, edge in enumerate(edges):
                if edge.get("phase") != "visible":
                    continue
                opening = edges[i - 2]
                state = bridge_metrics.validate_handoff(edges[i - 2:i + 1], [*rows, *self.hidden_frames])
                before = [r for r in rows if r["display_epoch"] == opening["display_epoch"] - 1]
                after = [r for r in rows if r["display_epoch"] == edge["display_epoch"]]
                if not before or not after:
                    raise RuntimeError("No measured visible frames on both sides of the output handoff")
                state.update(preceding_request_id=opening["preceding_request_id"],
                             previous_sequence=before[-1]["sequence"], next_sequence=after[0]["sequence"],
                             previous_present_qpc=before[-1]["presented_qpc"], next_submit_qpc=after[0]["submitted_qpc"],
                             source_hardware_display_available=False)
                for name in ("first_hidden_window_qpc", "last_hidden_window_qpc", "hidden_window_samples"):
                    if name in opening:
                        state[name] = opening[name]
                handoffs.append(state)
            if handoffs:
                self.observation["output_handoffs"] = handoffs
        return rows


def owner(lifetime, pid, *, created=None, path=None):
    actual = desktop.process_path(pid)
    if not actual or path is not None and Path(actual) != path:
        raise RuntimeError("Unexpected process image")
    times = desktop.retain_process_lifetime(lifetime, pid, actual)
    if not times:
        raise RuntimeError("Cannot retain target process")
    birth, exited = times()
    if exited or (created is not None and birth != created):
        raise RuntimeError("Target process creation time changed")
    return dict(pid=pid, path=actual, created=birth)


def window_state(source, output):
    for target in (source, output):
        if not desktop.window_alive(target) or desktop.u.IsIconic(target["hwnd"]):
            raise RuntimeError("Source or physical output window changed or was minimized")
    if not desktop.u.IsWindowVisible(source["hwnd"]):
        raise RuntimeError("Source window is not visible")
    ancestor = desktop.u.GetAncestor
    ancestor.argtypes, ancestor.restype = [ct.c_void_p, ct.c_uint], ct.c_void_p
    if desktop.u.GetForegroundWindow() != ancestor(source["hwnd"], 2):
        raise RuntimeError("Source lost foreground")
    return bool(desktop.u.IsWindowVisible(output["hwnd"]))


def check_windows(source, output, feed=None):
    # The asynchronous diagnostic writer can trail ShowWindow. A hidden
    # observation must always join a source edge stamped before that poll,
    # including when both transition edges arrive in the same log flush.
    deadline, hidden = None, []
    while True:
        visible = window_state(source, output)
        if feed is None or feed.observation is None:
            if not visible:
                raise RuntimeError("Physical output window is not visible")
            return
        if not visible:
            hidden.append(clock())
        edges = feed.observation["output_rebinds"]
        if hidden:
            opening = next((e for e in reversed(edges)
                            if e["qpc"] <= hidden[0] and e.get("phase") in ("source", "visible")), None)
            if opening and opening["phase"] == "source":
                if any(e.get("phase") == "visible" and opening["qpc"] < e["qpc"] <= hidden[-1] for e in edges):
                    raise RuntimeError("Hidden output after confirmed Carrier visibility")
                opening.setdefault("first_hidden_window_qpc", hidden[0])
                opening["last_hidden_window_qpc"] = hidden[-1]
                opening["hidden_window_samples"] = opening.get("hidden_window_samples", 0) + len(hidden)
                hidden.clear()
        if not hidden and visible != feed.handing_off():
            return
        if deadline is None:
            deadline = time.monotonic() + .15
        if time.monotonic() >= deadline:
            raise RuntimeError("Output visibility does not match a confirmed source handoff")
        time.sleep(.01)
        feed.poll()


def bind(lifetime, source, feed, exe, warmup, deadline):
    while time.monotonic() < deadline:
        feed.poll()
        if feed.warmup_ready(warmup):
            session = feed.session
            output = owner(lifetime, session["processor_pid"], path=exe)
            source["hwnd"], output["hwnd"] = session["source_window"], session["output_window"]
            rows = [r for r in runner.process_inventory(exe) if r["ProcessId"] == output["pid"]]
            if (len(rows) != 1 or rows[0].get("ParentProcessId") != source["pid"]
                    or Path(rows[0].get("ExecutablePath") or "") != exe or output["created"] < source["created"]
                    or not re.fullmatch(r'"' + re.escape(str(exe)) + r'" --session [1-9]\d*',
                                        rows[0].get("CommandLine") or "", re.I)):
                raise RuntimeError("Unexpected Carrier launch or parent")
            feed.locked = True
            feed.poll()
            check_windows(source, output)
            return output
        time.sleep(.05)
    raise TimeoutError("No matching live, visible Carrier session reached the warmup count")


def retire_logger(pid, child, token):
    # Match presentmon_trace_ownership.hpp. A realtime ETW session can
    # outlive its controller. Only our original GUID and name authorize stop.
    class Properties(ct.Structure):
        _fields_ = [("size", ct.c_uint32), ("provider_id", ct.c_uint32), ("context", ct.c_uint64),
                    ("timestamp", ct.c_uint64), ("guid", ct.c_ubyte * 16), ("client", ct.c_uint32),
                    ("flags", ct.c_uint32), ("counters", ct.c_uint32 * 14), ("thread", ct.c_void_p),
                    ("file_offset", ct.c_uint32), ("name_offset", ct.c_uint32), ("names", ct.c_wchar * 2048)]

    control = ct.WinDLL("advapi32").ControlTraceW
    control.argtypes = [ct.c_uint64, ct.c_wchar_p, ct.POINTER(Properties), ct.c_uint32]
    control.restype = ct.c_uint32
    name = f"NRNexus.PM.{pid}.{child}.{{{str(token).upper()}}}"
    props = Properties(size=ct.sizeof(Properties), name_offset=Properties.names.offset)
    status = control(0, name, ct.byref(props), 0)
    if status == 4201:  # ERROR_WMI_INSTANCE_NOT_FOUND
        return
    if status or bytes(props.guid) != token.bytes_le:
        raise RuntimeError(f"Cannot verify PresentMon logger identity ({status})")
    status = control(0, name, ct.byref(props), 1)
    if status not in (0, 4201):
        raise OSError(status, "Cannot retire owned PresentMon logger")


def select_monitor(default, observe_rebind):
    if not observe_rebind or os.environ.get("NR_NEXUS_OBSERVE_SOURCE") != "1":
        return default, None
    override = os.environ.get("NR_NEXUS_DUAL_PRESENTMON")
    expected = os.environ.get("NR_NEXUS_DUAL_PRESENTMON_SHA256")
    if not override and not expected:
        return default, runner.sha(default)
    from guard import _plain_path
    path = Path(override or "")
    if (not path.is_absolute() or path.name.lower() != "nexus-presentmon.exe"
            or not path.is_relative_to(runner.ROOT / "tmp") or not re.fullmatch("[0-9a-fA-F]{64}", expected or "")):
        raise ValueError("Supply the absolute project tmp/ dual monitor path with its SHA256")
    path = _plain_path(path, file=True)
    if not path.is_relative_to(runner.ROOT / "tmp") or runner.sha(path) != expected.lower():
        raise ValueError("Dual PresentMon input changed")
    return path, expected.lower()


@contextmanager
def collector(exe, output, hz, directory, deadline, reflex, *, source=None, source_primary=False):
    token = uuid.uuid4()
    pid = output["pid"]
    command = [str(exe), "--pid", str(pid), "--session-id", "{" + str(token) + "}"]
    if os.environ.get("NR_NEXUS_DIAGNOSE_SCAN") == "1":
        command.append("--diagnose-scan")
    if reflex:
        command.append("--pcl")
    if source_primary and (not source or reflex or not positive(output.get("created"))
                           or source.get("created") != output["created"] or source.get("hwnd") != output.get("hwnd")
                           or not positive(output.get("hwnd")) or Path(output["path"]) != directory.parent / "source_app.exe"):
        raise ValueError("Direct source monitor requires the bound fixture")
    if source:
        if ((source["pid"] == pid) != source_primary or not positive(source["pid"])
                or runner.sha(exe) != source["monitor_sha256"]):
            raise ValueError("Unexpected source PID or dual monitor image")
        source_path = Path(source["path"])
        if source_path.exists() or source_path != directory / "work" / f"source-{source['pid']}.npm1":
            raise ValueError("Unexpected source PresentMon output path")
        command += ["--source-primary"] if source_primary else ["--source-pid", str(source["pid"])]
        command += ["--source-output", str(source_path)]
    wire = directory / "presentmon.npm1"
    with wire.open("xb") as stream, (directory / "presentmon.log").open("xb") as log:
        child = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=stream, stderr=log,
                                 cwd=directory, creationflags=subprocess.CREATE_NO_WINDOW)
        try:
            process = desktop.process_metrics(child.pid)
            write_json(directory / "collector.json", dict(pid=pid, child=child.pid, session_id=str(token),
                                                          **({"source": source} if source else {}),
                                                          **({"source_primary": True} if source_primary else {}),
                                                          child_created=process["created"] if process else None,
                                                          executable=str(exe), sha256=runner.sha(exe)))
            with wire.open("rb") as reader:
                while True:
                    reader.seek(0)
                    text = reader.read(512)
                    if child.poll() is not None:
                        raise RuntimeError(f"PresentMon exited during startup: {text!r}")
                    if b"STATUS ready" in text and text.count(b"\n") >= 2:
                        if text.decode("ascii").splitlines()[:2] != [f"NPM1 HELLO {hz} {pid}", "NPM1 STATUS ready 0"]:
                            raise RuntimeError("Unexpected PresentMon handshake")
                        if source:
                            with source_path.open("rb") as companion:
                                first = companion.read(512).decode("ascii").splitlines()[:2]
                            if first != [f"NPM1 HELLO {hz} {source['pid']}", "NPM1 STATUS ready 0"]:
                                raise RuntimeError("Unexpected source PresentMon handshake")
                        break
                    if time.monotonic() >= deadline:
                        raise TimeoutError("PresentMon did not report ready")
                    time.sleep(.03)
            yield child
        finally:
            child.stdin.close()
            try:
                child.wait(timeout=8)
            except subprocess.TimeoutExpired:
                child.kill()  # Only the sidecar handle created in this block.
                child.wait(timeout=3)
                raise
            finally:
                retire_logger(pid, child.pid, token)
                write_json(directory / "collector-closed.json", dict(child=child.pid, session_id=str(token)))
    if child.returncode != 0:
        raise RuntimeError(f"PresentMon exit code {child.returncode}")


def status(output, mode):
    if mode == "off":
        return None
    try:
        client = Client(output["pid"], output["created"], timeout=1)
        response = client.status()
    except ProtocolError:
        raise
    except (TimeoutError, OSError) as error:
        if mode == "required":
            raise
        return dict(available=False, reason=str(error))
    valid = response.get("ok") is True and response.get("state", {}).get("available") is True
    if not valid and mode == "required":
        raise RuntimeError("Carrier DEV status unavailable")
    result = dict(available=valid, response=response)
    if not valid:
        return result
    state = response["state"]
    result["fg"] = {key: state.get(key) for key in ("nvidia_vfg", "streamline", "output_framerate")}
    result["fg"]["settings"] = {k: v for k, v in state.get("settings", {}).items()
                                if re.search("FG|VSync|Limiter|LimitFps|OutputFps", k, re.I)}
    result["observations"] = {}
    for action, fields in (("status", ("video_sr", "present_sr", "sr", "driver")),
                           ("hdr_status", ("hdr",)), ("scene_feed", ("scene_feed",))):
        try:
            reply = client.scene_feed("read") if action == "scene_feed" else client.sr_output_marker(action)
        except (TimeoutError, OSError) as error:
            result["observations"][action] = dict(ok=False, reason=str(error))
            continue
        result["observations"][action] = {k: reply.get(k) for k in ("ok", "code", "reason")}
        if reply.get("ok") is True:
            if action == "scene_feed" and not isinstance(reply.get("scene_feed"), dict):
                result["observations"][action].update(ok=False, reason="missing_scene_feed")
                continue
            result.update({k: reply.get(k) for k in fields})
            if action == "status" and "settings" in reply:
                result["sr_settings"] = reply["settings"]
    return result


def streamline_target(event, before, settings):
    """Only check the active independent Streamline route, not dormant preferences."""
    key = event["key"]
    if key not in STREAMLINE_ROUTE:
        return None
    previous = before.get("settings", {})
    route = {name: previous.get(name, settings.get(name)) for name in STREAMLINE_ROUTE}
    route[key] = event["value"]
    enabled, backend = route["NRIndependentFG"], route["NRIndependentFGBackend"]
    if enabled == 0 or backend in (0, 1, 2) or (backend is None and key == "NRIndependentFG"):
        return None
    model = route["NRDLSSMFGModel"]
    if (type(enabled) is not int or enabled not in (1, 2) or type(backend) is not int or backend != 3
            or type(model) is not int or model not in range(len(STREAMLINE_MODELS))):
        raise RuntimeError("Incomplete independent Streamline route for hot setting")
    installed = before.get("streamline") or {}
    prior = installed.get("installed_model")
    if prior is None:
        prior = previous.get("NRDLSSMFGModel")
    changed = (key == "NRDLSSMFGModel" and type(prior) is int and prior != model
               and previous.get("NRIndependentFG") in (1, 2) and previous.get("NRIndependentFGBackend") == 3)
    return dict(expected_model=model, name=STREAMLINE_MODELS[model], route=route,
                previous_model=prior, previous_output_generation=installed.get("output_generation"),
                model_changed=changed, attempts=0, verified=False)


def observe_streamline(event, settings, now, hz, visible_after=None):
    """A settings receipt and a still-presenting Carrier can both predate the SDK handoff."""
    check = event["streamline_check"]
    model = check["expected_model"]
    stream = event["runtime"]["streamline"] or {}
    generation = stream.get("output_generation")
    actual = stream.get("installed_model")
    sampled = stream.get("sampled_ns")
    group = stream.get("sdk_group_multiplier")
    floor = max(event["receipt_qpc"], visible_after or 0)
    if any(type(settings.get(k)) is not int or settings[k] != v for k, v in check["route"].items()):
        reason = "route_mismatch"
    elif not stream:
        reason = "streamline_unavailable"
    elif type(actual) is not int or actual != model:
        reason = "model_unconfirmed"
    elif not positive(generation) or (check["model_changed"] and generation == check["previous_output_generation"]):
        reason = "output_generation_unconfirmed"
    elif (check["model_changed"] and "sent_epoch" in event and
          (event["observed_epoch"] <= event["sent_epoch"] or not visible_after)):
        reason = "visible_rebind_pending"
    elif not positive(sampled) or not floor * 10**9 < sampled * hz <= now * 10**9:
        reason = "sample_outside_transition"
    elif type(group) is not int or group <= 1:
        reason = "sdk_group_pending"
    else:
        reason = "observed"
    observation = dict(qpc=now, reason=reason, installed_model=actual, output_generation=generation,
                       sampled_ns=sampled, sdk_group_multiplier=group, display_epoch=event.get("observed_epoch"),
                       visible_after_qpc=visible_after)
    check.setdefault("first", observation)
    check.update(attempts=check["attempts"] + 1, last=observation, verified=reason == "observed")
    return check["verified"]


class HotSchedule:
    """One write per event, followed by an independent observation on a later source frame."""
    def __init__(self, report, feed, child, end, *, protected=None):
        self.feed, self.child, self.end = feed, child, end
        self.protected = protected
        self.source, self.output = report["source"], report["output"]
        self.events, self.index = report["hot_settings"], 0
        self.before = report.get("dev_before", {}).get("fg", {})
        for event in self.events:
            event["target_qpc"] = report["start_qpc"] + (event["offset_ms"] * feed.hz + 999) // 1000
        self.client = Client(self.output["pid"], self.output["created"], journal=self.journal)

    def awaiting_present(self, event, latest):
        if failures := event.get("status_timeouts"):
            failed = failures[-1]
            if latest["sequence"] <= failed["sequence"] or latest["presented_qpc"] <= failed["expired_qpc"]:
                return True
        if "sent_epoch" not in event or not event.get("streamline_check", {}).get("model_changed"):
            return False
        # The first visible Present may immediately precede synchronous SDK
        # initialization. Wait for actual progress on the replacement output.
        return latest["display_epoch"] <= event["sent_epoch"] or not any(
            row["display_epoch"] == latest["display_epoch"] and row["sequence"] < latest["sequence"]
            and event["receipt_qpc"] <= row["presented_qpc"] < latest["presented_qpc"]
            for row in self.feed.frames[-64:])

    def guard(self):
        if self.child.poll() is not None:
            raise RuntimeError("PresentMon terminated during hot settings")
        self.feed.poll()
        check_windows(self.source, self.output, self.feed)
        now = clock()
        if not self.feed.locked or now >= self.limit:
            check = self.events[self.index].get("streamline_check")
            if check and not check["verified"]:
                reason = check.get("last", {}).get("reason", "no_visible_sample")
                raise TimeoutError(f"Streamline {check['name']} not verified before next command or capture end: {reason}")
            raise TimeoutError("Hot setting missed its capture interval")
        latest = max(self.feed.frames[-64:], key=lambda f: f["presented_qpc"])
        if self.feed.handing_off() or latest["display_epoch"] != self.feed.epoch:
            # No further DEV call may race a hidden or as-yet unpresented epoch.
            return now, None
        if latest["presented_qpc"] <= now and self.awaiting_present(self.events[self.index], latest):
            return now, None
        if not 0 <= now - latest["presented_qpc"] <= self.feed.hz:
            raise RuntimeError("No recent visible Carrier progress for hot setting")
        return now, latest

    def journal(self, kind, **fields):
        if kind == "dev_control_request" and fields["request"]["op"] == "set":
            # Client calls this immediately before transport after checking
            # the server's creation time. Never retry a mutation on timeout.
            if self.protected:
                self.protected.require_current()
            now, frame = self.guard()
            if frame is None or frame["display_epoch"] != self.feed.epoch:
                raise RuntimeError("No visible frame on the new output before mutation")
            if self.protected:
                desktop.require_foreground(self.source, "protected Carrier setting")
            self.events[self.index].update(request_id=fields["request"]["id"], sent_qpc=now,
                                           prior_sequence=frame["sequence"])
            if self.feed.observation is not None:
                self.events[self.index]["sent_epoch"] = self.feed.epoch

    def step(self, now):
        if self.index == len(self.events):
            return self.end
        event = self.events[self.index]
        if now < event["target_qpc"]:
            return event["target_qpc"]
        self.limit = self.events[self.index + 1]["target_qpc"] if self.index + 1 < len(self.events) else self.end
        try:
            now, frame = self.guard()
            if frame is None or frame["display_epoch"] != self.feed.epoch:
                return min(self.limit, now + max(1, self.feed.hz // 60))
            deadline = time.monotonic() + min(3, (self.limit - now) / self.feed.hz)
            key, value = event["key"], event["value"]
            if "receipt" not in event:
                response = self.client.set(key, value, deadline=deadline)
                settings = response.get("state", {}).get("settings", {})
                event["receipt_qpc"] = clock()
                event["receipt"] = {k: response.get(k) for k in ("ok", "id", "status", "reason", "message", "changes")}
                event["receipt"]["value"] = actual = settings.get(key)
                if (response.get("ok") is not True or response.get("status") not in ("applied", "unchanged")
                        or type(actual) is not type(value) or actual != value):
                    raise RuntimeError(f"DEV did not confirm {key}: {response.get('reason')}")
                if target := streamline_target(event, self.before, settings):
                    event["streamline_check"] = target
                return min(self.limit, event["receipt_qpc"] + max(1, self.feed.hz // 60))
            if (frame["source_qpc"] < event["receipt_qpc"]
                    or frame["sequence"] == event.get("observed_sequence")):
                return min(self.limit, now + max(1, self.feed.hz // 60))
            event["observed_sequence"] = frame["sequence"]
            if self.feed.observation is not None:
                event["observed_epoch"] = frame["display_epoch"]
            settings = self.observe(event, deadline)
            now, latest = self.guard()
            if settings is None or latest is None or frame["display_epoch"] != self.feed.epoch:
                return min(self.limit, now + max(1, self.feed.hz // 60))
            if "streamline_check" in event:
                visible_after = None
                if self.feed.observation is not None and event["observed_epoch"] > event["sent_epoch"]:
                    edges = self.feed.observation["output_rebinds"]
                    if (not edges or edges[-1]["display_epoch"] != event["observed_epoch"]
                            or edges[-1]["preceding_request_id"] != event["request_id"]
                            or edges[-1].get("phase") not in (None, "visible")):
                        raise RuntimeError("Unbound Streamline output after model change")
                    visible_after = edges[-1]["qpc"]
                if not observe_streamline(event, settings, now, self.feed.hz, visible_after):
                    # Re-query status only, on a later visible source frame.
                    return min(self.limit, now + max(1, self.feed.hz // 10))
            self.before = dict(settings=settings, streamline=event["runtime"]["streamline"])
            event["readback_qpc"] = now
            self.index += 1
            return self.limit
        except Exception as error:
            event["error"] = f"{type(error).__name__}: {error}"
            raise

    def observe(self, event, deadline):
        key = event["key"]
        method = HOT_KEYS[key][2]
        started = clock()
        try:
            observed = self.client.status(deadline=deadline)
        except TimeoutError as error:
            # Only this independent read is repeatable. A set, its recovery
            # query, other operations and unknown timeouts must still abort.
            if type(error) is not TimeoutError or str(error) not in (
                    "Development pipe I/O deadline expired", "Development pipe connection deadline expired"):
                raise
            expired = clock()
            event.setdefault("status_timeouts", []).append(dict(
                operation="status", sequence=event["observed_sequence"], display_epoch=self.feed.epoch,
                started_qpc=started, expired_qpc=expired, limit_qpc=self.limit, error=str(error)))
            if expired >= self.limit:
                raise
            return None
        state = observed.get("state", {})
        event["runtime"] = {k: state.get(k) for k in (
            "configuration_generation", "config_epoch", "presents", "successful_source_frames",
            "nr_features_created", "stages", "nvidia_vfg", "streamline", "output_framerate")}
        if (observed.get("ok") is not True or observed.get("status") != "observed"
                or state.get("available") is not True):
            raise RuntimeError("Hot setting DEV state unavailable")
        settings = state["settings"]
        if method in ("sr", "hdr"):
            reply = self.client.sr_output_marker("status" if method == "sr" else "hdr_status", deadline=deadline)
            event["runtime"].update({k: reply[k] for k in ("video_sr", "sr", "present_sr", "hdr") if k in reply})
            if reply.get("ok") is not True or reply.get("status") != "observed":
                raise RuntimeError(f"Hot setting {method} query failed: {reply.get('reason')}")
            settings = reply["settings"]
        elif method == "scene_feed":
            reply = self.client.scene_feed("read", deadline=deadline)
            if reply.get("ok") is not True or reply.get("status") != "complete":
                raise RuntimeError(f"Hot setting scene query failed: {reply.get('reason')}")
            settings = reply["scene_feed"]["requested"]
        # Standalone VFG/XeFG knobs are intentionally excluded from status.
        # A cached copy of the set receipt is not an independent readback.
        actual = settings.get(key)
        event["readback"] = dict(method=method, value=actual)
        if method != "receipt" and (type(actual) is not type(event["value"]) or actual != event["value"]):
            raise RuntimeError(f"Hot setting readback mismatch: {key}")
        if key == "NRCarrierQueueLimit":
            # The Carrier polls this setting independently of the add-on.
            limit = state.get("carrier_queue_limit")
            event["readback"]["observed"] = limit
            if type(limit) is not int or limit != actual:
                return None
        return state["settings"]


def hot_intervals(report, rows, packets, *, epoch=None, begin=0, end=2**64):
    # Omit in-flight transitions, including frames that straddle a command.
    # Even the following interval can include model warm-up or queue drain.
    intervals = []
    start = report["start_qpc"]
    for i, event in enumerate([*report["hot_settings"], None]):
        stop = event["sent_qpc"] if event else report["end_qpc"]
        lo, hi = max(start, begin), min(stop, end)
        if epoch is None or lo < hi:
            frames = [f for f in rows if lo <= f["source_qpc"] and f["presented_qpc"] < hi]
            roles = Counter(d.role for p in packets if p.outcome == "S" and lo <= p.start < hi
                            for d in p.displays if lo <= d.stamp < hi)
            interval = dict(start_qpc=lo, end_qpc=hi, after_event=i - 1 if i else None,
                            source_frames=len(frames), displayed_roles=dict(roles), steady_state=False)
            if epoch is not None:
                interval["display_epoch"] = epoch
            intervals.append(interval)
        if event:
            start = event["readback_qpc"]
    return intervals


def wait_output_tail(path, hwnd, begin, end, child, deadline):
    # The collector defers physical receipts until its watermark has passed
    # Present_Stop by 250 ms. Closing stdin cancels its pending records.
    active = set()
    with path.open("rb") as stream:
        while time.monotonic() < deadline:
            line = stream.readline()
            if not line.endswith(b"\n"):
                if child.poll() is not None:
                    raise RuntimeError("PresentMon terminated while waiting for physical receipts")
                stream.seek(-len(line), os.SEEK_CUR)
                time.sleep(.02)
                continue
            fields = line.split()
            if (len(fields) not in (8, 11) or fields[:2] != [b"NPM1", b"P"]
                    or fields[4] != b"S" or int(fields[6]) != hwnd):
                continue
            chain, start = int(fields[2]), int(fields[3])
            if begin <= start < end:
                active.add(chain)
            elif start >= end and chain in active:
                break


def drain_source_tail(report, child, feed):
    # The source side can stop making DXGI submissions as soon as the
    # Carrier resumes. Its last unresolved prefix expires after 2 seconds,
    # followed by the collector's 250 ms watermark. Keep both targets bound,
    # without extending either measured interval or requiring another Present.
    session = report["session"]
    if (not report.get("output_handoffs") or session.get("api") not in
            (SOURCE_API["dx10"], SOURCE_API["dx11"], SOURCE_API["dx12"])):
        return
    stop = report["output_handoffs"][-1]["visible_qpc"] + (9 * feed.hz + 3) // 4
    while (remaining := stop - clock()) > 0:
        if child.poll() is not None:
            raise RuntimeError("PresentMon stopped while draining source receipts")
        check_windows(report["source"], report["output"])
        feed.poll()
        time.sleep(min(.05, remaining / feed.hz))


def output_wire(path, session):
    wire = bridge_metrics.read_wire(path)
    if wire["reason"] or (wire["pid"], wire["hz"]) != (session["processor_pid"], session["frequency"]):
        raise RuntimeError(wire["reason"] or "PresentMon PID or QPC frequency changed")
    return wire


def output_packets(path, session, begin, end):
    packets, scope = packet_scope(output_wire(path, session), session, begin, end)
    return packets, dict(scope, sha256=runner.sha(path))


def packet_scope(wire, session, begin, end, tail_end=2**64):
    rows = [p for p in wire["packets"] if begin <= p.start < end]
    hwnd = session["output_window"]
    chains = {p.chain for p in rows if p.chain and p.hwnd == hwnd and p.outcome == "S" and p.displays}
    if len(chains) != 1:
        targeted = [p for p in rows if p.hwnd == hwnd and p.chain]
        starts = len({p.chain for p in targeted})
        pending = sum(p.outcome == "U" for p in targeted)
        raise RuntimeError("No unique displayed swapchain for the physical output HWND "
                           f"(displayed={len(chains)}, submitted_chains={starts}, packets={len(targeted)}, "
                           f"unresolved={pending})")
    chain, = chains
    packets = [p for p in rows if p.chain == chain]
    scans = [d for p in packets if p.outcome == "S" for d in p.displays if d.stamp < end]
    planes = {d.plane for d in scans if d.plane != (-1, -1)}
    if (not scans or len(planes) > 1 or (-2, -2) in planes or any(p.hwnd not in (0, hwnd) for p in packets)
            or any(b.start <= a.start for a, b in zip(packets, packets[1:]))):
        raise RuntimeError("Ambiguous physical presentation scope")
    roles = Counter(d.role for d in scans)
    outcomes = Counter(p.outcome for p in packets)
    tail = any(end <= p.start < tail_end and p.chain == chain and p.hwnd == hwnd and p.outcome == "S"
               for p in wire["packets"])
    multiplier = ((roles["B"] + roles["G"]) / roles["B"]
                  if roles["B"] and not roles["U"] and not outcomes["U"] else None)
    return packets, dict(chain=chain, packets=len(packets), displayed=len(scans), tail_observed=tail,
                         hardware=sum(d.hardware for d in scans), roles=dict(roles),
                         outcomes=dict(outcomes), displayed_content_per_base=multiplier)


def output_segments(path, report, rows):
    """Only attribute Present and scan receipts wholly inside one measured epoch."""
    session = report["session"]
    wire = output_wire(path, session)
    cuts = [report["start_qpc"], *(r["qpc"] for r in report["output_rebinds"]), report["end_qpc"]]
    intervals, segments, packets_by_epoch = [], [], {}
    report["presentmon"] = dict(available=False, steady_state=False, chain=None, displayed_content_per_base=None,
                                sha256=runner.sha(path), segments=segments)
    for i, (lo, hi) in enumerate(zip(cuts, cuts[1:])):
        epoch = report["display_epoch"] + i
        frames = [f for f in rows if f["display_epoch"] == epoch]
        if i and report["output_rebinds"][i - 1].get("phase") in ("source", "created"):
            if frames:
                raise RuntimeError("Visible frame counted during source handoff")
            # The source owns this interval. Never attribute hidden warmup
            # Presents or their delayed display records to the visible chain.
            continue
        segment = dict(display_epoch=epoch, start_qpc=lo, end_qpc=hi, source_frames=len(frames),
                       first_sequence=frames[0]["sequence"] if frames else None,
                       last_sequence=frames[-1]["sequence"] if frames else None,
                       available=False, steady_state=False)
        segments.append(segment)
        targeted = [p for p in wire["packets"] if lo <= p.start < hi and p.hwnd == session["output_window"]
                    and p.outcome == "S" and p.chain]
        if (len({p.chain for p in targeted}) > 1 or any(
                d.direct_source and d.direct_source[0] != epoch for p in targeted for d in p.displays)):
            raise RuntimeError("Unconfirmed physical output route change within one epoch")
        if len(frames) < 2:
            segment["reason"] = "insufficient_frames"
            continue
        begin, stop = frames[0]["submitted_qpc"], frames[-1]["presented_qpc"]
        segment.update(first_submit_qpc=begin, last_present_return_qpc=stop)
        try:
            # Only the final epoch may use a post-window packet to confirm
            # collector drain. Never count that packet as part of the sample.
            tail_end = hi + session["frequency"] if hi == report["end_qpc"] else hi
            packets, scope = packet_scope(wire, session, begin, stop, tail_end)
        except RuntimeError as error:
            segment["reason"] = str(error)
            continue
        if any(d.stamp < p.start for p in packets for d in p.displays):
            segment["reason"] = "inverted_display_receipt"
            continue
        packets = [p._replace(displays=[d for d in p.displays if d.stamp < stop]) for p in packets]
        packets_by_epoch[epoch] = packets
        segment.update(scope)
        segment.update(available=True, displayed_content_per_base=None)
        intervals.extend(hot_intervals(report, frames, packets, epoch=epoch, begin=lo, end=hi))
    report["presentmon"]["available"] = all(s["available"] for s in segments)
    report["hot_intervals"] = intervals
    if report.get("output_handoffs"):
        report["presentmon"]["scope"] = "visible_carrier_segments"
        if (not segments or not segments[0]["available"] or not segments[-1]["available"]
                or not segments[-1].get("tail_observed")):
            raise RuntimeError("Missing initial or final visible Carrier display receipts")
    if companion := report.get("source_presentmon"):
        source_wire = bridge_metrics.read_wire(companion["path"])
        if (source_wire["reason"] or source_wire["pid"] != session["source_pid"]
                or source_wire["hz"] != session["frequency"] or companion["hwnd"] != session["source_window"]):
            raise RuntimeError("Source collector PID, frequency, HWND or loss status changed")
        companion.update(sha256=runner.sha(companion["path"]), packets=len(source_wire["packets"]),
                         scope="source_window_during_handoff")
        scans = []
        for handoff in report.get("output_handoffs", []):
            result = bridge_metrics.source_handoff_scans(session, handoff, source_wire, wire, segments)
            handoff["source_hardware_display_available"] = result["available"]
            scans.append(result)
        companion.update(handoffs=scans, available=bool(scans and all(r["available"] for r in scans)))
    return packets_by_epoch


SOURCE_PROBES = ("BridgeInputRelay", "BridgeInputStatus")


LAYER_PROBES = frozenset(("SceneLayerStagedProbe", "StandaloneXeFGGuideSource",
                          "StandaloneXeFGGuideAccepted", "StandaloneFsrGenerate"))


def decode(path, receipt, pid, *, source_pid=None, phase_sample=False):
    """Read raw QPC events. Only the source bridge may supply pump receipts."""
    if source_pid is not None and (not positive(source_pid) or source_pid == pid):
        raise ValueError("Expected a separate source process")
    tag = "{http://schemas.microsoft.com/win/2004/08/events/event}"
    integer = fg_timing.etw_int
    headers, events, pcl = [], [], []
    fields = {"Marker", "FrameID", "Value", "IdThread", "MsgId", "Token", "Epoch", "Sequence", "Reported",
              "Result", "Confirmed", "EarlyReflex", "Ticket", "PingThread", "SourcePid", "SourceWindow",
              "OutputWindow", "Generation", "DisplayEpoch", "SourceSequence", "SourceQpc", "ForwardQpc",
              "ThreadMessage", "Message", "ExpectedMessage", "Foreground", "Posted", "Error", "PreviousTicket",
              "Relay", "Owner", "SourceThread", "RemovalQpc",
              "pIDXGISwapChain", "Flags", "PhysicalSwapChain", "OutputLimitWaitCount", "HResult",
              *SL_POLICY, *VFG_POLICY, *reflex_timing._HOST}
    # The extra submission details are diagnostic, independent of the
    # optional image sample and of the PCL / DXGI join.
    details = set(SL_RECEIPT + SL_GUIDES) - fields - frayxel_trace.FIELDS
    xml = ET.iterparse(path, events=("start", "end"))
    _, root = next(xml)
    for action, element in xml:
        if action != "end" or element.tag != tag + "Event":
            continue
        root.remove(element)
        system = element.find(tag + "System")
        provider = system.find(tag + "Provider").get("Guid", "").lower()
        if provider == fg_timing.ETW_TRACE_PROVIDER and system.findtext(tag + "Opcode") == "0":
            headers.append({e.get("Name"): e.text for e in element.findall(f"{tag}EventData/{tag}Data")})
            continue
        execution = system.find(tag + "Execution")
        event_pid = integer(execution.get("ProcessID")) if execution is not None else None
        if not event_pid or event_pid not in (pid, source_pid):
            continue
        code = integer(system.findtext(tag + "EventID"))
        name = element.findtext(f"{tag}RenderingInfo/{tag}Task") or ""
        if event_pid == source_pid:
            if provider != fg_timing.VFG_PROVIDER or name not in SOURCE_PROBES:
                continue
        elif provider == PCL:
            name = name.replace("ReflexStats", "PCLStats")
            if name not in ("PCLStatsInput", "PCLStatsEvent", "PCLStatsEventV3"):
                continue
        elif provider == fg_timing.VFG_PROVIDER and (name == "SceneConsumer" or name in LAYER_PROBES):
            # Diagnostic only. Keep names as text and validate the sequence
            # and output together, independently of the PCL/DXGI join.
            timestamp = system.find(tag + "TimeCreated")
            try:
                qpc = integer(timestamp.get("RawTime")) if timestamp is not None else None
            except ValueError:
                continue
            if positive(qpc):
                props = {e.get("Name"): (e.text or "").strip() for e in element.findall(f"{tag}EventData/{tag}Data")}
                events.append(dict(name=name, provider=provider, pid=event_pid, qpc=qpc, properties=props))
            continue
        elif provider == fg_timing.VFG_PROVIDER:
            if name not in frayxel_trace.EVENTS and name not in (
                    "StreamlineCarrierPing", "StreamlineLatencyPing", "StandaloneXeFGStreamline",
                    "StandaloneVfgDx12Present", "StreamlinePingInbox", "StreamlineCarrierRoute", "StreamlineCarrierPost"):
                continue
        elif provider == fg_timing.DXGI_PROVIDER and code in (42, 43):
            provider = "DXGI"
        else:
            continue
        qpc = integer(system.find(tag + "TimeCreated").get("RawTime"))
        tid = integer(execution.get("ThreadID"))
        if not positive(qpc) or not positive(tid):
            raise ValueError("Missing ETW raw QPC or thread")
        properties = {}
        for entry in element.findall(f"{tag}EventData/{tag}Data"):
            key = entry.get("Name")
            detail = name == "StandaloneXeFGStreamline" and key in details
            if detail or key in fields or (key in frayxel_trace.FIELDS and (
                    name in frayxel_trace.EVENTS or name == "StandaloneXeFGStreamline")):
                value = (entry.text or "").strip()
                if detail and key in SL_TEXT:
                    properties[key] = value
                    continue
                try:
                    properties[key] = int(value.lower() == "true") if value.lower() in ("true", "false") else integer(value)
                except ValueError:
                    if not detail:
                        raise
        if provider == PCL and name != "PCLStatsInput" and not {"Marker", "FrameID"} <= properties.keys():
            raise ValueError("Unrecognized PCL event")
        if name == "StandaloneXeFGStreamline" and "Token" not in properties:
            raise ValueError("Missing Streamline token")
        (pcl if provider == PCL else events).append(dict(name=name, provider=provider, id=code, pid=event_pid, tid=tid,
                                                         qpc=qpc, properties=properties))
    if len(headers) != 1:
        raise ValueError("Expected one ETL header")
    header = headers[0]
    if (integer(header.get("PerfFreq")) != receipt["qpc_frequency"] or integer(header.get("ReservedFlags")) != 1
            or any(integer(header.get(k)) != 0 for k in ("EventsLost", "BuffersLost"))
            or not 0 < (integer(header.get("StartTime")) or 0) < (integer(header.get("EndTime")) or 0)
            or header.get("SessionNameString", receipt["session"]) != receipt["session"]):
        raise ValueError("Unverified ETL session, clock, stop or loss")
    return events, pcl


def phase_windows(pcl):
    """Index the explicit FrameID / one-based phase / batch size emitted by both loggers."""
    markers = defaultdict(list)
    for e in sorted(pcl, key=lambda row: row["qpc"]):
        p = e["properties"]
        if p.get("Marker") in (22, 11, 12):
            markers[p["FrameID"]].append(e)
    windows = {}
    for token, records in markers.items():
        batch, *pairs = records
        count = batch["properties"].get("Value")
        if (batch["properties"]["Marker"] != 22 or not positive(count) or len(pairs) != 2 * count
                or any(e["tid"] != batch["tid"] or e["properties"]["Marker"] != 11 + i % 2
                       for i, e in enumerate(pairs))):
            continue
        for phase, (begin, end) in enumerate(zip(pairs[::2], pairs[1::2]), 1):
            windows[token, phase, count] = batch["tid"], begin["qpc"], end["qpc"]
    return windows


def physical_calls(dxgi, pcl, packets, identity, first, last):
    # The PresentMon and tracerpt sessions can stamp the same DXGI event at
    # different QPC ticks. A phase is eligible only when both starts belong
    # to its unique 11/12 envelope. Never pick the closest timestamp.
    chain = packets[0].chain
    calls = [call for (pid, _, swapchain), (_, group) in fg_timing.index_dxgi_presents(dxgi).items()
             if pid == identity["output_pid"] and swapchain == chain for call in group]
    calls.sort(key=lambda call: call["begin"]["qpc"])
    starts = [call["begin"]["qpc"] for call in calls]
    packets = sorted(packets, key=lambda packet: packet.start)
    stamps = [packet.start for packet in packets]
    windows = phase_windows(pcl)
    claims = Counter((d.token, d.phase, d.count) for packet in packets for d in packet.displays if d.token)
    for packet in packets:
        if (packet.chain != chain or packet.hwnd != identity["output_window"] or packet.outcome != "S"
                or len(packet.displays) != 1 or not first <= packet.start < last):
            continue
        display, = packet.displays
        # H is a whole refresh tied to a VSync DPC frame number. O can
        # represent multiple clocks and cannot prove a corrected scan.
        if not display.hardware or display.role == "R" or not packet.start <= display.stamp < last:
            continue
        key = None
        thread, lo, hi = None, packet.start, packet.start
        if display.token:
            key = display.token, display.phase, display.count
            if (key not in windows or claims[key] != 1
                    or display.role != ("B" if display.phase == display.count else "G")):
                continue
            thread, lo, hi = windows[key]
        i = bisect_left(starts, lo)
        if (not lo <= packet.start <= hi or bisect_right(stamps, hi) != bisect_left(stamps, lo) + 1
                or bisect_right(starts, hi) != i + 1):
            continue
        begin, end = calls[i]["begin"], calls[i]["end"]
        if (not end or end["result"] != 0 or begin["flags"] is None or begin["flags"] & 1
                or not first <= begin["qpc"] <= display.stamp
                or (key and (begin["tid"] != thread or not max(begin["qpc"], packet.start) < end["qpc"] <= hi))):
            continue
        yield packet, display, begin, end, key


def source_removal(sample, posts, removals, statuses):
    """Require the same private ticket in both processes, never an ordinary input_qpc."""
    ticket, owner = sample["ticket"], sample["carrier"]
    if len(posts[ticket]) != 1:
        return None, "missing_or_duplicate_post"
    post, = posts[ticket]
    p = post["properties"]
    if (post["tid"] != sample["ping_thread"] or p.get("SourcePid") != owner["source_pid"]
            or p.get("SourceWindow") != owner["source_window"] or p.get("Posted") != 1 or p.get("Error") != 0
            or not sample["forward_qpc"] <= post["qpc"] <= sample["ping_qpc"]):
        return None, "unverified_post"
    if len(removals[ticket]) != 1:
        return None, "missing_or_duplicate_remove"
    relay, = removals[ticket]
    r = relay["properties"]
    if (relay["pid"] != owner["source_pid"] or r.get("SourceWindow") != owner["source_window"]
            or r.get("Relay") != 1 or r.get("Flags") != 1 or r.get("Foreground") != 1
            or not sample["forward_qpc"] <= relay["qpc"] <= sample["ping_qpc"]):
        return None, "unverified_remove"
    # Older captures store the hook's QPC in the source snapshot only. Repeated
    # snapshots must agree exactly. Never substitute the ETW event timestamp.
    facts = {(s["SourceThread"], s["RemovalQpc"]) for s in statuses[ticket]
             if s.get("Owner") == 1 and s.get("Error") == 0 and s.get("SourceWindow") == owner["source_window"]
             and positive(s.get("SourceThread")) and positive(s.get("RemovalQpc"))}
    if "RemovalQpc" in r:
        facts.add((relay["tid"], r["RemovalQpc"]))
    if len(facts) != 1:
        return None, "missing_or_conflicting_remove_clock"
    thread, qpc = facts.pop()
    if (thread != relay["tid"] or not positive(qpc)
            or not sample["forward_qpc"] <= qpc <= sample["source_qpc"]):
        return None, "invalid_remove_clock_or_thread"
    return dict(source_thread=thread, removal_qpc=qpc, relay_event_qpc=relay["qpc"], post_event_qpc=post["qpc"]), None


def software_probe_timings(result, events, source, roles):
    """Break down linked SDK probes only. A source frame timestamp is not a pump receipt."""
    posts, removals, statuses = defaultdict(list), defaultdict(list), defaultdict(list)
    for event in events:
        if event["name"] == "StreamlineCarrierPost":
            posts[event["properties"].get("Ticket")].append(event)
    for event in source:
        p = event["properties"]
        if event["name"] == "BridgeInputRelay":
            removals[p.get("Ticket")].append(event)
        else:
            statuses[p.get("Ticket")].append(p)
    scale = 1000 / result["qpc_frequency"]
    groups = {g["token"]: g for g in result["groups"]}
    names = ("probe_to_source_remove", "source_remove_to_capture", "capture_to_marker8",
             "marker8_to_base", "first_generated_to_base")
    gaps = Counter()
    for sample in result["samples"]:
        removal, reason = source_removal(sample, posts, removals, statuses)
        if not removal:
            gaps[reason] += 1
        sample.update(removal=removal, removal_unavailable=reason)
        screens = groups[sample["token"]]["screens"]
        verified_pair = len(screens) > 1 and roles.get(screens[0]) == "G" and roles.get(screens[-1]) == "B"
        sample["segments_ms"] = dict(
            probe_to_source_remove=(removal["removal_qpc"] - sample["input_qpc"]) * scale if removal else None,
            source_remove_to_capture=(sample["source_qpc"] - removal["removal_qpc"]) * scale if removal else None,
            capture_to_marker8=(sample["ping_qpc"] - sample["source_qpc"]) * scale,
            marker8_to_base=sample["ping_to_base"],
            first_generated_to_base=(screens[-1] - screens[0]) * scale if verified_pair else None)
    return dict(kind="nvidia_pcl_software_probe", screen_basis="hardware_whole_refresh",
                rejected=dict(Counter(row["reason"] for row in result["rejected_probes"])),
                removal_unavailable=dict(gaps),
                segments_ms={name: reflex_timing._distribution(s["segments_ms"][name] for s in result["samples"]
                                                               if s["segments_ms"][name] is not None)
                             for name in names})


def sequence_summary(counts):
    ranges = []
    for sequence in sorted(counts):
        if ranges and sequence == ranges[-1][1] + 1:
            ranges[-1][1] = sequence
        else:
            ranges.append([sequence, sequence])
    return dict(events=sum(counts.values()), unique_frames=len(counts), sequence_ranges=ranges)


def scene_consumers(records):
    """Count committed reads and distinct base frames in each consumer's own sequence domain."""
    groups = defaultdict(lambda: defaultdict(Counter))
    rejected = 0
    for fields in records:
        try:
            output, device, view, generation, epoch, sequence = (
                fg_timing.etw_int(fields.get(key)) for key in
                ("Output", "OutputDevice", "OutputView", "OutputGeneration", "Epoch", "Sequence"))
        except ValueError:
            rejected += 1
            continue
        consumer, motion, depth = (fields.get(key) for key in ("Consumer", "Motion", "Depth"))
        if (not all(n == 0 or positive(n) for n in (output, device, view))
                or not all(positive(n) for n in (generation, epoch, sequence)) or not (consumer and motion and depth)):
            rejected += 1
            continue
        groups[output, device, view, generation, epoch, consumer][motion, depth][sequence] += 1

    readers = []
    for (output, device, view, generation, epoch, consumer), sources in sorted(groups.items()):
        pairs = []
        seen = set()
        for (motion, depth), counts in sorted(sources.items()):
            seen.update(counts)
            pairs.append(dict(motion=motion, depth=depth, **sequence_summary(counts)))
        readers.append(dict(output=output, device=device, view=view, generation=generation, epoch=epoch,
                            consumer=consumer, events=sum(p["events"] for p in pairs), unique_frames=len(seen),
                            sources=pairs))
    return dict(available=bool(readers), rejected=rejected, groups=readers)


def scene_layers(records):
    """Correlate optional clean pictures inside a single Carrier display epoch."""
    def number(fields, key):
        try:
            return fg_timing.etw_int(fields.get(key))
        except ValueError:
            return None

    def present(value):
        return bool(value) if value == 0 or positive(value) else None

    handoffs, selected = set(), set()
    guides = {}
    frames = defaultdict(lambda: defaultdict(Counter))
    flags = {"true": True, "false": False, "1": True, "0": False}
    names = ("nr_edited", "layer_color_changed", "scene_hudless", "scene_edited_hudless",
             "sr_hudless", "sr_edited_hudless")
    reasons, deliveries = Counter(), Counter()
    for task, fields in records:
        identity = number(fields, "Epoch"), number(fields, "Sequence")
        version = number(fields, "ColorVersion")
        if task == "SceneLayerStagedProbe":
            reasons[fields.get("Reason") or "unknown"] += 1
            image = number(fields, "Handoff")
            if image and None not in identity:
                handoffs.add((*identity, image))
        elif task == "StandaloneXeFGGuideSource":
            if version is None:
                continue
            images = tuple(number(fields, field) for field in
                           ("SceneHudless", "SceneEditedHudless", "SrHudless", "SrEditedHudless"))
            guide = (flags.get(str(fields.get("NrEdited")).lower()),
                     flags.get(str(fields.get("LayerColorChanged")).lower()), *map(present, images))
            edit = (*identity, version)
            if guides.setdefault(edit, guide) != guide:
                guides[edit] = None
            if (*identity, images[0]) in handoffs:
                selected.update((*edit, image) for image in images if image)
        else:
            fsr = task == "StandaloneFsrGenerate"
            source = number(fields, "SourceHudless" if fsr else "InputHudless")
            layer = number(fields, "Hudless" if fsr else "TaggedHudless")
            success = not fsr or number(fields, "SdkResult") == 0
            # A direct address or the same color edit links a particular
            # handoff. A converted SDK tag alone cannot establish its source.
            linked = bool(layer and source and ((*identity, source) in handoffs or
                          (*identity, version, source) in selected))
            key = ("fsr" if fsr else "xefg", number(fields, "BaseFormat"), number(fields, "HudlessFormat"),
                   number(fields, "ColorSpace" if fsr else "OutputColorSpace"), bool(layer), linked, success)
            deliveries[key] += 1
            epoch, sequence = identity
            if positive(epoch) and positive(sequence):
                guide = None if fsr else guides.get((*identity, version))
                frames[key][epoch, present(source), guide][sequence] += 1

    def delivery(key, events):
        backend, base, h, space, tagged, linked, ok = key
        groups = [dict(epoch=epoch, input_hudless=source, guide=dict(zip(names, guide)) if guide else None,
                       **sequence_summary(counts)) for (epoch, source, guide), counts in frames[key].items()]
        return dict(backend=backend, base_format=base, layer_format=h, color_space=space,
                    layer=tagged, linked=linked, sdk_success=ok, events=events, frames=groups)

    return dict(probes=sum(reasons.values()), reasons=dict(reasons), handoffs=len(handoffs),
                deliveries=[delivery(key, n) for key, n in deliveries.items()])


def analyze_reflex(session, rows, packets, events, pcl, *, hot_settings=()):
    """Require one successful DXGI call and its unambiguous NPM1 whole-refresh receipt."""
    if isinstance(packets, dict):
        # One ETL session covers the whole capture. Rebuilds can replace the
        # swapchain or reuse its address. Never join an SDK batch across one.
        segments = []
        for epoch, receipts in packets.items():
            frames = [frame for frame in rows if frame["display_epoch"] == epoch]
            segment = analyze_reflex(session, frames, receipts, events, pcl, hot_settings=hot_settings)
            segment.update(chain=receipts[0].chain, steady_state=False, start_qpc=frames[0]["submitted_qpc"],
                           end_qpc=frames[-1]["presented_qpc"])
            segments.append(segment)
        return dict(scope="visible_carrier_segments", steady_state=False, segments=segments,
                    counts=dict(linked=sum(s["counts"]["linked"] for s in segments)))
    first, last = rows[0]["submitted_qpc"], rows[-1]["presented_qpc"]
    identity = dict(source_pid=session["source_pid"], source_window=session["source_window"],
                    output_pid=session["processor_pid"], output_window=session["output_window"],
                    generation=session["generation"], display_epoch=rows[0]["display_epoch"])
    frames = {row["sequence"]: row for row in rows}
    pcl = [e for e in pcl if rows[0]["source_qpc"] <= e["qpc"] < last]
    if any(e["pid"] != identity["output_pid"] for e in pcl):
        raise ValueError("Unexpected PCL process")
    inputs, dxgi, source, missing = [], [], [], 0
    scene, layers = [], []
    for event in events:
        if event["name"] == "SceneConsumer" or event["name"] in LAYER_PROBES:
            if (event["pid"] == identity["output_pid"] and event["provider"] == fg_timing.VFG_PROVIDER
                    and first <= event["qpc"] < last):
                if event["name"] == "SceneConsumer":
                    scene.append(event["properties"])
                else:
                    layers.append((event["name"], event["properties"]))
            continue
        if not rows[0]["source_qpc"] <= event["qpc"] < last:
            continue
        if event["name"] in SOURCE_PROBES:
            if event["pid"] != identity["source_pid"] or event["provider"] != fg_timing.VFG_PROVIDER:
                raise ValueError("Unexpected source input event")
            source.append(event)
            continue
        if event["pid"] != identity["output_pid"]:
            raise ValueError("Unexpected output process")
        p = event["properties"]
        if event["name"] == "StreamlineCarrierPing":
            frame = frames.get(p.get("SourceSequence"))
            if (not frame or not p.get("Ticket") or p["Ticket"] != frame.get("input_ping")
                    or p.get("SourceQpc") != frame["source_qpc"] or p.get("DisplayEpoch") != frame["display_epoch"]):
                missing += 1
                event = dict(event, properties=dict(p, Ticket=0))
        if event["provider"] == "DXGI":
            dxgi.append(dict(pid=event["pid"], tid=event["tid"], qpc=event["qpc"], id=event["id"],
                             swapchain=p.get("pIDXGISwapChain"), result=p.get("Result"), flags=p.get("Flags")))
        inputs.append(event)
    # Keep gaps in cadence. A missing scan must not join two verified neighbors.
    native = {p.start: dict(tid=None, native=p.start, screen_basis="unknown") for p in packets}
    matched, deltas, roles = set(), [], {}
    for packet, display, begin, end, key in physical_calls(dxgi, pcl, packets, identity, first, last):
        matched.add(begin["qpc"])
        deltas.append(begin["qpc"] - packet.start)
        roles[display.stamp] = None if display.stamp in roles else display.role
        # A direct Carrier writer proves an ordinary base Present outside
        # Streamline. Keep its scan, but never close an SDK batch with it.
        pcl_role = display.role if display.direct_source is None else "U"
        native[packet.start].update(tid=begin["tid"], swapchain=packet.chain, pcl_phase=key,
                                    carrier_pcl_role=pcl_role,
                                    dxgi_start=begin["qpc"], dxgi_end=end["qpc"],
                                    screen_basis="sync_dpc", screen_corrected=display.stamp)
    result = reflex_timing.analyze(native.values(), inputs, pcl, [dict(name="capture", start=first, end=last)],
                                   session["frequency"], carrier=identity)
    # A slot may retire in the collector drain. Keep those events for the
    # record-time join without extending the input or display interval.
    result["frayxel"] = frayxel_trace.analyze(events, pid=identity["output_pid"], provider=fg_timing.VFG_PROVIDER,
                                              start=first, end=last, display_groups=result["groups"],
                                              hot_settings=hot_settings)
    result["scene_consumers"] = scene_consumers(scene)
    result["scene_layers"] = scene_layers(layers)
    result["software_probe"] = software_probe_timings(result, inputs, source, roles)
    # DXGI arguments, SDK policy and actual scans are independent observations.
    def policies(records, keys):
        counts = Counter(tuple(record.get(k) for k in keys) for record in records)
        return [dict(zip(keys, values), samples=n) for values, n in counts.items()]

    physical = packets[0].chain
    sdk, vfg, presents = [], [], []
    submissions = defaultdict(list)
    for event in inputs:
        p = event["properties"]
        if event["name"] == "StandaloneXeFGStreamline":
            if event["qpc"] >= first:
                submissions[tuple(p.get(k) for k in SL_RECEIPT)].append(p)
            if p.get("Result") == 0 and p.get("Confirmed"):
                sdk.append(p)
        elif (event["name"] == "StandaloneVfgDx12Present" and p.get("HResult") == 0
              and p.get("PhysicalSwapChain") == physical):
            vfg.append(p)
        elif (event["provider"] == "DXGI" and event["id"] == 42 and event["qpc"] in matched
              and p.get("pIDXGISwapChain") == physical):
            presents.append(p)
    # Only these diagnostics share the SceneConsumer window. The existing
    # SDK policy and marker correlation keep the earlier input boundary.
    states = []
    total = confirmed = guided = 0
    for key, calls in submissions.items():
        state = dict(zip(SL_RECEIPT, key), samples=len(calls))
        total += len(calls)
        if state["Result"] == 0 and state["Confirmed"] == 1:
            confirmed += len(calls)
        else:
            state["unconfirmed"] = [{k: p.get(k) for k in ("Epoch", "Sequence", "Token")} for p in calls]
        if state["Tagged"] == 1 and state["ColorOnly"] == 0:
            guides = []
            for p in calls:
                values = {k: p.get(k) for k in SL_GUIDES}
                if values["GuideClipToPrevious"] != 1:
                    values["GuideClip8Q"] = None
                if any(v is not None for v in values.values()):
                    guides.append(values)
            if guides:
                state["guides"] = policies(guides, SL_GUIDES)
                guided += len(guides)
        states.append(state)
    result["streamline_receipts"] = dict(available=bool(total), events=total, confirmed=confirmed,
                                         guide_samples=guided, states=states)
    waits = [p["OutputLimitWaitCount"] for p in vfg if p.get("OutputLimitWaitCount") is not None]
    # Diagnostic stages only. None of them can substitute for a PCL echo or
    # prove that the source thread removed the forwarded window message.
    receivers = {e["properties"]["IdThread"] for e in pcl
                 if e["name"] == "PCLStatsInput" and e["properties"].get("IdThread")}
    relay = [e for e in inputs if e["tid"] in receivers]
    result["probe_route"] = dict(
        receiver_threads=sorted(receivers),
        source_observer=policies((e["properties"] for e in source if e["name"] == "BridgeInputStatus"),
                                 ("Owner", "Error", "SourceThread")),
        source_relay_events=sum(e["name"] == "BridgeInputRelay" for e in source),
        inbox=policies((e["properties"] for e in relay if e["name"] == "StreamlinePingInbox"),
                       ("ThreadMessage", "Message", "ExpectedMessage")),
        route=policies((e["properties"] for e in relay if e["name"] == "StreamlineCarrierRoute"), ("Foreground",)),
        post=policies((e["properties"] for e in relay if e["name"] == "StreamlineCarrierPost"
                       and e["properties"].get("SourcePid") == identity["source_pid"]
                       and e["properties"].get("SourceWindow") == identity["source_window"]), ("Posted", "Error")))
    result["policy"] = dict(dxgi=policies(presents, ("SyncInterval", "Flags")),
                            streamline=policies(sdk, SL_POLICY), nvidia_vfg=policies(vfg, VFG_POLICY),
                            vfg_wait_count_range=[min(waits), max(waits)] if waits else None)
    result.update(identity=identity, receipt_mismatches=missing, hardware_dxgi=len(matched),
                  dxgi_join=dict(exact_qpc=deltas.count(0), phase_cross_session=len(deltas) - deltas.count(0),
                                 unmatched=len(packets) - len(deltas),
                                 etl_minus_npm1_ticks=[min(deltas), max(deltas)] if deltas else None),
                  events=dict(Counter(e["name"] for e in inputs if e["provider"] != "DXGI")))
    return result


def export_reflex(work, receipt, session, rows, packets, *, hot_settings=(), phase=None):
    etl = work / "vfg-display.etl"
    if (not receipt.get("stopped") or receipt.get("etl_sha256") != runner.sha(etl)
            or receipt["pid"] != session["processor_pid"] or receipt["hwnd"] != session["output_window"]
            or receipt["qpc_frequency"] != session["frequency"]):
        raise ValueError("ETL capture does not match the verified output")
    xml = work / "trace.xml"
    scratch = register_private_scratch(work, "scratch")
    tool = Path(os.environ["SystemRoot"]) / "System32/tracerpt.exe"
    command = [str(tool), str(etl), "-o", str(xml), "-of", "XML", "-rts", "-lr", "-y"]
    code = fg_timing.run_vfg_export(command, xml, work / "export.log", scratch=scratch,
                                    size_limit=fg_timing.TRACERPT_XML_LIMIT)
    if code:
        raise subprocess.CalledProcessError(code, command)
    events, pcl = decode(xml, receipt, session["processor_pid"], source_pid=session["source_pid"], phase_sample=bool(phase))
    if phase:
        margin = session["frequency"] // 4
        window = [e for e in events if e["pid"] == session["processor_pid"]
                  and e["name"] in ("SceneConsumer", "StandaloneXeFGStreamline")
                  and phase["start"] - margin <= e["qpc"] <= phase["end"] + margin]
        write_json(work.parent / "phase_events.json", dict(capture_id=phase["capture_id"],
                   etl_sha256=receipt["etl_sha256"], events=window))
    return analyze_reflex(session, rows, packets, events, pcl, hot_settings=hot_settings)


def sample_camera(directory, feed, source, output, child, end, settings):
    from phase_capture import record_batch

    stop = time.monotonic() + (end - clock()) / feed.hz - .25

    def check():
        if child.poll() is not None or time.monotonic() >= stop:
            raise TimeoutError("Phase sample outside the monitored fixture")
        feed.poll()
        check_windows(source, output, feed)

    # Aim at the same edge sweep. Only the source CSV stamp and actual QPC joins identify a sample.
    while True:
        check()
        last = max(feed.frames, key=lambda r: r["source_qpc"])
        remaining = (last["source_qpc"] - clock()) / feed.hz + (801 - last["sequence"]) / 60
        if remaining <= 0:
            break
        time.sleep(min(.05, remaining))
    if remaining < -.075 or stop - time.monotonic() < 2:
        raise TimeoutError("Camera sweep not inside the sample interval")
    client = Client(output["pid"], str(output["created"]), timeout=2)
    return record_batch(client, output, directory, directory, "carrier_phases", settings,
                        12, {"x": 384, "y": 222}, [], stop, check, time.sleep)


def collect(args, directory, report):
    hz = clock("QueryPerformanceFrequency")
    deadline = time.monotonic() + args.timeout
    expected = getattr(args, "binding", None)
    feed = Feed(args.jsonl, args.source_pid, args.generation, clock(), hz,
                stable_seconds=expected.get("stable_seconds", 0) if expected else 0)
    protected = getattr(args, "protected_hot", None)
    if protected:
        report["output_rebinds"] = []
    if report.get("observe_rebind") or protected:
        feed.observation = report
    if expected:
        feed.offset = expected["offset"]
    with ExitStack() as lifetime:
        source = owner(lifetime, args.source_pid, created=args.source_created)
        output = bind(lifetime, source, feed, args.carrier, args.warmup_frames, deadline)
        if expected:
            check_binding(expected, source, output, feed.session)
        if feed.stable_seconds:
            report["warmup"] = dict(required_seconds=feed.stable_seconds, required_frames=args.warmup_frames,
                                    visible_ticks=feed.visible_span(), sequences=len({f["sequence"] for f in feed.frames}),
                                    display_epoch=feed.epoch)
        report.update(source=source, output=output, session=feed.session, display_epoch=feed.epoch,
                      diagnostics=str(args.jsonl), dev_before=status(output, args.dev))
        phase = getattr(args, "phase_sample", False)
        if phase and (not args.reflex or args.dev != "required" or expected or protected or args.hot_settings):
            raise ValueError("A phase sample requires the fixed DEV camera fixture and Reflex")
        if report.get("hot_settings") or phase:
            check_hot_fixture(args, directory, report)
        if phase:
            request = read(directory.parent / "request.json")
            settings = request["configuration"]
            required = dict(NRIndependentFGBackend=3, NRDLSSMFGModel=1, NRDLSSMFGMultiplier=2,
                            NRIndependentFG=1, NRMotionEstimator=1)
            stages = settings.get("NeuralUplift"), settings.get("NRUnifiedDLSSSR")
            state = report["dev_before"]
            if ("--camera-phase" not in request["arguments"]
                    or stages not in ((1, 1), (0, 0)) or settings.get("NRVideoSRMode", 0) != 0
                    or any(settings.get(k) != v for k, v in required.items())
                    or state["scene_feed"]["requested"]["NRSceneFeed"] != settings["NRSceneFeed"]
                    or state["fg"]["streamline"]["installed_model"] != 1):
                raise ValueError("Expected the fixed 2x XeSS-FG camera fixture")
            report.update(sample_kind="camera_phases", steady_state=False)
        work = directory / "work"
        write_json(directory / "owner.json", dict(source=source, output=output, session=feed.session))
        with ExitStack() as recording:
            telemetry = bridge_telemetry.Sampler(source, output, feed.session, feed.epoch, clock, desktop.process_metrics)
            recording.callback(telemetry.close)
            telemetry.prepare()
            monitor, digest = select_monitor(args.presentmon, report.get("observe_rebind", False))
            companion = None
            if digest:
                path = work / f"source-{source['pid']}.npm1"
                retain(work, [path])
                companion = report["source_presentmon"] = dict(pid=source["pid"], hwnd=source["hwnd"],
                    created=source["created"], path=str(path), monitor_sha256=digest, steady_state=False, available=False)
            child = recording.enter_context(collector(monitor, output, hz, directory, deadline, args.reflex, source=companion))
            if args.reflex:
                register_disposable(work, [work / "vfg-display.etl", work / "trace.xml"])
                receipt = recording.enter_context(vfg_capture.trace(
                    work, output, 128, providers_text=PROVIDERS, diagnose_scan=True))
            feed.poll()
            check_windows(source, output)
            if feed.observation is not None:
                while not feed.warmup_ready(args.warmup_frames):
                    if time.monotonic() >= deadline or child.poll() is not None:
                        raise RuntimeError("No visible source after initial output resizing")
                    time.sleep(.03)
                    feed.poll()
                    check_windows(source, output)
                report["display_epoch"] = feed.epoch
            start = clock()
            end = start + int(args.seconds * hz)
            feed.observation_end = end
            telemetry.begin(start, end)
            report["start_qpc"] = start
            hot = (HotSchedule(report, feed, child, end, protected=protected)
                   if report.get("hot_settings") else None)
            wake = hot.events[0]["target_qpc"] if hot else end
            write_json(directory / "ready.json", report)
            if phase:
                report["phase_sample"] = sample_camera(directory, feed, source, output, child, end, settings)
            while True:
                remaining = (wake - clock()) / hz
                if remaining > 0:
                    time.sleep(min(.1, remaining))
                if child.poll() is not None:
                    raise RuntimeError("PresentMon terminated during capture")
                feed.poll()
                check_windows(source, output, feed)
                if hot:
                    now = clock()
                    wake = hot.step(now)
                    if now < end:
                        continue
                    if hot.index != len(hot.events):
                        raise TimeoutError("Hot setting observation incomplete at capture end")
                    break
                if remaining <= 0:
                    break
            report["end_qpc"] = end
            telemetry.close()
            # The GPU-completed JSONL feed can trail Present. Wait for a
            # post-window receipt without extending the requested interval.
            flush = time.monotonic() + 1
            while not any(f["presented_qpc"] >= end and f["display_epoch"] == feed.epoch for f in feed.frames[-16:]):
                if time.monotonic() >= flush:
                    raise TimeoutError("No final bridge progress after capture")
                time.sleep(.03)
                feed.poll()
            check_windows(source, output, feed)
            rows = feed.select(start, end)
            report.update(source_frames=len(rows), first_sequence=rows[0]["sequence"], last_sequence=rows[-1]["sequence"])
            wait_output_tail(directory / "presentmon.npm1", feed.session["output_window"],
                             rows[0]["submitted_qpc"], rows[-1]["presented_qpc"], child, flush)
            if companion:
                drain_source_tail(report, child, feed)
        report["dev_after"] = status(output, args.dev)
        report["telemetry"] = telemetry.result()
        check_windows(source, output)
        feed.poll()
    if feed.observation is not None and (not protected or report["output_rebinds"]):
        report.update(observe_rebind=True, final_display_epoch=feed.epoch, rebind_observed=bool(report["output_rebinds"]))
        if report["telemetry"]:
            report["telemetry"]["identity"].update(display_epoch=None, steady_state=False)
        packets = output_segments(directory / "presentmon.npm1", report, rows)
        if protected and not report["presentmon"]["available"]:
            raise RuntimeError("Missing physical display evidence for a protected visible epoch")
    else:
        packets, report["presentmon"] = output_packets(directory / "presentmon.npm1", feed.session,
                                                       rows[0]["submitted_qpc"], rows[-1]["presented_qpc"])
        if hot:
            report["hot_intervals"] = hot_intervals(report, rows, packets)
            report["presentmon"].update(steady_state=False, displayed_content_per_base=None)
    if args.reflex:
        analysis = export_reflex(work, receipt, feed.session, rows, packets, hot_settings=report.get("hot_settings", ()),
                                 phase=report.get("phase_sample"))
        write_json(directory / "reflex.json", analysis)
        if "segments" in analysis:
            report["reflex"] = dict(scope=analysis["scope"], steady_state=False, counts=analysis["counts"],
                                    segments=[{k: part[k] for k in ("identity", "chain", "start_qpc", "end_qpc",
                                                                    "counts", "receipt_mismatches", "hardware_dxgi",
                                                                    "scene_consumers", "scene_layers")}
                                              for part in analysis["segments"]])
        else:
            report["reflex"] = {key: analysis[key] for key in ("counts", "events", "rejected", "hardware_dxgi", "dxgi_join",
                                                              "receipt_mismatches", "periods", "policy", "probe_route",
                                                              "software_probe", "frayxel", "scene_consumers", "scene_layers")}
        observed = analysis["counts"]["linked"] > 0
        report["reflex"].update(available=observed, status="observed_samples" if observed else "insufficient_evidence")


def capture(args):
    if (not 0 < args.seconds <= 900 or not 0 < args.timeout <= 900 or not 1 <= args.warmup_frames <= 60000
            or not 0 < args.source_pid < 2**32 or not positive(args.source_created)
            or args.generation is not None and not positive(args.generation)):
        raise ValueError("Invalid PID, creation time, generation or capture bounds")
    events = hot_schedule(getattr(args, "hot_settings", ()), args.seconds)
    observe_rebind = getattr(args, "observe_rebind", False)
    if observe_rebind and (not events or args.reflex):
        raise ValueError("ObserveRebind requires hot settings and a separate Reflex run")
    if events and args.dev != "required":
        raise ValueError("Hot settings require a DEV capture")
    if not args.carrier.is_absolute() or args.carrier.name.lower() != "nexus-carrier.exe":
        raise ValueError("Use the full nexus-carrier.exe path")
    args.carrier = args.carrier.resolve(strict=True)
    args.jsonl = (args.jsonl or args.carrier.with_name("NR-Nexus-Bridge.jsonl")).absolute()
    args.presentmon = (args.presentmon or args.carrier.parent / MONITOR).resolve(strict=True)
    if args.presentmon.name.lower() != "nexus-presentmon.exe":
        raise ValueError("Expected nexus-presentmon.exe")
    directory = Path(os.path.abspath(args.output))
    if not directory.is_relative_to(runner.ROOT / "tmp") or directory.exists():
        raise ValueError("Choose a new capture directory under repository tmp/")
    runner.local_output_root(directory.parent)
    directory.mkdir()
    work = directory / "work"  # A private parent keeps lifecycle maintenance inside this capture.
    initialize(work)
    report = dict(schema="nr-nexus-carrier-capture/1", ok=False)
    if events:
        report.update(hot_settings=events, sample_kind="hot_transitions", steady_state=False)
    if observe_rebind:
        report.update(observe_rebind=True, output_rebinds=[])
    try:
        collect(args, directory, report)
        report["ok"] = True
    except BaseException as error:
        report["error"] = f"{type(error).__name__}: {error}"
        raise
    finally:
        try:
            write_json(directory / "capture.json", report)
        finally:
            finish(work, "Passed" if report["ok"] else "Failed")
    return report


def runner_binding(run, owned):
    """Use the child accepted at the capture boundary, never a new sibling."""
    target = read(run / "target.json")
    if read(run / "source-manifest.json").get("target_sha256") != runner.sha(run / "target.json"):
        raise RuntimeError("Runner target changed")
    policy = target["carrier"]
    ready = read(run / "capture-ready.json")
    mapped = read(run / "carrier-process.json")
    source, child = ready["identity"], ready["carrier"]
    keys = ("pid", "created", "path", "hwnd")
    if (ready.get("automatic_foreground") is not True or ready["pid"] != source["pid"]
            or any(source[k] != owned[k] or source[k] != mapped["source"][k] for k in keys)
            or child != mapped["carrier"] or child["source_pid"] != source["pid"]
            or child["source_hwnd"] != source["hwnd"] or child["pid"] == source["pid"]
            or not all(positive(child[k]) for k in ("pid", "created", "generation"))
            or child["created"] < source["created"] or child["api"] != policy["api"]
            or child["path"] != policy["executable"] or Path(source["path"]) != Path(target["executable"])
            or mapped["carrier_modules"].get(child["path"]) != policy["hashes"][child["path"]]):
        raise RuntimeError("Capture-ready child did not match the protected Carrier launch")
    # Portal 2's 4K D3D9 loader can stay visible for almost four seconds
    # before sign-on hides stale output. Require one continuous visible
    # interval past that startup phase before locking the sample.
    laser = target.get("game") in ("portal2", "portal2-vulkan") and target.get("steam_scene") == "laser-intro"
    return dict(source=source, child=child, api=SOURCE_API[child["api"]], bits=policy["source_bits"],
                prefix=policy["trace_prefix"], candidate=target.get("candidate_dir"), stable_seconds=6 if laser else 0)


def check_binding(binding, source, output, session):
    game, child = binding["source"], binding["child"]
    if (any(game[k] != source[k] for k in ("pid", "created", "hwnd", "path"))
            or any(child[k] != output[k] for k in ("pid", "created", "path"))
            or session["source_pid"] != game["pid"] or session["source_window"] != game["hwnd"]
            or session["processor_pid"] != child["pid"] or session["output_window"] != output["hwnd"]
            or session["generation"] != child["generation"] or session["api"] != binding["api"]
            or session["source_bits"] != binding["bits"]):
        raise RuntimeError("Bridge diagnostics or live process differ from the capture-ready identity")


def ensure_collectors_stopped(directory, binding):
    """Verify only the sidecar and trace paired with this capture."""
    work = directory / "work"
    controller = directory / "collector.json"
    trace = work / "vfg-trace-intent.json"
    if controller.exists() or trace.exists():
        recorded = read(directory / "owner.json")
        check_binding(binding, **recorded)
        output = recorded["output"]
        if trace.exists():
            vfg_capture.ensure_trace_stopped(work, output)
        if controller.exists():
            helper = read(controller)
            token = uuid.UUID(helper["session_id"])
            if (helper["pid"] != output["pid"] or not positive(helper["child"]) or not token.int
                    or Path(helper["executable"]) != Path(output["path"]).parent / MONITOR):
                raise RuntimeError("Unexpected Carrier collector identity")
            closed = directory / "collector-closed.json"
            if closed.exists():
                if read(closed) != dict(child=helper["child"], session_id=str(token)):
                    raise RuntimeError("Mismatched collector shutdown receipt")
            else:
                # A killed script closes the sidecar's private stdin. Wait
                # for the original process without terminating by PID.
                child = dict(pid=helper["child"], created=helper["child_created"], path=helper["executable"])
                if not positive(child["created"]) or not desktop.wait_exit(child, 8):
                    raise RuntimeError("PresentMon collector exit unconfirmed")
                retire_logger(output["pid"], child["pid"], token)
                write_json(closed, dict(child=child["pid"], session_id=str(token)))


def ensure_runner_stopped(run, owned):
    """Called by runner.confirm_capture_shutdown only after the script exits."""
    directory = run / "carrier-capture"
    work = directory / "work"
    ensure_collectors_stopped(directory, runner_binding(run, owned))
    marker = work / "artifact-lifecycle.json"
    if marker.is_file():
        state = read(marker)
        if state["status"] == "Running":
            script = read(run / "automatic-capture-process.json")
            if script["pid"] != state["ownerPid"] or Path(script["script"]) != Path(__file__).resolve():
                raise RuntimeError("Unexpected interrupted capture work owner")
            recover_orphaned_work(work, state["runId"], state["ownerPid"])


class ProtectedHot:
    """Only bridge_deploy.ps1 can supply the protected game's fixed ten-second plan."""
    variable = "NR_NEXUS_BRIDGE_HOT_SHA256"

    def __init__(self, run, binding):
        from carrier_guard import BRIDGE, BRIDGE32

        self.run, root = run, run.parent.parent
        self.exe = root / "NR-Nexus-Carrier/nexus-carrier.exe"
        self.digest = os.environ.get(self.variable, "").lower()
        if (run.parent.name != "game-test" or runner.ROOT / "tmp" not in root.parents
                or not re.fullmatch("[0-9a-f]{64}", self.digest)
                or Path(binding["child"]["path"]) != self.exe or binding["prefix"] != {"exists": False}):
            raise ValueError("Expected an authorized, new temporary Carrier deployment")

        # The plan and launch receipts are immutable. Keep their hashes for checks
        # at the write boundary, without rehashing large modules during the sample.
        self.sealed = {}

        def receipt(path):
            raw = runner.independent_fixture_file(path).read_bytes()
            self.sealed[path] = hashlib.sha256(raw).hexdigest()
            return json.loads(raw.decode("utf-8-sig"), object_pairs_hook=runner._unique_json_object)

        plan_path = root / "bridge-hot-settings.json"
        plan = receipt(plan_path)
        if (self.sealed[plan_path] != self.digest or not isinstance(plan, dict)
                or plan.keys() != {"schema", "seconds", "hot_settings"} or plan["schema"] != "nr-nexus-bridge-hot/1"
                or type(plan["seconds"]) is not int or plan["seconds"] != 10
                or not isinstance(plan["hot_settings"], list) or not plan["hot_settings"]
                or not all(isinstance(item, str) for item in plan["hot_settings"])):
            raise ValueError("Mismatched protected hot settings plan")
        self.entries = tuple(plan["hot_settings"])
        hot_schedule(self.entries, 10)
        owner = receipt(root / "artifact-lifecycle.json")
        trial = receipt(run / "artifact-lifecycle.json")
        auto = receipt(run / "automatic-capture-process.json")
        target = receipt(run / "target.json")
        manifest = receipt(run / "source-manifest.json")
        ready = receipt(run / "capture-ready.json")
        mapped = receipt(run / "carrier-process.json")
        owned = receipt(run / "owned-process.json")
        inputs = receipt(root / "bridge-inputs.json")
        journal = receipt(root / "bridge-deployment.json")
        if (any(marker["schema"] != runner.output_lifecycle.SCHEMA or marker["status"] != "Running"
                or not marker["runId"] or not positive(marker["ownerPid"]) for marker in (owner, trial))
                or Path(owner["entry"]) != runner.ROOT / "tools/game-test/bridge_deploy.ps1"
                or Path(owner["fixtureExecutable"]) != self.exe.relative_to(root)
                or trial.get("artifactKind") != runner.output_lifecycle.GAME_CAPTURE_KIND
                or not runner.acceptance_owner_is_parent(trial["ownerPid"])
                or auto["pid"] != (os.getpid() if trial["ownerPid"] == os.getppid() else os.getppid())
                or Path(auto["script"]) != Path(__file__).resolve() or auto["sha256"] != target["capture_script_sha256"]
                or manifest["target_sha256"] != self.sealed[run / "target.json"]):
            raise RuntimeError("Unverified protected hot capture owner or script")
        self.owners = {}
        for marker in (owner, trial):
            pid = marker["ownerPid"]
            live = desktop.process_metrics(pid)
            if not live or not positive(live["created"]):
                raise RuntimeError("Protected hot capture owner is not running")
            self.owners[pid] = live["created"]

        policy = target["carrier"]
        candidate = runner.ROOT / "build/dev-control/Release"
        if (inputs["runId"] != owner["runId"] or journal["runId"] != owner["runId"]
                or journal["schema"] != "nr-nexus-bridge-deploy/1" or journal["phase"] != "deployed"
                or journal["executable"] != target["executable"] or journal["exeSha256"] != mapped["game_sha256"]
                or policy["game_sha256"] != mapped["game_sha256"] or Path(target["bridge_root"]) != root
                or any(record["game"] != target["game"] or record["control"] != "bridge" for record in (journal, inputs))
                or inputs["devControl"] is not True or "installedLayout" in inputs or "rhi_service_plan" in target
                or inputs["sourceBits"] != binding["bits"] or binding["bits"] not in (32, 64)
                or Path(inputs["candidate"]) != candidate or Path(binding["candidate"]) != candidate
                or runner_binding(run, owned) != {k: v for k, v in binding.items() if k != "offset"}
                or any(ready["foreground"][k] != binding["source"][k] for k in ("pid", "created", "hwnd"))):
            raise RuntimeError("Unverified protected DEV game deployment")
        frontend = root / (BRIDGE32 if binding["bits"] == 32 else BRIDGE)
        addon = self.exe.with_name("renodx-dlss5.addon64")
        if Path(policy["frontend"]) != frontend or policy["addon"] != addon.name:
            raise RuntimeError("Unexpected protected DEV module path")
        # The deployment tool stages read-only candidate files as hard links.
        for image, original in ((frontend, candidate / "bridge" / frontend.name),
                                (self.exe, candidate / "bridge" / self.exe.name), (addon, candidate / addon.name)):
            modules = mapped["source_modules" if image == frontend else "carrier_modules"]
            digest = inputs["sha256"][image.relative_to(root).as_posix()].lower()
            if (not _plain_path(image, file=True).samefile(_plain_path(original, file=True))
                    or runner.sha(image) != digest or policy["hashes"].get(str(image)) != digest
                    or modules.get(str(image)) != digest):
                raise RuntimeError("Protected DEV module differs from local candidate or loaded image")

    def require_current(self):
        from carrier_guard import read_ini

        if (os.environ.get(self.variable, "").lower() != self.digest
                or any((desktop.process_metrics(pid) or {}).get("created") != birth for pid, birth in self.owners.items())
                or any(runner.sha(runner.independent_fixture_file(path)) != digest for path, digest in self.sealed.items())):
            raise RuntimeError("Protected hot capture authorization changed")
        directory = self.exe.parent
        runner.independent_fixture_file(directory / "ReShade.ini")
        ini = read_ini(directory)
        for section, key in (("INSTALL", "BasePath"), ("ADDON", "AddonPath")):
            if _plain_path(directory / (ini.get(section, key, fallback="") or "")) != directory:
                raise RuntimeError("Protected Carrier configuration redirects outside the fixture")


def capture_runner(run):
    run, source, _, remaining = context(run, __file__, static_budget=False)
    if remaining < CARRIER_CAPTURE_MIN_REMAINING:
        raise TimeoutError("Insufficient runner hold for ten seconds plus startup and cleanup")
    binding = runner_binding(run, source)
    protected = None
    if ProtectedHot.variable in os.environ or (run.parent.name == "game-test"
                                               and os.path.lexists(run.parent.parent / "bridge-hot-settings.json")):
        protected = ProtectedHot(run, binding)
    child = binding["child"]
    exe = Path(child["path"])
    jsonl = exe.with_name("NR-Nexus-Bridge.jsonl")
    prefix = binding["prefix"]
    if prefix.get("exists") is False:
        binding["offset"] = 0
    elif (prefix.get("exists") is True and prefix.get("sha256")
          and runner.script_log_prefix_sha256(jsonl, prefix["size"]) == prefix["sha256"]):
        binding["offset"] = prefix["size"]
    else:
        raise RuntimeError("Unverified pre-launch bridge diagnostics prefix")
    monitor = exe.parent / MONITOR
    if binding["candidate"] and runner.sha(monitor) != runner.sha(Path(binding["candidate"]) / MONITOR):
        raise RuntimeError("Staged PresentMon differs from the selected candidate")
    args = argparse.Namespace(source_pid=source["pid"], source_created=source["created"], carrier=exe,
                              jsonl=jsonl, presentmon=monitor, output=run / "carrier-capture",
                              generation=child["generation"], binding=binding, seconds=10, warmup_frames=30,
                              timeout=min(20, remaining - 22), dev="required", reflex=True)
    if protected:
        args.protected_hot, args.hot_settings = protected, protected.entries
    result = capture(args)
    # Completion releases the protected hold. Keep it separate from the
    # evidence for any particular feature, especially software ping latency.
    context(run, __file__, static_budget=False)
    if runner_binding(run, source) != {k: v for k, v in binding.items() if k != "offset"}:
        raise RuntimeError("Protected capture identity changed")
    check_binding(binding, result["source"], result["output"], result["session"])
    if protected:
        protected.require_current()
        events = result.get("hot_settings", ())
        if (result.get("hot_settings_sha256") != protected.digest or len(events) != len(protected.entries)
                or not all(event.get("readback_qpc") for event in events)):
            raise RuntimeError("Incomplete protected hot capture")
    check_windows(result["source"], result["output"])
    if not result["ok"] or result["end_qpc"] - result["start_qpc"] != 10 * result["session"]["frequency"]:
        raise RuntimeError("Incomplete ten-second Carrier capture")
    evidence = result["reflex"]
    print(f'Carrier capture complete. Reflex {evidence["status"]}, linked={evidence["counts"]["linked"]}', flush=True)
    write_json(run / "capture-complete.json", dict(pid=source["pid"], completed=True,
               carrier_pid=child["pid"], generation=child["generation"], reflex_status=evidence["status"],
               reflex_linked=evidence["counts"]["linked"]))


def main():
    if sys.argv[1:2] == ["--validate-hot-settings"]:
        parser = argparse.ArgumentParser(allow_abbrev=False)
        parser.add_argument("--seconds", required=True, type=int)
        parser.add_argument("--hot-setting", required=True, action="append")
        options = parser.parse_args(sys.argv[2:])
        try:
            hot_schedule(options.hot_setting, options.seconds)
        except ValueError as error:
            parser.error(str(error))
        return
    if sys.argv[1:2] == ["--profiles"]:
        command = argparse.ArgumentParser(description="Read NVAPI DRS only. No process launch or driver changes.")
        command.add_argument("--profiles", nargs=2, required=True, metavar=("GAME_EXE", "CARRIER_EXE"))
        try:
            print(json.dumps(profiles(*command.parse_args().profiles), indent=2))
        except (OSError, ValueError) as error:
            command.error(str(error))
        return
    if len(sys.argv) == 2 and not sys.argv[1].startswith("-"):
        capture_runner(Path(sys.argv[1]))
        return
    parser = argparse.ArgumentParser(description=__doc__, epilog="Read NVAPI DRS without capture: --profiles GAME_EXE CARRIER_EXE")
    parser.add_argument("--source-pid", required=True, type=int)
    parser.add_argument("--source-created", required=True, type=int, help="Raw decimal FILETIME")
    parser.add_argument("--carrier", required=True, type=Path)
    parser.add_argument("--jsonl", type=Path, help="Defaults to NR-Nexus-Bridge.jsonl beside Carrier")
    parser.add_argument("--presentmon", type=Path)
    parser.add_argument("--output", required=True, type=Path, help="New directory under this repository's tmp/")
    parser.add_argument("--generation", type=int)
    parser.add_argument("--seconds", type=float, default=10)
    parser.add_argument("--timeout", type=float, default=30, help="Startup deadline, in seconds")
    parser.add_argument("--warmup-frames", type=int, default=30)
    parser.add_argument("--dev", choices=("optional", "required", "off"), default="optional")
    parser.add_argument("--hot-setting", action="append", dest="hot_settings", default=[],
                        help="Active DEV pipeline only. Repeat seconds:setting=value in increasing order.")
    parser.add_argument("--phase-sample", action="store_true", help="Read 12 phase groups from the fixed DX11 camera fixture")
    parser.add_argument("--observe-rebind", action="store_true", help="Separate confirmed Carrier output epochs")
    parser.add_argument("--reflex", action="store_true", help="Enable PCL and a separate Reflex ETW trace")
    args = parser.parse_args()
    try:
        result = capture(args)
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError, ET.ParseError) as error:
        parser.error(str(error))
    print(json.dumps(dict(receipt=str(args.output / "capture.json"), presentmon=result["presentmon"],
                          reflex=result.get("reflex", {}).get("counts"))))


if __name__ == "__main__":
    main()
