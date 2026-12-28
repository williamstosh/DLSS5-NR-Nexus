"""Read-only PresentMon and optional DEV observations for direct.ps1."""

from collections import Counter
from contextlib import ExitStack
import csv
import hashlib
from itertools import groupby
import json
import os
from pathlib import Path
import re
import sys
import time

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/game-test"))
import carrier_capture as trace
from receipt_json import write_json


def read(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def inputs(directory, pid, created):
    if directory.parent != ROOT / "tmp/cross-api/pipeline" or directory.resolve(strict=True) != directory:
        raise ValueError("Expected a pipeline fixture directory")
    plan = read(directory / "request.json")
    receipt = read(directory / "foreground.json")
    lifetime = read(directory / "artifact-lifecycle.json")
    if (plan["route"] != "direct" or plan["architecture"] != "x64" or plan["stage_only"]
            or not 1 <= plan["capture_seconds"] <= 90 or not 1 <= plan["warmup_frames"] <= 60000
            or lifetime["status"] != "Running" or lifetime["fixtureExecutable"] != "source_app.exe"
            or (receipt["pid"], receipt["created"]) != (pid, created) or not receipt["hwnd"]):
        raise ValueError("Missing a matching active direct fixture and foreground")
    if "vfg_trace" in plan and (plan["vfg_trace"] is not True or plan["dev"] is not True):
        raise ValueError("VFG tracing requires a DEV capture")
    files = read(directory / "inputs.json")
    images = [Path("source_app.exe"), trace.MONITOR]
    if primary := plan.get("source_primary"):
        if not plan["dev"] or primary["monitor"] != "observer/nexus-presentmon.exe":
            raise ValueError("Unexpected direct source monitor")
        images.append(Path(primary["monitor"]))
    for image in images:
        path = directory / image
        expected = [entry["sha256"] for entry in files if entry["path"] == image.as_posix()]
        if (path.resolve(strict=True) != path or expected != [hashlib.sha256(path.read_bytes()).hexdigest().upper()]
                or (primary and image == images[-1] and expected != [primary["sha256"]])):
            raise ValueError("Unexpected source or monitor executable")
    return plan, receipt["hwnd"]


def option(plan, name, default=None):
    args = plan["arguments"]
    return args[args.index(name) + 1] if name in args else default


def mapped_images(directory, plan, target):
    # The system DXGI implementation and the local proxy can share a
    # basename. The proxy must match by its entire staged path.
    loaded = [Path(name) for name in trace.desktop.modules(target)]
    host = "layer/ReShade64.dll" if option(plan, "--api") == "vk" else "dxgi.dll"
    addon = "renodx-dlss5.addon64"
    required = {host: plan["hosts"]["x64"]["dllSha256"], addon: None}
    wsi = plan.get("vulkan_wsi")
    if wsi:
        relative = f"{wsi['directory']}/{wsi['dll']}"
        required[relative] = wsi["files"][relative]
    for path in loaded:
        name = path.name.lower()
        if (name in ("renodx-dlss5-bridge.addon64", "nexus-carrier.exe")
                or (name in (addon, "reshade64.dll", "nexus-vulkan-wsi64.dll")
                    and path not in (directory / key for key in required))):
            raise ValueError(f"Conflicting direct image: {name}")
    files = read(directory / "inputs.json")
    hashes = {}
    for relative, pinned in required.items():
        path = directory / relative
        if loaded.count(path) != 1 or path.resolve(strict=True) != path:
            raise ValueError(f"Missing direct image: {relative}")
        digest = hashlib.sha256(path.read_bytes()).hexdigest().upper()
        if ((pinned and pinned != digest)
                or [item["sha256"] for item in files if item["path"] == relative] != [digest]):
            raise ValueError(f"Wrong direct image: {relative}")
        hashes[relative] = digest
    return hashes


def wait_displays(path, child, target, count, deadline, interval=None):
    # Count displayed Presents for this HWND. These may include generated
    # frames and cannot be used to infer the game's base rate.
    seen, chains = set(), set()
    unbound = 0
    with path.open("rb") as stream:
        while time.monotonic() < deadline:
            if child.poll() is not None:
                raise RuntimeError("PresentMon stopped while waiting for direct receipts")
            trace.check_windows(target, target)
            for _ in range(256):
                position = stream.tell()
                line = stream.readline()
                if not line.endswith(b"\n"):
                    stream.seek(position)
                    break
                fields = line.split()
                if (len(fields) not in (8, 11) or fields[:2] != [b"NPM1", b"P"] or fields[4] != b"S"
                        or int(fields[5]) <= 0 or not int(fields[2])):
                    continue
                if int(fields[6]) != target["hwnd"]:
                    unbound += 1
                    continue
                chain, start = int(fields[2]), int(fields[3])
                if interval:
                    if interval[0] <= start < interval[1]:
                        chains.add(chain)
                    if start < interval[1] or chain not in chains:
                        continue
                seen.add((chain, start))
                if len(seen) >= count:
                    return
            time.sleep(.025)
    stage = "tail" if interval else "warmup"
    raise TimeoutError(f"Insufficient direct {stage} receipts: bound={len(seen)}/{count}, unbound={unbound}")


def stream_summary(path, target, hz):
    wire = trace.output_wire(path, dict(processor_pid=target["pid"], frequency=hz))
    records = wire["packets"]
    return dict(sha256=trace.runner.sha(path), packets=len(records),
                bound_shown=sum(p.hwnd == target["hwnd"] and p.outcome == "S" for p in records),
                missing_hwnd_shown=sum(not p.hwnd and p.outcome == "S" for p in records),
                wrong_hwnd_shown=sum(p.hwnd not in (0, target["hwnd"]) and p.outcome == "S" for p in records),
                hardware=sum(d.hardware for p in records for d in p.displays),
                os_only=sum(not d.hardware for p in records for d in p.displays))


def physical(path, target, hz, begin, end):
    scope = dict(processor_pid=target["pid"], frequency=hz, output_window=target["hwnd"])
    wire = trace.output_wire(path, scope)
    _, receipt = trace.packet_scope(wire, scope, begin, end)
    if not receipt["tail_observed"]:
        raise ValueError("No displayed Present beyond the observation interval")
    # A second displayed HWND, an unknown HWND or interleaved swapchains
    # preclude attributing this PID's visible output to the source alone.
    scans = []
    starts = set()
    for packet in wire["packets"]:
        if not begin <= packet.start < end or not packet.displays:
            continue
        if (packet.chain != receipt["chain"] or packet.hwnd != target["hwnd"] or packet.outcome != "S"
                or any(d.stamp < packet.start for d in packet.displays)):
            raise ValueError("Ambiguous direct output window or swapchain")
        if any(d.stamp < end for d in packet.displays):
            starts.add(packet.start)
        scans.extend(d.stamp for d in packet.displays if begin <= d.stamp < end)
    if len(scans) < 2 or len(scans) != receipt["displayed"] or len(set(scans)) != len(scans):
        raise ValueError("Insufficient or duplicate direct display receipts")
    # The shared parser intentionally discards the raw PresentMode enum.
    # Count only the bound displayed Presents, once each even for MFG.
    modes = Counter()
    with path.open(encoding="utf-8-sig") as stream:
        for line in stream:
            fields = line.split()
            if (fields[:2] == ["NPM1", "P"] and int(fields[2]) == receipt["chain"]
                    and int(fields[3]) in starts):
                modes[int(fields[7])] += 1
    if sum(modes.values()) != len(starts):
        raise ValueError("Unpaired direct Present mode")
    receipt.update(sha256=trace.runner.sha(path), present_modes=dict(modes),
                   hardware_complete=receipt["hardware"] == len(scans),
                   hardware_displayed_fps=receipt["hardware"] * hz / (end - begin) if receipt["hardware"] else None,
                   os_only=len(scans) - receipt["hardware"], displayed_fps=len(scans) * hz / (end - begin),
                   first_display_qpc=min(scans), last_display_qpc=max(scans),
                   scope="present_and_display_inside_interval")
    return receipt


def dxgi_bindings(plan, events, stream, metadata):
    """Join Configure calls to the planned buffer changes and the corresponding source Present."""
    rebuilds = {0: "created"}
    for option_name, stage in (("--windowed-at", "leave"), ("--exclusive-at", "enter"), ("--resize-at", "resize")):
        if frame := option(plan, option_name):
            rebuilds[frame] = stage
    change = option(plan, "--metadata-change-at")
    clear = option(plan, "--metadata-clear-at")
    scheduled = sorted(set(rebuilds) | {f for f in (change, clear) if f})
    if ((not metadata and (change or clear)) or (change and clear and change >= clear)
            or events[0].get("metadata_requested", int(metadata)) != int(metadata)):
        raise ValueError("Invalid DXGI HDR schedule")
    # Configure is called once when a stage boundary coincides with a
    # rebuild. Reposition and auto_leave after the last frame do not count.
    planned = [(f, kind) for f in scheduled for kind, enabled in
               (("signal", f in rebuilds), ("metadata", metadata)) if enabled]
    observed = [e for e in events if e["event"] in ("signal", "metadata", "metadata_reset", "metadata_reapply")]
    if [(e.get("frame"), e["event"]) for e in observed] != planned:
        raise ValueError("Missing, misplaced or unexpected DXGI buffer/metadata setter")
    probe = any(name in plan["arguments"] for name in
                ("--mode-probe", "--exclusive", "--exclusive-at", "--windowed-at", "--reposition-at"))
    modes = [e for e in events if e["event"] == "display_mode"]
    changes = [m for m in modes if m["stage"] in ("created", "leave", "enter", "resize")]
    if [(m["frame"], m["stage"]) for m in changes] != (sorted(rebuilds.items()) if probe else []):
        raise ValueError("DXGI buffer rebuild differs from the requested mode schedule")
    frames = {}
    last_return = count = 0
    for row in csv.DictReader(stream):
        frame, begin, present, done = (int(row[k]) for k in ("frame", "begin_qpc", "present_qpc", "return_qpc"))
        if frame != count or not 0 < begin <= present <= done or begin < last_return:
            raise ValueError("Inconsistent source frame sequence or time")
        last_return = done
        count += 1
        if frame in scheduled:
            frames[frame] = begin, present, done, int(row["status"]), (int(row["width"]), int(row["height"]))
    if count != events[-1]["frames"] or len(frames) != len(scheduled):
        raise ValueError("Missing source frame for DXGI HDR schedule")
    bindings = []
    for frame in scheduled:
        begin, present, done, status, size = frames[frame]
        calls = [e for e in observed if e["frame"] == frame]
        trigger = rebuilds.get(frame)
        if status != 0 or not all(begin <= e["qpc"] <= e["return_qpc"] <= present for e in calls):
            raise ValueError("DXGI HDR setter outside its source frame or unsuccessful Present")
        if trigger == "resize" and size != (option(plan, "--resize-width"), option(plan, "--resize-height")):
            raise ValueError("DXGI HDR resize extent differs from the requested buffers")
        if trigger and probe:
            mode = next(m for m in changes if m["frame"] == frame)
            shown = [m for m in modes if m["stage"] == "presented" and m["frame"] == frame]
            requested = trigger == "enter" or (trigger == "created" and "--exclusive" in plan["arguments"])
            if (len(shown) != 1 or shown[0]["call_qpc"] != present or shown[0]["return_qpc"] != done
                    or shown[0]["qpc"] < done or shown[0]["hr"] != status or shown[0]["hwnd"] != events[0]["hwnd"]
                    or not events.index(mode) < events.index(calls[0]) <= events.index(calls[-1]) < events.index(shown[0])
                    or mode["hwnd"] != events[0]["hwnd"] or mode["desc_hwnd"] != events[0]["hwnd"]
                    or mode["has_chain"] != 1 or mode["requested_exclusive"] != int(requested)
                    or (mode["desc_width"], mode["desc_height"]) != size
                    or mode["desc_hr"] != 0 or mode["desc_format"] != calls[0]["format"]
                    or mode["qpc"] > calls[0]["qpc"] or (trigger == "created" and mode["qpc"] > begin)
                    or (trigger != "created" and (mode.get("last_resize_hr") != 0 or mode["qpc"] < begin))
                    or (trigger != "resize" and (mode["hr"] != 0 or not mode["call_qpc"] <= mode["return_qpc"] <= mode["qpc"]))
                    or (trigger in ("enter", "leave") and mode["call_qpc"] < begin)):
                raise ValueError("Unbound DXGI HDR rebuild or subsequent Present")
        if metadata:
            update = calls[-1]
            stage = "clear" if clear and frame >= clear else "change" if change and frame >= change else "initial"
            if (update["stage"] != stage or update.get("new_buffers") != int(bool(trigger))
                    or update["query_hr"] != 0 or update["hr"] != 0
                    or (update["type"], update["bytes"]) != ((0, 0) if stage == "clear" else (1, 28))
                    or (trigger and calls[0]["return_qpc"] > update["qpc"])):
                raise ValueError("DXGI metadata stage, buffer identity or setter mismatch")
            # source_signal.hpp MetadataSchedule::Payload specifies the
            # complete deterministic payload, including cleared metadata.
            payload = dict(red=[35400, 14600], green=[8500, 39850], blue=[6550, 2300], white=[15635, 16450],
                           mastering_max_nits=4000 if stage == "change" else 1000,
                           mastering_min_0001_nits=50 if stage == "change" else 1, max_cll=1000, max_fall=400)
            if any((key in update if stage == "clear" else update.get(key) != value) for key, value in payload.items()):
                raise ValueError("DXGI metadata differs from the scheduled HDR10 payload")
        bindings.append(dict(frame=frame, rebuild=trigger, stage=calls[-1].get("stage"),
                             begin_qpc=begin, present_qpc=present, return_qpc=done))
    return bindings


def hdr_inputs(plan, events, directory=None):
    """Validate API calls from the fixture. Nothing here measures monitor output."""
    signal = option(plan, "--signal")
    if signal not in ("hdr10", "scrgb"):
        return None
    vk = events[0]["api"] == "vk"
    hdr10 = signal == "hdr10"
    metadata = hdr10 and "--no-metadata" not in plan["arguments"]
    signals = [e for e in events if e["event"] == "signal"]
    updates = [e for e in events if e["event"] in ("metadata", "metadata_reset", "metadata_reapply")]
    if (not signals or any(e["hwnd"] != events[0]["hwnd"] or not 0 < e["qpc"] <= e["return_qpc"]
                           for e in signals + updates)):
        raise ValueError("Missing HDR creation or incorrect HDR window/time")
    generations = {}
    for item in signals:
        if vk:
            generation = item["vk_swapchain_generation"]
            if (not generation or generation in generations or item["vk_result"] != 0
                    or not item["vk_ext_swapchain_colorspace"]
                    or item["vk_color_space"] != (1000104008 if hdr10 else 1000104002)
                    or item["vk_format"] not in ((58, 64) if hdr10 else (97,))):
                raise ValueError("Unexpected Vulkan source format, space or generation")
            generations[generation] = item
        elif (item["format"] != (24 if hdr10 else 10) or item["color"] != (12 if hdr10 else 1)
              or item["query_hr"] != 0 or item["support_hr"] != 0 or not item["support_flags"] & 1 or item["set_hr"] != 0):
            raise ValueError("DXGI HDR format, support or color-space setter failed")
    if not vk:
        if directory is None:
            raise ValueError("DXGI HDR validation requires the source frame CSV")
        with (directory / "source.csv").open(encoding="utf-8-sig", newline="") as stream:
            bindings = dxgi_bindings(plan, events, stream, metadata)
        return dict(signal=signal, scope="fixture_api_only", physical_hdr=None,
                    signals=signals, updates=updates, dxgi_bindings=bindings)
    expected = [("initial", 0)] if metadata else []
    if frame := option(plan, "--metadata-change-at"):
        expected.append(("change", frame))
    if frame := option(plan, "--metadata-clear-at"):
        expected.append(("recreate_without_metadata", frame))
    if ([(e["stage"], e["frame"]) for e in updates if e["event"] != "metadata_reapply"] != expected
            or (not metadata and updates)):
        raise ValueError("Missing, misplaced or unexpected HDR metadata")
    previous = 0
    payload = None
    for update in updates:
        kind, stage = update["event"], update["stage"]
        generation = update["vk_swapchain_generation"]
        chain = generations.get(generation)
        if (not chain or not chain["vk_ext_hdr_metadata"] or generation < previous
                or chain["return_qpc"] > update["return_qpc"]):
            raise ValueError("Vulkan metadata does not match a source swapchain")
        if kind == "metadata_reset":
            if (stage != "recreate_without_metadata" or update["setter_called"] is not False
                    or generation <= previous or update["frame"] != chain["frame"]):
                raise ValueError("Vulkan metadata clear requires a new swapchain without a setter")
        elif (stage == "recreate_without_metadata" or update["api"] != "vkSetHdrMetadataEXT"
              or update["proc"] not in ("vkGetDeviceProcAddr", "vkGetInstanceProcAddr")
              or update["qpc"] < chain["return_qpc"]
              or (kind == "metadata_reapply" and generation <= previous)):
            raise ValueError("Invalid Vulkan metadata setter or generation")
        previous = generation
        if stage in ("initial", "change"):
            current = (stage, update["mastering_max_nits"], update["mastering_min_0001_nits"],
                       update["max_cll"], update["max_fall"])
            if (current[1] <= 0 or (kind == "metadata_reapply" and current != payload)
                    or (stage == "change" and kind == "metadata" and payload and current[1:] == payload[1:])):
                raise ValueError("Unexpected HDR metadata payload")
            payload = current
        else:
            payload = None
    return dict(signal=signal, scope="fixture_api_only", physical_hdr=None, signals=signals, updates=updates)


def application_fallback(calls):
    """Distinguish a negative capability probe from an intercepted acquire."""
    if not calls or any(c["hwnd"] != calls[0]["hwnd"] or c["requested"] != "application" for c in calls):
        return None
    attempts = [c for c in calls if c["operation"] in ("create", "acquire")
                and c["requested"] == "application"]
    first = calls[0]
    if first["operation"] == "capabilities" and first["attempt"] == "application" and first["supported"] == 0:
        if (not attempts or first["vk_result"] or first["vk_swapchain_generation"] or first["swapchain"]
                or first["old_swapchain"] or any(c["operation"] == "acquire" for c in calls)):
            return None
        created = attempts[0]
        if (created["operation"] != "create" or created["attempt"] != "disallowed"
                or created["vk_result"] or created["vk_swapchain_generation"] != 1
                or not created["swapchain"] or created["old_swapchain"] or created["qpc"] < first["qpc"]):
            return None
        # Creation of a Disallowed swapchain does not reveal why support
        # was reported false. It cannot stand in for an Acquire denial.
        state = created.get("wsi")
        bound = bool(state and state["generation"] > 0 and state["requested"] == state["effective"] == 2
                     and state["applied"] == state["acquired"] == state["blocked"] == state["result"] == 0)
        return dict(reason="capabilities_unsupported", initial_generation=None, acquire_result=None,
                    replacement_generation=1, wsi_disallowed_bound=bound, wsi_block_verified=False)
    if len(attempts) < 3:
        return None
    first, refused, replacement = attempts[:3]
    if (first["operation"] != "create" or first["attempt"] != "application"
            or first["vk_result"] or not first["swapchain"] or not first["vk_swapchain_generation"]
            or refused["operation"] != "acquire" or refused["attempt"] != "application"
            or refused["swapchain"] != first["swapchain"] or refused["api_acquired"]
            or refused["vk_swapchain_generation"] != first["vk_swapchain_generation"] or refused["vk_result"] != -3
            or replacement["operation"] != "create" or replacement["attempt"] != "disallowed"
            or replacement["vk_result"] or replacement["old_swapchain"] != first["swapchain"]
            or not replacement["swapchain"] or replacement["swapchain"] == first["swapchain"]
            or replacement["vk_swapchain_generation"] != first["vk_swapchain_generation"] + 1
            or not first["qpc"] <= refused["qpc"] <= replacement["qpc"]):
        return None
    created, blocked = first.get("wsi"), refused.get("wsi")
    verified = bool(created and blocked and created["generation"] == blocked["generation"] > 0
                    and created["requested"] == created["effective"] == blocked["requested"] == blocked["effective"] == 3
                    and created["applied"] == created["blocked"] == created["result"] == 0
                    and blocked["applied"] == blocked["blocked"] == 1
                    and created["acquired"] == blocked["acquired"] == 0
                    and blocked["result"] == refused["vk_result"])
    return dict(reason="acquire_rejected", initial_generation=first["vk_swapchain_generation"],
                acquire_result=refused["vk_result"],
                replacement_generation=replacement["vk_swapchain_generation"], wsi_block_verified=verified)


def display_readback(plan, events, log):
    first = events[0]
    hwnd = first["hwnd"]
    forced = plan["fullscreen_mode"].lower() == "borderless"
    modes = [e for e in events if e["event"] == "display_mode"]
    views = [e for e in events if e["event"] in ("display_mode", "window_view")
             and e["stage"] in ("settled", "before_exit")]
    if any(e["hwnd"] != hwnd for e in modes + views):
        raise ValueError("Changed display-probe window")
    report = dict(physical_exclusive=None, settled_samples=len(views),
                  covered=all(v["monitor_filled"] and v["client_rect"] == v["monitor_rect"]
                              for v in views) if views else None,
                  focused=all(v["foreground"] and v["focus"] for v in views) if views else None,
                  coordinates=all(v["hit_client_mask"] == v["round_trip_mask"] == 31 for v in views)
                  if views else None)
    if first["api"] == "vk":
        fields = ("available", "requested", "effective", "applied", "acquired", "blocked", "result")
        pattern = rf"NR-BRIDGE source_hwnd={hwnd} VulkanFullscreen " + " ".join(
            name + r"=(-?\d+)" for name in fields)
        states = [dict(zip(fields, map(int, match))) for match in re.findall(pattern, log)]
        calls = [e for e in events if e["event"] == "vk_fse"]
        if any(e["hwnd"] != hwnd for e in calls):
            raise ValueError("Changed Vulkan fullscreen window")
        report.update(vk_fse=calls, vk_wsi=states, vk_fallback=events[-1].get("vk_fse_fallback"))
        request = option(plan, "--vk-fse")
        if request == "application":
            fallback = application_fallback(calls)
            report["application_fallback"] = fallback
            if forced and plan.get("vulkan_wsi"):
                complete = bool(fallback and report["vk_fallback"] == 1
                                and not any(c["api_acquired"] for c in calls))
                report["wsi_override_observed"] = complete and fallback["wsi_block_verified"]
                report["application_fallback_verified"] = complete and (
                    fallback["wsi_block_verified"] or fallback.get("wsi_disallowed_bound", False))
        elif forced and plan.get("vulkan_wsi") and request in ("allowed", "default"):
            wanted = {"default": 0, "allowed": 1}[request]
            report["wsi_override_observed"] = (not any(s["acquired"] for s in states)
                                               and any(s["available"] == s["applied"] == 1
                                                       and s["requested"] == wanted and s["effective"] == 2
                                                       for s in states))
    elif modes:
        transitions = []
        for m in modes:
            if not m["has_chain"]:
                continue
            state = m["fullscreen_state"]
            if (m["desc_hr"] or m["fullscreen_state_hr"] or m["fullscreen_desc_hr"]
                    or m["desc_hwnd"] != hwnd or state not in (0, 1)
                    or m["desc_windowed"] != 1 - state or m["fullscreen_desc_windowed"] != 1 - state):
                raise ValueError(f"Inconsistent DXGI display readback at {m['stage']}")
            if m["stage"] in ("created", "leave", "enter", "auto_leave"):
                transitions.append(dict(stage=m["stage"], frame=m["frame"], hr=m["hr"],
                                        requested_exclusive=m["requested_exclusive"], api_exclusive=state))
        pattern = (rf"NR-BRIDGE source_hwnd={hwnd} NRFullscreenMode={int(forced)} "
                   r"native_windowed=([01]) virtual_exclusive=([01]) hr=([0-9a-fA-F]{8})")
        native = [dict(native_windowed=int(n), virtual_exclusive=int(v), hr=int(hr, 16))
                  for n, v, hr in re.findall(pattern, log)]
        # The last auto-leave can occur after the final add-on callback.
        # Match changes in game-visible state to the sequence reported by
        # the native owner. A single creation marker cannot cover re-entry.
        requested = [t for t in transitions if t["stage"] != "auto_leave"]
        states = [value for value, _ in groupby(t["api_exclusive"] for t in requested)]
        actual = [value for value, _ in groupby(n["virtual_exclusive"] for n in native)]
        paired = bool(native and requested and states == actual
                      and all(n["native_windowed"] == 1 and n["hr"] == 0 for n in native))
        # With no host marker the only affirmative windowed evidence is
        # a consistent game-visible Windowed readback at every transition.
        windowed = paired if native else bool(requested) and not any(states)
        report.update(dxgi_transitions=transitions, dxgi_host=native, host_windowed_matched=paired,
                      windowed_observed=windowed,
                      api_matches_requests=bool(requested) and all(
                          t["api_exclusive"] == t["requested_exclusive"] for t in requested),
                      desktop_unchanged=all(m["desktop_matches_initial"] for m in modes),
                      calls_succeeded=bool(requested) and all(t["hr"] == 0 for t in transitions))
    return report


def _source_object(pairs):
    fields = dict(pairs)
    if len(fields) != len(pairs):
        raise ValueError("Duplicate fixture field")
    return fields


def _invalid_constant(value):
    raise ValueError(f"Unexpected JSON constant {value}")


def source_events(directory):
    # Streamline writes DLL verification notices to the same stdout, sometimes
    # flushing them only after finished. Never discard a partial fixture record.
    notice = re.compile(r"""File '[A-Za-z]:[\\/][^'"\x00-\x1f<>|?*:{}\[\]]+\.dll' """
                        r"is signed by NVIDIA and the signature was verified\.")
    events = []
    with (directory / "source.stdout.log").open(encoding="utf-8-sig") as stream:
        for number, raw in enumerate(stream, 1):
            line = raw.rstrip("\r\n")
            if not line.strip() or notice.fullmatch(line):
                continue
            try:
                event = json.loads(line, object_pairs_hook=_source_object, parse_constant=_invalid_constant)
            except ValueError as error:
                raise ValueError(f"Invalid source.stdout.log record at line {number}") from error
            if (not isinstance(event, dict) or not isinstance(event.get("event"), str)
                    or not event["event"].strip() or event["event"] == "abrupt"):
                raise ValueError(f"Unexpected source.stdout.log event at line {number}")
            events.append(event)
    names = [event["event"] for event in events]
    if (names.count("started") != 1 or names.count("finished") != 1
            or names[0] != "started" or names[-1] != "finished"):
        raise ValueError("Expected a single started ... finished fixture session")
    return events


def analyze(directory):
    plan = read(directory / "request.json")
    foreground = read(directory / "foreground.json")
    events = source_events(directory)
    log = (directory / "ReShade.log").read_text(encoding="utf-8-sig", errors="replace")
    if (plan["route"] != "direct" or plan["stage_only"] or events[0]["bits"] != 64
            or (events[0]["pid"], events[0]["hwnd"]) != (foreground["pid"], foreground["hwnd"])
            or events[0]["hidden"] or events[-1]["quit"] or events[-1]["frames"] < 2
            or option(plan, "--api") != events[0]["api"] or events[0]["api"] != events[-1]["api"]):
        raise ValueError("Expected a completed direct x64 fixture")
    return dict(pid=events[0]["pid"], hwnd=events[0]["hwnd"], api=events[0]["api"],
                display=display_readback(plan, events, log), hdr=hdr_inputs(plan, events, directory))


def recover_vfg(directory, pid, created):
    """The parent calls this only after the capture process has exited."""
    plan, hwnd = inputs(directory, pid, created)
    work = directory / "capture/vfg"
    if not plan.get("vfg_trace") or work.resolve(strict=True) != work:
        raise ValueError("Unexpected direct VFG trace directory")
    if (work / "vfg-trace-intent.json").exists():
        trace.vfg_capture.ensure_trace_stopped(work, dict(pid=pid, created=created, hwnd=hwnd,
                                                         path=str(directory / "source_app.exe")))
    state = read(work / "artifact-lifecycle.json")
    if state["status"] == "Running":
        trace.recover_orphaned_work(work, state["runId"], state["ownerPid"])


def vfg_timeline(decoded, receipt, report):
    begin, end = report["start_qpc"], report["end_qpc"]
    chain = report["presentmon"]["chain"]
    if (not decoded["valid"] or decoded["session"] != receipt["session"]
            or decoded["pid"] != report["pid"] or decoded["qpc_frequency"] != report["frequency"]):
        raise ValueError("Mismatched or incomplete direct VFG ETL")
    timing = trace.fg_timing.reduce_vfg_timeline(decoded)
    # Preserve the first calibration and the close decision even when they
    # precede the fixed PresentMon interval. No worker event proves a display.
    events = sorted(decoded["attempts"], key=lambda row: row["qpc"])
    for attempt, row in zip(timing["attempts"], events, strict=True):
        attempt["playout"] = {k: v for k, v in row["fields"].items() if k.startswith("ProductPlayout")}
    scope = [a for a in timing["attempts"] if a["physical_swapchain"] == chain
             and a["present_begin_qpc"] and a["present_end_qpc"]
             and begin <= a["present_begin_qpc"] <= a["present_end_qpc"] < end]
    if not scope:
        raise ValueError("No VFG Present on the direct physical chain in the capture interval")
    identity = dict(pid=report["pid"], created=report["created"], hwnd=report["hwnd"], chain=chain,
                    frequency=report["frequency"], start_qpc=begin, end_qpc=end, session=receipt["session"],
                    trace_start_qpc=receipt["start_qpc"], trace_end_qpc=receipt["end_qpc"],
                    etl_sha256=receipt["etl_sha256"], losses=decoded["losses"], attempts_in_window=len(scope),
                    worker_events=len(decoded["work"]), base_with_work_in_window=sum(
                        a["phase"] == 0 and bool(a.get("worker_phases")) for a in scope))
    return dict(schema="direct-vfg-timeline/1", identity=identity, vfg_timeline=timing)


def export_vfg(work, target, receipt, report):
    etl, xml = work / "vfg-display.etl", work / "trace.xml"
    if (not receipt.get("stopped") or any(receipt.get(k) != target[k] for k in ("pid", "created", "hwnd", "path"))
            or Path(receipt["etl"]) != etl or receipt["etl_sha256"] != trace.runner.sha(etl)
            or receipt["qpc_frequency"] != report["frequency"]
            or not receipt["start_qpc"] <= report["start_qpc"] < report["end_qpc"] <= receipt["end_qpc"]):
        raise ValueError("Direct VFG receipt does not cover the bound process and interval")
    reader = ROOT / ".local/game-test/read-vfg-etl.exe"
    if reader.is_file():
        command = [str(reader), str(etl), str(target["pid"]), str(xml)]
    else:
        reader = Path(os.environ["SystemRoot"]) / "System32/tracerpt.exe"
        command = [str(reader), str(etl), "-o", str(xml), "-of", "XML", "-rts", "-lr", "-y"]
    scratch = trace.register_private_scratch(work, "scratch")
    code = trace.fg_timing.run_vfg_export(command, xml, work / "export.log", scratch=scratch,
                                         size_limit=trace.fg_timing.TRACERPT_XML_LIMIT)
    if code or trace.runner.sha(etl) != receipt["etl_sha256"]:
        raise RuntimeError(f"Direct VFG export failed or input changed (exit {code})")
    decoded = trace.fg_timing.read_vfg_trace(xml, target["pid"])
    result = vfg_timeline(decoded, receipt, report)
    result["identity"].update(reader=reader.name, reader_sha256=trace.runner.sha(reader))
    write_json(work.parent / "vfg-timeline.json", result)
    return dict(result["identity"], verified=True)


def fsr2_checkpoints(directory, plan, hz):
    if not plan["dev"] or "--fsr2-source-switch" not in plan["arguments"]:
        return []
    # Sample within each source segment independently of PresentMon's window.
    # The parent checks these timestamps against the actual rendered intervals.
    with (directory / "source.csv").open(encoding="utf-8-sig", newline="") as stream:
        first = next(csv.DictReader(stream), None)
    if not first or first["frame"] != "0":
        raise RuntimeError("Missing first FSR2 source frame")
    start = int(first["begin_qpc"])
    ticks = int(option(plan, "--seconds")) * hz
    return [(start + ticks * (4 * index + offset) // 12, source)
            for index, source in enumerate(("fsr2", "spatial", "fsr2_restored")) for offset in (1, 2)]


def sample_fsr2(target, report, source):
    trace.check_windows(target, target)
    client = trace.Client(target["pid"], target["created"], timeout=1)
    begin = trace.clock()
    reply = client.scene_feed("read")
    end = trace.clock()
    scene = reply.get("scene_feed")
    if not reply.get("ok") or not isinstance(scene, dict) or not scene.get("dx12", {}).get("sr", {}).get("windows"):
        raise RuntimeError(f"Missing DX12 SR observation for {source}")
    report.setdefault("fsr2_samples", []).append(dict(source=source, begin_qpc=begin, end_qpc=end,
                                                       dx12=scene["dx12"], outputs=scene.get("outputs")))


def collect(directory, pid, created):
    plan, hwnd = inputs(directory, pid, created)
    capture = directory / "capture"
    capture.mkdir()
    original = wire = capture / "presentmon.npm1"
    monitor = directory / trace.MONITOR
    companion = None
    if primary := plan.get("source_primary"):
        monitor = directory / primary["monitor"]
        (capture / "work").mkdir()
        wire = capture / "work" / f"source-{pid}.npm1"
        companion = dict(pid=pid, created=created, hwnd=hwnd, path=str(wire),
                         monitor_sha256=primary["sha256"].lower())
    hz = trace.clock("QueryPerformanceFrequency")
    dev = "required" if plan["dev"] else "off"
    report = dict(route="direct", pid=pid, created=created, hwnd=hwnd, frequency=hz,
                  source_primary=bool(primary), verified=False)
    work = capture / "vfg" if plan.get("vfg_trace") else None
    if work:
        trace.initialize(work)
    try:
        with ExitStack() as lifetime:
            target = trace.owner(lifetime, pid, created=created, path=directory / "source_app.exe")
            target["hwnd"] = hwnd
            trace.check_windows(target, target)
            # Keep the observation interval fixed and allow the collector's
            # 2 s unresolved-prefix bound plus the 250 ms settle watermark.
            drain = 2.25
            deadline = time.monotonic() + min(20, option(plan, "--seconds") - plan["capture_seconds"] - drain)
            with ExitStack() as recording:
                if work:
                    trace.register_disposable(work, [work / "vfg-display.etl", work / "trace.xml"])
                    # An independent, bounded Nexus/DXGI session. The existing
                    # monitor remains the sole collector of physical displays.
                    providers = (f"{trace.fg_timing.DXGI_PROVIDER} 0x2 5\n"
                                 f"{trace.fg_timing.VFG_PROVIDER} 0xffffffffffffffff 5\n")
                    receipt = recording.enter_context(trace.vfg_capture.trace(work, target, 128, providers_text=providers))
                child = recording.enter_context(trace.collector(monitor, target, hz, capture, deadline, False,
                                                                source=companion, source_primary=bool(primary)))
                wait_displays(wire, child, target, plan["warmup_frames"], deadline)
                report["warmup_displayed_presents"] = plan["warmup_frames"]
                report["mapped_images"] = mapped_images(directory, plan, target)
                report["dev_before"] = trace.status(target, dev)
                checkpoints = fsr2_checkpoints(directory, plan, hz)
                trace.check_windows(target, target)
                begin = trace.clock()
                end = begin + plan["capture_seconds"] * hz
                report.update(start_qpc=begin, end_qpc=end)
                while (remaining := end - trace.clock()) > 0:
                    if checkpoints and trace.clock() >= checkpoints[0][0]:
                        sample_fsr2(target, report, checkpoints.pop(0)[1])
                    time.sleep(min(.1, remaining / hz))
                    if child.poll() is not None:
                        raise RuntimeError("PresentMon stopped during capture")
                    trace.check_windows(target, target)
                wait_displays(wire, child, target, 1, time.monotonic() + drain, interval=(begin, end))
            report["dev_after"] = trace.status(target, dev)
            for due, source in checkpoints:
                while (remaining := due - trace.clock()) > 0:
                    time.sleep(min(.1, remaining / hz))
                    trace.check_windows(target, target)
                sample_fsr2(target, report, source)
            if mapped_images(directory, plan, target) != report["mapped_images"]:
                raise RuntimeError("Direct images changed during observation")
            trace.check_windows(target, target)
        if primary:
            try:
                report["original_presentmon"] = physical(original, target, hz, begin, end)
            except (ValueError, RuntimeError) as error:
                report["original_presentmon"] = dict(available=False, reason=str(error))
        report["presentmon"] = physical(wire, target, hz, begin, end)
        if primary and report["original_presentmon"].get("chain", report["presentmon"]["chain"]) != report["presentmon"]["chain"]:
            raise ValueError("Conflicting original and direct-source PresentMon chains")
        if work:
            report["vfg_trace"] = export_vfg(work, target, receipt, report)
        report["verified"] = True
    except Exception as error:
        report["reason"] = str(error)
        raise
    finally:
        for name, path in (("original", original), ("source_primary", wire)):
            if not path.exists() or (name == "source_primary" and not primary):
                continue
            try:
                summary = stream_summary(path, dict(pid=pid, hwnd=hwnd), hz)
            except (OSError, RuntimeError, ValueError) as error:
                summary = dict(available=False, reason=str(error))
            report.setdefault("whole_stream", {})[name] = summary
        try:
            write_json(capture / "capture.json", report)
        finally:
            if work:
                if (work / "vfg-trace-intent.json").exists():
                    trace.vfg_capture.ensure_trace_stopped(work, target)
                trace.finish(work, "Passed" if report["verified"] else "Failed")


if __name__ == "__main__":
    if sys.argv[1] == "--events":
        print(json.dumps(source_events(Path(sys.argv[2])), allow_nan=False))
    elif sys.argv[1] == "--analyze":
        print(json.dumps(analyze(Path(sys.argv[2])), indent=2))
    elif sys.argv[1] == "--recover-vfg":
        recover_vfg(Path(sys.argv[2]), int(sys.argv[3]), int(sys.argv[4]))
    else:
        collect(Path(sys.argv[1]), int(sys.argv[2]), int(sys.argv[3]))
