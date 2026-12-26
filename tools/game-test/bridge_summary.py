# SPDX-License-Identifier: MIT
"""Summarize explicitly named, local Carrier runs. Never follow paths in receipts.

python -B bridge_summary.py --run label=directory [--run ...] [--json new.json] [--markdown new.md]
"""
import argparse
import hashlib
import json
import math
from pathlib import Path
import re

import bridge_metrics
import bridge_telemetry
import frayxel_trace


API = {0x9000: "DX9", 0xa000: "DX10", 0xb000: "DX11", 0xc000: "DX12", 0x10000: "OpenGL", 0x20000: "Vulkan"}
FILES = {"renodx-dlss5-bridge.addon32": "frontend", "renodx-dlss5-bridge.addon64": "frontend",
         "nexus-carrier.exe": "carrier", "renodx-dlss5.addon64": "addon", "nexus-temporal.dll": "temporal",
         "nexus-presentmon.exe": "monitor", "source_app.exe": "fixture"}
STAGES = {"source_capture_to_post": "源采集到发布", "post_to_acquire": "发布到接收",
          "acquire_to_copy_submit": "接收到提交", "gpu_copy": "GPU 复制", "present_call": "Present 调用",
          "source_to_present_return": "源采集到 Present 返回", "input_observed_to_capture": "输入观察到采集",
          "input_observed_to_present_return": "输入观察到 Present 返回"}
LABEL = re.compile(r"[\w.-]{1,64}")
STEAM_TRIAL = re.compile(r"[0-9]{8}T[0-9]{6}Z-[0-9a-f]{6}")
LEGACY_OUTPUTS = {"dx9": "DX9", "dx11": "DX11", "dx12": "DX12", "vk": "Vulkan"}
STEAM_GAMES = ("portal2", "portal2-vulkan", "just-cause-2", "tomb-raider", "tomb-raider-2013",
               "crysis", "crysis-dx9", "crysis-dx10", "crysis64-dx9", "crysis64-dx10", "batman-dx9", "batman-dx11")
# Match carrier_capture.HOT_KEYS without importing the live Windows collectors.
HOT_METHODS = {key: method for method, keys in {
    "status": ("NeuralUplift", "NRIndependentFG", "NRIndependentFGBackend", "NRCarrierQueueLimit",
               "NRDLSSMFGMultiplier", "NRDLSSMFGModel", "NRDLSSMFGDynamic"),
    "sr": ("NRUnifiedDLSSSR", "NRDLSSSRUnifiedRatio", "NRDLSSSRGlobalRatio", "NRVideoSRMode",
           "NRVideoSRQuality", "NRVideoSRStrength", "NRVideoSRPassesBefore"),
    "hdr": ("NRHdrBackend",),
    "receipt": ("NRIndependentVFGMultiplier", "NRIndependentVFGDynamic", "NRIndependentXeFGFrames",
                "NRIndependentXeFGDynamic", frayxel_trace.HUD_KEY),
}.items() for key in keys}


def read(file):
    if not file.exists():
        return {}
    return json.loads(file.read_text(encoding="utf-8-sig"))


def protected_trial(root, deployment, *, selected=None, read_receipt=read):
    """Match steam_game.py's per-launch directory and its pre-launch target."""
    directory = root / "game-test"
    if selected is None:
        # Count attempts before inspecting their results. Even a failed or
        # interrupted second attempt makes an implicit selection ambiguous.
        trials = [p for p in directory.iterdir() if STEAM_TRIAL.fullmatch(p.name) and p.is_dir()]
        if len(trials) != 1:
            raise ValueError("Expected one protected Steam trial")
        selected, = trials
    elif selected.parent != directory or not STEAM_TRIAL.fullmatch(selected.name):
        raise ValueError("Invalid Steam trial directory")
    target = read_receipt(selected / "target.json")
    if (not isinstance(target, dict) or target.get("platform") != "steam"
            or target.get("game") != deployment["game"] or Path(target["bridge_root"]) != root.absolute()
            or Path(target["executable"]) != Path(deployment["executable"])
            or (deployment.get("control", "bridge") == "bridge"
                and target["carrier"]["game_sha256"] != deployment["exeSha256"])):
        raise ValueError("Protected Steam trial differs from the deployment")
    return selected


def number(value):
    if type(value) in (int, float) and math.isfinite(value) and value >= 0:
        return value
    return None


def pick(obj, *keys):
    return {k: number((obj or {}).get(k)) for k in keys}


def quantiles(obj):
    return pick(obj, "n", "p50_ms", "p95_ms")


def candidate(inputs):
    if isinstance(inputs, list):
        pairs = [(x["path"], x["sha256"]) for x in inputs]
    elif "links" in inputs:
        pairs = [(x["relative"], x["sha256"]) for x in inputs["links"]]
    else:
        pairs = inputs.get("sha256", {}).items()
    result = {}
    if not isinstance(inputs, list):
        hosts = inputs.get("hosts", [])
        if isinstance(hosts, dict):
            hosts = hosts.values()
        for host in hosts:
            if host.get("architecture") in ("x86", "x64") and re.fullmatch("[0-9a-fA-F]{64}", host.get("dllSha256", "")):
                result["host_" + host["architecture"]] = host["dllSha256"].lower()
    for name, digest in pairs:
        path = name.replace("\\", "/").lower()
        key = FILES.get(path.split("/")[-1])
        if isinstance(inputs, list):
            if path in ("dxgi.dll", "d3d9.dll", "opengl32.dll", "reshade32.dll", "reshade64.dll"):
                key = "source_proxy"
            elif path == "nr-nexus-carrier/dxgi.dll":
                key = "carrier_proxy"
        if key:
            if not re.fullmatch("[0-9a-fA-F]{64}", digest) or result.setdefault(key, digest.lower()) != digest.lower():
                raise ValueError("bad candidate")
    return result


def legacy_layout(root, inputs, owner):
    request = inputs["request"]
    api, adapter = request["legacy"], request["adapter"]
    if (api not in ("ddraw", "dx2", "dx7", "dx8", "dx8.1", "glide2")
            or adapter not in ("DXVK", "dgVoodoo", "d3d8to9") or request["api"] not in LEGACY_OUTPUTS
            or request.get("verified") is not True or request.get("only") is not False
            or inputs["source"]["sha256"] != owner["game_sha256"]
            or not re.fullmatch("[a-fA-F0-9]{64}", owner["game_sha256"])):
        raise ValueError("legacy source")
    # Select a known portable layout. Never open a path supplied by a receipt.
    cwd, = (root / name for name in ("game", "game/System")
            if (root / name).absolute() == Path(inputs["cwd"]))
    if Path(owner["source"]["path"]).parent != cwd.absolute():
        raise ValueError("legacy executable")
    startup = read(root / "startup.json")
    if any(startup["window"][k] != owner["source"][k] for k in ("pid", "created", "hwnd")):
        raise ValueError("legacy startup")
    modules = startup["modules"]["loaded"]
    primary = {"dx8": "d3d8.dll", "dx8.1": "d3d8.dll", "glide2": "glide2x.dll"}.get(api, "ddraw.dll")
    if primary not in inputs["required"]:
        raise ValueError("legacy adapter")
    for dll in inputs["required"]:
        module = modules[dll]
        linked, = (x for x in inputs["links"] if root.absolute() / x["relative"] == Path(module["path"]))
        if (linked["sha256"] != module["sha256"] or not re.fullmatch("[a-fA-F0-9]{64}", module["sha256"])
                or Path(module["path"]).name.lower() != dll):
            raise ValueError("legacy module")
    return cwd


DOOM_AUMID = "BethesdaSoftworks.Doom32004_3275kfvn8vcwc!Game"


def doom_protection(root, inputs, state, owner):
    """Use only archived receipts. Xbox image identity is bound without opening the game EXE."""
    source, carrier = owner["source"], owner["carrier"]
    deployment = read(root / "deployment.json")
    config = inputs["configuration"]
    profile = root / "profile"
    before = read(profile / "before.json")
    selected = read(profile / "selected.json")
    after = read(profile / "after.json")
    locked = (len(before) == 1 and before[0].get("verified") is True
              and all(re.fullmatch("[0-9a-fA-F]{64}", config[k]) for k in ("sha256", "selected_sha256"))
              and all(before[0].get(k) == config[k] for k in ("path", "sha256", "mtime_ns", "identity"))
              and config["path"] == inputs["data"]["config"]
              and selected.get("sha256") == config["selected_sha256"]
              and all(selected.get(k) == config[k] for k in ("width", "height"))
              and selected.get("writes_blocked") is True and selected.get("shared_read") is True)
    restored = (locked and len(after) == 1 and after[0].get("path") == config["path"]
                and after[0].get("restored") is True and after[0].get("identity_same") is True
                and after[0].get("observed_sha256") == config["selected_sha256"])
    receipt = read(root / "exit.json")
    process = read(root / "process-exit.json")
    exited = (all(process.get(k) == source[k] for k in ("pid", "created"))
              and process.get("exited", 0) >= source["created"] and process.get("close_hwnd") == source["hwnd"]
              and all(receipt.get(k) == v for k, v in process.items()))
    mode = receipt.get("mode") if exited else None
    code = process.get("exit_code") if exited else None
    normal = mode == "normal_exit_confirmed" and type(code) is int and code == 0
    child = read(root / "carrier-exit.json")
    stopped = child.get("carrier") == carrier and child.get("exited", 0) >= carrier["created"]
    folder = root / "carrier-capture"
    collector, closed = read(folder / "collector.json"), read(folder / "collector-closed.json")
    collected = (bool(read(root / "collectors-stopped.json").get("time"))
                 and collector.get("pid") == carrier["pid"]
                 and all(collector.get(k) and collector[k] == closed.get(k) for k in ("child", "session_id")))
    state.update(exit=mode if mode in ("normal_exit_confirmed", "owned_process_terminated") else None,
                 exit_code=code if type(code) is int else None, expected_exit_code=0,
                 exit_error=not normal, close_status_accepted=normal,
                 carrier_exited=stopped, profile_restored=restored, collectors_stopped=bool(collected),
                 guard=bool(locked and collected and exited and stopped and receipt.get("data_after") == inputs["data"]),
                 restored=restored and deployment.get("phase") == "restored",
                 runner={"Passed": "passed", "Failed": "failed"}.get(state["lifecycle"]))


def doom_binding(root, inputs, owner, c):
    package = read(root / "source-package.json")
    src, child, s = owner["source"], owner["carrier"], c["session"]
    content = Path(inputs["roots"][0])
    deployment = read(root / "deployment.json")
    alias = owner["source_alias"]
    host, exe = map(Path, package["source_alias"])
    owned = read(root / "owned-process.json")
    manifests = read(root / "protected/manifest.json")
    if (not all(type(src[k]) is int and src[k] > 0 for k in ("pid", "created", "hwnd"))
            or not all(type(child[k]) is int and child[k] > 0 for k in ("pid", "created", "generation"))
            or not re.fullmatch(r"BethesdaSoftworks\.Doom32004_(?:\d+\.){3}\d+_x64__3275kfvn8vcwc", inputs["package"])
            or package["package"] != inputs["package"] or inputs["aumid"] != DOOM_AUMID
            or read(root / "activation-pending.json").get("aumid") != DOOM_AUMID
            or package["source"] != src or read(root / "bound-window.json") != src
            or any(owned.get(k) != src[k] for k in ("pid", "created", "path"))
            or not package["image_stat"] or package["image_stat"] != inputs["binaries"]["Doom3.exe"]
            or any(not re.fullmatch("[0-9a-fA-F]{64}", v) for v in inputs["hashes"].values())
            or Path(src["path"]) != content / "Doom3.exe" or Path(deployment["content"]) != content
            or host.parent.name != inputs["package"] or host.name != "opengl32.dll" or exe != host.with_name("Doom3.exe")
            or alias["host_mapped"] is not True or [alias["host"], alias["executable"]] != package["source_alias"]
            or package["manifests"] != inputs["hashes"] or len(manifests) != 2
            or {m["path"]: m["sha256"] for m in manifests if m["verified"] is True} != inputs["hashes"]
            or {Path(k) for k in inputs["hashes"]} != {content / "appxmanifest.xml", content / "MicrosoftGame.Config"}):
        raise ValueError("Xbox package")
    bridge = inputs["bridge"]
    links = {Path(x["relative"]): x["sha256"] for x in bridge["links"]}
    folder = root / "carrier-capture"
    collector = read(folder / "collector.json")
    marker = read(root / "loaded-module.json")
    base = root.absolute()
    processor = Path("NR-Nexus-Carrier")
    monitor = processor / "NR-Nexus/monitor/nexus-presentmon.exe"
    frontend = Path("renodx-dlss5-bridge.addon64")
    proxy = links[Path("opengl32.dll")]
    if (len(links) != len(bridge["links"]) or bridge["source"]["bits"] != 64
            or collector["pid"] != child["pid"] or child["pid"] == src["pid"]
            or child["created"] < src["created"] or bridge["host"]["architecture"] != "x64"
            or proxy != bridge["host"]["dllSha256"] or proxy != deployment["files"]["opengl32.dll"]["sha256"]
            or Path(marker["path"]) != base / frontend or marker["sha256"] != links[frontend] or marker["pid"] != src["pid"]
            or Path(collector["executable"]) != base / monitor or collector["sha256"] != links[monitor]
            or Path(child["path"]) != base / processor / "nexus-carrier.exe" or child["api"] != "opengl"
            or child["source_pid"] != src["pid"] or child["source_hwnd"] != src["hwnd"]
            or s["source_bits"] != 64 or s["api"] != 0x10000 or c["source"] != src
            or c["output"]["path"] != child["path"]
            or read(folder / "owner.json") != {k: c[k] for k in ("source", "output", "session")}):
        raise ValueError("Xbox bridge")
    for key, files in (("source_modules", [frontend, Path("opengl32.dll"), Path("nexus-wgl64.dll")]),
                       ("carrier_modules", [processor / name for name in
                        ("nexus-carrier.exe", "dxgi.dll", "renodx-dlss5.addon64", "NR-Nexus/nexus-temporal.dll")])):
        loaded = {Path(k): v for k, v in owner[key].items()}
        for name in files:
            path = (content if name == Path("opengl32.dll") else base) / name
            if not re.fullmatch("[0-9a-fA-F]{64}", links[name]) or loaded[path] != links[name]:
                raise ValueError("Xbox module")
    transfer = read(root / "capture-transfer.json")
    expected = dict(source="carrier-capture/capture.json", source_hwnd=s["source_window"], output_hwnd=s["output_window"],
                    source_size=[s["width"], s["height"]], output_size=[s["output_width"], s["output_height"]],
                    format=s["format"], **{k: s[k] for k in bridge_metrics.IDENTITY},
                    **{k: c[k] for k in ("source_frames", "first_sequence", "last_sequence")})
    if (type(c["ok"]) is not bool or transfer.get("capture_ok") is not c["ok"] or c["source_frames"] <= 0
            or not 0 < c["first_sequence"] <= c["last_sequence"]
            or c["last_sequence"] - c["first_sequence"] + 1 < c["source_frames"]
            or any(transfer.get(k) != v for k, v in expected.items())):
        raise ValueError("Xbox transfer")
    if c["ok"]:
        obs = read(root / "observation.json")
        if (obs["carrier"] != child or obs["bits"] != 64 or obs["graphics_api"] != "opengl"
                or any(obs[k] != src[k] for k in ("pid", "created", "hwnd"))
                or any(obs["output_geometry"][k] != c["output"][k] for k in ("pid", "hwnd"))
                or read(folder / "work/artifact-lifecycle.json").get("status") != "Passed"):
            raise ValueError("Xbox observation")


def protection(root, run, kind, inputs):
    lifecycle = read(root / "artifact-lifecycle.json").get("status")
    state = dict(lifecycle=lifecycle if lifecycle in ("Passed", "Failed", "Running", "Cancelled") else None,
                 exit=None, guard=None, restored=None, runner=None, exit_code=None)
    if kind == "pipeline":
        return state
    if kind == "doom3":
        doom_protection(root, inputs, state, read(root / "carrier-process.json"))
        return state
    result = read(run / "result.json")
    if kind == "steam":
        deployment = read(root / "bridge-deployment.json")
        if not inputs.get("runId") or any(inputs.get(k) != deployment.get(k) for k in ("runId", "game", "control")):
            raise ValueError("deployment identity")
        guard = read(run / "guard-complete.json")
        inventory = read(run / "carrier-inventory-exit.json")
        exit_code = read(run / "steam-direct-exit.json").get("exit_code")
        mode = result.get("safe_exit")
        state.update(runner=result.get("result") if result.get("result") in ("passed", "failed") else None,
                     exit=mode if mode in ("owned_process_terminated", "normal_exit", "already_exited",
                                           "window_closed", "closed", "process_exited", "exited",
                                           "normal_exit_confirmed", "game_reported_crash", "no_owned_window",
                                           "unexpected_exit", "benchmark_self_exit_confirmed", "source_quit_failed",
                                           "source_close_failed", "protected_recovery_required_no_game_input") else None,
                     exit_code=exit_code if type(exit_code) is int else None,
                     exit_error=bool(result.get("exit_error")) if result else None,
                     guard=all(guard.get(k) is True for k in ("verified", "owned_process_exited", "collectors_stopped"))
                     if guard else None, inventory_empty=inventory.get("empty") is True if inventory else None,
                     restored=deployment.get("phase") == "restored")
    else:
        receipt = read(run / "exit.json")
        restore = read(run / "restoration.json")
        carrier = read(run / "carrier-exit.json")
        bound = read(run / "carrier-process.json").get("carrier")
        exited = carrier.get("exited")
        mode = receipt.get("recovery")
        status = receipt.get("status")
        state.update(exit=mode if mode in ("automatic_exit", "owned_process_terminated", "normal_exit",
                                           "normal_exit_confirmed", "engine_exit_confirmed") else None,
                     exit_code=status if type(status) is int else None,
                     guard=restore.get("inputs_unchanged") is True if restore else None,
                     carrier_exited=(bool(bound) and carrier.get("carrier") == bound and type(exited) is int
                                     and exited >= bound["created"]) if carrier else None)
        if kind == "legacy":
            owner = read(run / "carrier-process.json")["source"]
            expected = inputs["request"].get("expected_close_status", 0)
            normal = (type(expected) is int and state["exit_code"] == receipt.get("expected_close_status") == expected
                      and mode in ("normal_exit_confirmed", "engine_exit_confirmed", "automatic_exit")
                      and all(receipt["source"][k] == owner[k] for k in ("pid", "created", "path")))
            state.update(exit_error=not normal, expected_exit_code=expected if type(expected) is int else None,
                         sample_completed=receipt.get("sample_completed") is True,
                         close_status_accepted=normal and receipt.get("close_status_accepted") is True,
                         restored=read(run / "display-boundaries.json").get("restored") is True)
    return state


def delta(before, after, key, *identity):
    if not before or not after or any(before.get(i) is None or before[i] != after.get(i) for i in identity):
        return None
    a, b = before.get(key), after.get(key)
    if type(a) is int and type(b) is int and 0 <= a <= b:
        return b - a
    return None


def dev_states(c):
    a, b = c.get("dev_before") or {}, c.get("dev_after") or {}
    states = []
    for item in (a, b):
        response = item.get("response") or {}
        state = response.get("state") or {}
        if (item.get("available") is not True or response.get("ok") is not True
                or state.get("pid") != c["output"]["pid"] or not c["output"].get("created")
                or str(state.get("process_created")) != str(c["output"]["created"])):
            return None
        states.append(state)
    if any("sampled_ns" in state for state in states):
        # The Windows steady_clock samples use QPC converted to nanoseconds.
        hz = c["session"]["frequency"]
        if (not all(type(s.get("sampled_ns")) is int for s in states)
                or not (0 < states[0]["sampled_ns"] * hz <= c["start_qpc"] * 10**9
                        < c["end_qpc"] * 10**9 <= states[1]["sampled_ns"] * hz)):
            return None
    return states


def accepted(c):
    result = dict.fromkeys(("nr", "sr_present", "sr_native_successes", "vsr", "hdr", "fg_generated_presents"))
    states = dev_states(c)
    if not states or any(states[0].get(k) is None or states[0][k] != states[1].get(k)
                         for k in ("configuration_generation", "config_epoch")):
        return result
    a, b = c["dev_before"], c["dev_after"]
    stages = [{entry["stage"]: entry for entry in s.get("stages", [])} for s in states]
    if (stages[0] and stages[0].keys() == stages[1].keys()
            and all(len(group) == len(s["stages"]) for group, s in zip(stages, states))):
        values = [delta(stages[0][k], stages[1][k], "accepted") for k in stages[0]]
        if None not in values:
            result["nr"] = sum(values)
    for output, key, counter in (("sr_present", "present_sr", "accepted"), ("sr_native_successes", "sr", "successes"),
                                 ("vsr", "video_sr", "accepted"), ("hdr", "hdr", "accepted")):
        observation = "hdr_status" if key == "hdr" else "status"
        if all((d.get("observations") or {}).get(observation, {}).get("ok") is True for d in (a, b)):
            result[output] = delta(a.get(key), b.get(key), counter)
    result["fg_generated_presents"] = delta((a.get("fg") or {}).get("nvidia_vfg"),
                                            (b.get("fg") or {}).get("nvidia_vfg"),
                                            "generated_presents_accepted", "presenter_generation")
    return result


def processing_snapshots(c, counters, hot):
    """Keep DEV observations at their query boundaries, outside per-segment metrics."""
    states = dev_states(c)
    if not states:
        return []
    snapshots = []

    def record(sample, point, event_index=None):
        for field, counter in (("present_sr", "sr_present"), ("video_sr", "vsr")):
            item = sample.get(field)
            if (not isinstance(item, dict) or item.get("state") != "active"
                    or type(item.get("accepted")) is not int or item["accepted"] <= 0
                    or (not hot and not counters[counter])):
                continue
            dimensions = {k: item.get(k) for k in ("input_width", "input_height", "output_width", "output_height")}
            if not all(type(n) is int and 0 < n < 2**31 for n in dimensions.values()):
                continue
            passes = {f"nr_{k}": item.get(k) for k in ("before", "after")}
            if not all(type(n) is int and n >= 0 for n in passes.values()):
                passes = {}
            snapshots.append(dict(point=point, after_event=event_index, stage=field,
                                  accepted_total=item["accepted"], **dimensions, **passes))

    for point in ("dev_before", "dev_after"):
        if point == "dev_after" and hot:
            for index, event in enumerate(c["hot_settings"]):
                # hot_ranges verified the command and its bounds. Only the
                # independent SR status readback contains actual processing data.
                readback = event.get("readback") or {}
                runtime = event.get("runtime") or {}
                if (readback.get("method") == "sr" and type(readback.get("value")) is type(event["value"])
                        and readback["value"] == event["value"]
                        and all(type(runtime.get(k)) is int and type(states[0].get(k)) is int
                                and type(states[1].get(k)) is int and states[0][k] <= runtime[k] <= states[1][k]
                                for k in ("configuration_generation", "config_epoch"))):
                    record(runtime, "hot_readback", index)
        item = c[point]
        if (item.get("observations") or {}).get("status", {}).get("ok") is True:
            record(item, point)
    return snapshots


def reflex_receipt(c, folder):
    receipt = read(folder / "reflex.json")
    summary = c.get("reflex") or {}
    s = c["session"]
    identity = dict(source_pid=s["source_pid"], source_window=s["source_window"], output_pid=s["processor_pid"],
                    output_window=s["output_window"], generation=s["generation"], display_epoch=c["display_epoch"])
    if (receipt.get("identity") != identity or receipt.get("qpc_frequency") != s["frequency"]
            or receipt.get("receipt_mismatches") != 0 or not summary.get("periods")
            or any(receipt.get(k) != summary.get(k) for k in ("periods", "counts", "receipt_mismatches"))):
        return None
    return receipt


def pcl(c, folder):
    receipt = reflex_receipt(c, folder)
    if not receipt:
        return None
    summary = c["reflex"]
    period = summary["periods"]["capture"]
    result = pick(period, "groups", "batches", "linked", "pings", "inputs")
    timing = quantiles(period.get("input_to_base"))
    result["input_to_base"] = timing if result["linked"] and result["linked"] == timing["n"] else None
    result["available"] = result["input_to_base"] is not None
    probe = summary.get("software_probe")
    if probe:
        if (probe != receipt.get("software_probe") or probe.get("kind") != "nvidia_pcl_software_probe"
                or probe.get("screen_basis") != "hardware_whole_refresh"):
            return None
        result["software_probe"] = {k: quantiles(probe["segments_ms"].get(k))
                                    for k in ("probe_to_source_remove", "source_remove_to_capture", "capture_to_marker8",
                                              "marker8_to_base", "first_generated_to_base")}
    return result


def resources(data):
    result = {"samples": data["n"]}
    for name in ("source", "processor"):
        cpu, gpu = data[name], data[name + "_gpu"]
        stats = {key: (cpu[key] or {}).get("min" if key in ("free_bytes", "largest_free_bytes") else "max")
                 for key in bridge_metrics.PROCESS}
        stats.update({key: (gpu[key] or {}).get("max") for key in bridge_metrics.GPU})
        result[name] = stats
    return result


WARMUP_SECONDS = 60
MEMORY_LINE = re.compile(rb'"type"\s*:\s*"(?:memory|session)"')
TREND_FIELDS = ("private_commit_bytes", "working_set_bytes", "free_bytes", "largest_free_bytes",
                "fragmentation_permille", "local_usage", "local_budget")


def memory_trend(path, session, capture):
    """Stream only DEV memory rows for the one session validated by reduce_bridge."""
    hz, origin = session["frequency"], session["session_qpc"]
    identity = tuple(session[key] for key in bridge_metrics.IDENTITY)
    previous, last_end = None, origin
    trend = dict(scope="diagnostic_session", warmup_seconds=WARMUP_SECONDS, samples=0, final_seconds=None,
                 first_seconds=None, last_seconds=None, max_gap_seconds=None, other_sessions=False,
                 capture_seconds=([(capture[k] - origin) / hz for k in ("start_qpc", "end_qpc")]
                                  if capture else None), source={}, processor={})
    # Don't decode per-frame events a second time or retain time series. The
    # producer emits a single unescaped "type" member on each JSONL line.
    header = False
    with path.open("rb") as stream:
        for line in stream:
            if not MEMORY_LINE.search(line):
                continue
            row = json.loads(line)
            if tuple(row[k] for k in bridge_metrics.IDENTITY) != identity:
                trend["other_sessions"] = True
                continue
            if row["type"] == "session":
                if header or row != session:
                    raise ValueError("changed session")
                header = True
                continue
            if row["type"] != "memory":
                continue
            begin, end = row["qpc"], row["end_qpc"]
            if (not header or trend["final_seconds"] is not None or begin < last_end or begin > end
                    or (previous is not None and begin <= previous) or type(row.get("final", False)) is not bool):
                raise ValueError("invalid memory sample interval")
            last_end = end
            seconds = (begin - origin) / hz
            # On exit the game may have already released its resources.
            if row.get("final"):
                trend["final_seconds"] = seconds
                continue
            if previous is None:
                trend["first_seconds"] = seconds
            else:
                trend["max_gap_seconds"] = max(trend["max_gap_seconds"] or 0, (begin - previous) / hz)
            trend["last_seconds"] = seconds
            trend["samples"] += 1
            previous = begin
            for role in ("source", "processor"):
                for key in TREND_FIELDS:
                    gpu = key in bridge_metrics.GPU
                    data = row.get(role + "_gpu" if gpu else role)
                    bit = (bridge_metrics.GPU if gpu else bridge_metrics.PROCESS)[key]
                    if not isinstance(data, dict) or type(data.get("valid")) is not int or data["valid"] < 0:
                        continue
                    value = data.get(key)
                    if (not (data["valid"] & bit) or type(value) is not int or value < 0
                            or value > (1000 if key == "fragmentation_permille" else 2**64 - 1)):
                        continue
                    stat = trend[role].setdefault(key, dict(n=0, first=value, first_seconds=seconds,
                                                           min=value, max=value, warm=None, warm_seconds=None,
                                                           warm_samples=0, delta=None, warm_delta=None))
                    stat.update(n=stat["n"] + 1, last=value, last_seconds=seconds,
                                min=min(stat["min"], value), max=max(stat["max"], value))
                    if stat["n"] > 1:
                        stat["delta"] = value - stat["first"]
                    if begin - origin >= WARMUP_SECONDS * hz:
                        if not stat["warm_samples"]:
                            stat.update(warm=value, warm_seconds=seconds)
                        else:
                            stat["warm_delta"] = value - stat["warm"]
                        stat["warm_samples"] += 1
    if not header:
        raise ValueError("missing session")
    return trend


def telemetry(c):
    data = c.get("telemetry")
    if not data:
        return None
    session = c["session"]
    identity = {k: session[k] for k in ("source_pid", "processor_pid", "generation", "session_qpc",
                                        "frequency", "luid_low", "luid_high")}
    identity.update(start_qpc=c["start_qpc"], end_qpc=c["end_qpc"], display_epoch=c["display_epoch"],
                    source_created=c["source"]["created"], processor_created=c["output"]["created"])
    if c.get("observe_rebind") is True:
        identity.update(display_epoch=None, steady_state=False)
    if (data.get("schema") != "nr-nexus-bridge-telemetry/1" or data.get("identity") != identity
            or data.get("gpu_scope") != "whole_adapter_nvml"):
        return None

    def readings(section, keys):
        result = {}
        for key in keys:
            stats = data.get(section, {}).get(key)
            result[key] = (pick(stats, "samples", "span_seconds", "span_fraction", "max_gap_seconds",
                                "mean", "p50", "p95", "peak") if stats else None)
        return result

    matched = data.get("gpu_status") == "matched" and bool(session["luid_low"] or session["luid_high"])
    return dict(cpu_percent_one_logical=readings("cpu_percent_one_logical", bridge_telemetry.CPU_FIELDS),
                gpu_matched=matched, whole_adapter=readings("gpu", bridge_telemetry.GPU_FIELDS) if matched else {})


def display(data):
    result = pick(data, "base", "generated", "unknown", "repeated", "displayed", "hardware_displays",
                  "unresolved", "discarded", "displayed_base_fps", "coverage_breaks",
                  "hardware_fps", "hardware_intervals", "hardware_base", "hardware_generated",
                  "hardware_repeated", "hardware_unknown")
    if data.get("receipts_available"):
        result["os_only"] = data["displayed"] - data["hardware_displays"]
        result["hardware_reason"] = data["clock_domains"]["hardware"]["nonrepeat"]["reason"]
        result["sdk_groups"] = {str(k): v for k, v in data["complete_sdk_groups"].items()}
        if data.get("source_to_hardware"):
            result["source_to_hardware"] = pick(data["source_to_hardware"], "n", "base", "unknown", "p50_ms", "p95_ms")
    result.update(basis=data.get("basis"), reason=data.get("reason"), cadence=data.get("cadence"),
                  available=data["available"])
    return result


def bind(c, owner, run, kind):
    s = c["session"]
    transfer_only = kind == "doom3" and c.get("ok") is False and "presentmon" not in c
    if ((c.get("ok") is not True and not transfer_only) or c.get("schema") != "nr-nexus-carrier-capture/1"
            or any(c[key]["pid"] != s[pid] or c[key]["hwnd"] != s[window]
                   for key, pid, window in (("source", "source_pid", "source_window"),
                                           ("output", "processor_pid", "output_window")))
            or not 0 < s["session_qpc"] <= c["start_qpc"] < c["end_qpc"] or not c["display_epoch"]):
        raise ValueError("capture identity")
    if kind != "pipeline":
        for key, target in (("source", "source"), ("carrier", "output")):
            if any(owner[key][k] != c[target][k] for k in ("pid", "created")):
                raise ValueError("process identity")
        if owner["carrier"]["generation"] != s["generation"]:
            raise ValueError("generation")
    if kind == "steam":
        stamp = read(run / "capture-complete.json")
        script = read(run / "capture-script-result.json")
        if (stamp.get("completed") is not True or stamp.get("pid") != s["source_pid"]
                or stamp.get("carrier_pid") != s["processor_pid"] or stamp.get("generation") != s["generation"]
                or script.get("pid") != s["source_pid"] or script.get("exit_code") != 0):
            raise ValueError("capture incomplete")
    return {**{key: s[key] for key in bridge_metrics.IDENTITY}, "start_qpc": c["start_qpc"],
            "end_qpc": c["end_qpc"], "chain": None if transfer_only else c["presentmon"]["chain"]}


def measurements(m):
    return dict(source=m["retained_sources"], callback_fps=m["source_callback_fps"], client_size=m["client_size"],
                skipped=m["skipped_source_sequences"], resources=resources(m["resources"]),
                timings={key: quantiles(m["timings"][key]) for key in STAGES},
                acquire_wait=m["timings"].get("acquire_wait"), display=display(m["display"]))


def hot_ranges(c, full):
    # Exclude the entire request/readback gap. A committed setting is not a
    # guarantee that the corresponding model has warmed up or displayed a frame.
    if (c.get("sample_kind") != "hot_transitions" or c.get("steady_state") is not False
            or not c.get("hot_settings") or not full["diagnostics_complete"]):
        raise ValueError("hot capture identity")
    settings, start, prior = [], c["start_qpc"], None
    for event in c["hot_settings"]:
        reply = event["receipt"]
        if (not start <= event["sent_qpc"] <= event["receipt_qpc"] <= event["readback_qpc"] < c["end_qpc"]
                or not event["request_id"] or reply["id"] != event["request_id"] or reply["ok"] is not True
                or reply["status"] not in ("applied", "unchanged") or type(event["value"]) not in (bool, int)
                or type(reply["value"]) is not type(event["value"]) or reply["value"] != event["value"]):
            raise ValueError("hot command")
        key = event["key"] if event["key"] in HOT_METHODS else None
        changes = reply.get("changes")
        if key and changes and (not isinstance(changes, dict) or changes.get(key) != event["value"]):
            raise ValueError("hot receipt key or value")
        settings.append((start, event["sent_qpc"], prior))
        readback = event.get("readback") or {}
        method = HOT_METHODS.get(key)
        independent = (method and method != "receipt" and readback.get("method") == method
                       and type(readback.get("value")) is type(event["value"]) and readback["value"] == event["value"])
        prior = dict(key=key, value=event["value"] if key else None, status=reply["status"],
                     evidence=method if independent else "receipt",
                     receipt_to_readback_ms=(event["readback_qpc"] - event["receipt_qpc"]) * 1000 / c["session"]["frequency"])
        start = event["readback_qpc"]
    settings.append((start, c["end_qpc"], prior))

    # Bind every visible interval to the independently validated JSONL handoff.
    # Hidden warmup frames and the source-owned interval have no Carrier metrics.
    epoch, begin = c["display_epoch"], c["start_qpc"]
    spans = []
    atomic = full.get("atomic_rebinds", [])
    if atomic:
        recorded = c.get("output_rebinds", [])
        if full.get("output_handoffs") or len(recorded) != len(atomic):
            raise ValueError("unbound atomic rebuild")
        for edge, receipt in zip(atomic, recorded):
            bridge_metrics.validate_output(c["session"], receipt)
            if (receipt.get("schema") != 1 or receipt.get("type") != "output" or "phase" in receipt
                    or any(receipt[k] != v for k, v in edge.items())
                    or edge["display_epoch"] != epoch + 1 or not begin < edge["qpc"] < c["end_qpc"]):
                raise ValueError("atomic rebuild mismatch")
            spans.append((epoch, begin, edge["qpc"]))
            epoch, begin = edge["display_epoch"], edge["qpc"]
    for edge in full.get("output_handoffs", []):
        if edge["source_epoch"] != epoch + 1 or edge["source_qpc"] <= begin:
            raise ValueError("handoff order")
        spans.append((epoch, begin, edge["source_qpc"]))
        epoch, begin = edge["visible_epoch"], edge["visible_qpc"]
    spans.append((epoch, begin, c["end_qpc"]))
    if epoch != c.get("final_display_epoch", c["display_epoch"]):
        raise ValueError("final display epoch")
    pm = c["presentmon"]
    parts = pm.get("segments", [dict(display_epoch=c["display_epoch"], start_qpc=c["start_qpc"],
                                     end_qpc=c["end_qpc"], chain=pm["chain"], available=True)])
    if len(parts) != len(spans):
        raise ValueError("unbound hot output")
    intervals = iter(c["hot_intervals"])
    for index, ((epoch, begin, end), part) in enumerate(zip(spans, parts)):
        if (part["display_epoch"], part["start_qpc"], part["end_qpc"]) != (epoch, begin, end):
            raise ValueError("unbound hot epoch")
        if part["available"] is not True or not part["chain"]:
            raise ValueError("missing hot chain")
        for i, (start, stop, command) in enumerate(settings):
            lo, hi = max(start, begin), min(stop, end)
            if lo >= hi:
                continue
            t = next(intervals, None)
            if (not t or t.get("display_epoch", c["display_epoch"]) != epoch or t["start_qpc"] != lo
                    or t["end_qpc"] != hi or t["after_event"] != (i - 1 if i else None)
                    or t.get("steady_state") is not False):
                raise ValueError("hot interval")
            # The visible event itself belongs to the rebuild. Only the open
            # interval following that QPC can own a new presentation chain.
            yield dict(start_qpc=max(lo, begin + int(index > 0)), end_qpc=hi, chain=part["chain"]), t, epoch, command
    if next(intervals, None) is not None:
        raise ValueError("extra hot interval")


def hot_segments(c, full, diagnostics, wires, filters):
    rows = []
    for bounds, t, epoch, command in hot_ranges(c, full):
        m, = bridge_metrics.reduce_bridge(diagnostics, wires, **{**filters, **bounds})["sessions"]
        if (m["session"] != c["session"] or not m["diagnostics_complete"] or m["active_frames"] != t["source_frames"]
                or any(x["display_epoch"] != epoch for x in m["output_intervals"])):
            raise ValueError("hot diagnostics")
        data = measurements(m)
        if m["display"].get("receipts_available") and m["display"]["chain"] != bounds["chain"]:
            raise ValueError("wrong hot chain")
        if m["display"].get("receipts_available") and len(m["output_intervals"]) == 1:
            interval, = m["output_intervals"]
            hz = c["session"]["frequency"]
            data["display_trim_ms"] = dict(start=(interval["first_submit_qpc"] - t["start_qpc"]) * 1000 / hz,
                                           end=(t["end_qpc"] - interval["last_present_return_qpc"]) * 1000 / hz)
        rows.append(dict(display_epoch=epoch, after_event=t["after_event"], setting=command, steady_state=False,
                         seconds=(bounds["end_qpc"] - bounds["start_qpc"]) / c["session"]["frequency"], **data))
    if not rows:
        raise ValueError("no usable hot interval")
    return rows


def frayxel_switches(c, folder, full):
    # The FXRT trace counts GPU-retired groups by source record QPC. Its last
    # bound is the final Present return, not the capture timer or a PM scan.
    receipt = reflex_receipt(c, folder)
    trace = (receipt or {}).get("frayxel")
    intervals = full["output_intervals"]
    if (not trace or trace != c["reflex"]["frayxel"] or trace.get("available") is not True
            or type(trace.get("verified_groups")) is not int or trace["verified_groups"] <= 0
            or len(intervals) != 1 or intervals[0]["display_epoch"] != c["display_epoch"]):
        return None
    events = c["hot_settings"]
    switches = trace.get("hot_settings")
    indices = [i for i, e in enumerate(events) if e["key"] == frayxel_trace.HUD_KEY]
    if not isinstance(switches, list) or len(switches) != len(indices):
        return None
    result = {}
    for index, switch in zip(indices, switches):
        event = events[index]
        stop = events[index + 1]["sent_qpc"] if index + 1 < len(events) else c["end_qpc"]
        model = ((event.get("runtime") or {}).get("streamline") or {}).get("installed_model")
        groups = switch.get("observed_groups")
        if (type(event["value"]) is not int or event["value"] not in (0, 1)
                or (event.get("readback") or {}).get("method") != "receipt"
                or type(switch.get("requested")) is not int or switch["requested"] != event["value"]
                or type(model) is not int or model != 3 or switch.get("model") != model
                or switch.get("receipt_qpc") != event["receipt_qpc"]
                or switch.get("end_qpc") != min(stop, intervals[0]["last_present_return_qpc"])
                or not intervals[0]["first_submit_qpc"] <= event["receipt_qpc"] < switch["end_qpc"]
                or type(groups) is not int or groups < 0):
            return None
        result[index] = groups
    return result if sum(result.values()) <= trace["verified_groups"] else None


def summarize(label, directory):
    if not LABEL.fullmatch(label):
        raise ValueError("Use a short, non-private run label")
    row = dict(label=label, kind=None, capture=False, issues=[], accepted=accepted({}), pcl=None)
    issues = row["issues"]
    root = run = Path(directory)
    step = "layout"
    try:
        if run.parent.name == "game-test" and (run.parent.parent / "bridge-inputs.json").is_file():
            root = run.parent.parent
        if (root / "bridge-inputs.json").is_file():
            kind = "steam"
            run = protected_trial(root, read(root / "bridge-deployment.json"),
                                  selected=None if root == run else run)
            inputs = read(root / "bridge-inputs.json")
        else:
            inputs = read(root / "inputs.json")
            if isinstance(inputs, list) and (run / "request.json").is_file():
                kind = "pipeline"
                args = read(root / "request.json").get("arguments", [])
                api = args[args.index("--api") + 1] if "--api" in args else None
                if api in ("dx9", "dx9ex", "dx9on12", "dx10", "dx10.1", "dx11", "dx12", "gl", "vk"):
                    row["requested_api"] = api
            elif isinstance(inputs, dict) and "demo" in inputs and "source" in inputs:
                kind = "xonotic"
                benchmark = read(run / "result.json").get("benchmark")
                row["timedemo"] = pick(benchmark, "median_timedemo_fps", "aggregate_timedemo_fps")
            elif (isinstance(inputs, dict) and inputs.get("aumid") == DOOM_AUMID
                  and isinstance(inputs.get("bridge"), dict) and not inputs.get("reshade_only")):
                kind = "doom3"
                row["game"] = "DOOM 3 (Xbox)"
            elif isinstance(inputs, dict) and "legacy" in inputs.get("request", {}):
                kind = "legacy"
            else:
                raise ValueError("Unknown run")
        row["kind"] = kind
        step = "protection"
        row["protection"] = state = protection(root, run, kind, inputs)
        if kind == "steam" and inputs.get("game") in STEAM_GAMES:
            row["game"] = inputs["game"]
        if kind == "doom3" and not state["runner"]:
            issues.append("runner_unverified")
        if (state["lifecycle"] in ("Failed", "Cancelled") or state["runner"] == "failed"
                or state["exit"] in ("owned_process_terminated", "game_reported_crash", "unexpected_exit",
                                     "source_quit_failed", "source_close_failed")
                or state.get("exit_error") or any(state.get(k) is False for k in
                    ("guard", "restored", "inventory_empty", "carrier_exited", "sample_completed", "close_status_accepted"))):
            issues.append("run_failed")
        step = "candidate"
        if kind == "doom3":
            links = inputs["bridge"]["links"]
            hashes = candidate([dict(path=x["relative"], sha256=x["sha256"]) for x in links])
        else:
            hashes = candidate(inputs)
        row["candidate"] = hashes
        if not {"frontend", "carrier", "addon"} <= hashes.keys():
            issues.append("incomplete_candidate")
        owner = read(run / "carrier-process.json")
        if kind != "pipeline":
            module = read(run / "loaded-module.json")
            row["frontend_verified"] = bool(module and module["pid"] == owner["source"]["pid"]
                                            and module["sha256"].lower() == hashes.get("frontend"))
            if not row["frontend_verified"]:
                issues.append("frontend_unverified")
        folder = run / ("capture" if kind == "pipeline" else "carrier-capture")
        trace = Path("NR-Nexus-Carrier/NR-Nexus-Bridge.jsonl")
        diagnostics = (run / "final-logs" / trace) if kind == "steam" else root / trace
        if kind == "legacy":
            step = "legacy_identity"
            diagnostics = legacy_layout(root, inputs, owner) / trace
            request = inputs["request"]
            row.update(requested_api=request["legacy"], adapter=request["adapter"],
                       upgrade_d3d9_requested=request.get("upgrade_d3d9") is True)
            if not row["protection"]["close_status_accepted"] or not row["protection"]["sample_completed"]:
                issues.append("legacy_incomplete")
        step = "capture"
        c = read(folder / "capture.json")
        if kind == "doom3":
            step = "doom3_identity"
            doom_binding(root, inputs, owner, c)
            row["package_verified"] = True
            step = "capture"
        filters, wires = {}, []
        if c:
            filters = bind(c, owner, run, kind)
            wire = folder / "presentmon.npm1"
            if kind == "doom3" and not c["ok"]:
                issues.append("transfer_only")
            elif (wire.is_file()
                    and hashlib.sha256(wire.read_bytes()).hexdigest() == c["presentmon"].get("sha256")):
                wires.append(wire)
            else:
                issues.append("missing_or_changed_wire")
        else:
            issues.append("no_capture")
            if kind != "pipeline":
                filters.update(source_pid=owner["source"]["pid"], processor_pid=owner["carrier"]["pid"],
                               generation=owner["carrier"]["generation"])
        step = "diagnostics"
        hot = (any(k in c for k in ("hot_settings", "hot_intervals", "output_rebinds"))
               or bool(c.get("presentmon", {}).get("segments")))
        before = diagnostics.stat()
        reduced = bridge_metrics.reduce_bridge(diagnostics, () if hot else wires, **filters)
        m, = reduced["sessions"]
        s = m["session"]
        if c and (c["session"] != s or c["source_frames"] != m["active_frames"]
                  or (not hot and any(x["display_epoch"] != c["display_epoch"] for x in m["output_intervals"]))):
            raise ValueError("capture/diagnostics mismatch")
        if kind == "legacy" and (API.get(s["api"]) != LEGACY_OUTPUTS[request["api"]]
                                 or s["source_bits"] != inputs["source"]["bits"] or s["source_window"] != owner["source"]["hwnd"]):
            raise ValueError("legacy session mismatch")
        if not m["diagnostics_complete"]:
            issues.append("incomplete_diagnostics")
        row.update(api=API.get(s["api"]),
                   route=pick(s, "source_bits", "wire_version", "width", "height", "output_width", "output_height",
                              "format", "color", "generation", "frequency"),
                   laa=s.get("laa") if type(s.get("laa")) is bool else None)
        if hot:
            step = "hot_segments"
            segments = hot_segments(c, m, diagnostics, wires, filters)
            row.update(scope="hot_transitions", steady_state=False, segments=segments)
            if any(not seg["display"].get("basis") for seg in segments):
                issues.append("display_unverified")
        else:
            if c and (m["display"].get("chain") != filters["chain"] or not m["display"].get("receipts_available")):
                issues.append("display_unverified")
            scope = "transfer" if "transfer_only" in issues else ("capture" if c else "session")
            row.update(scope=scope, **measurements(m))
        row["capture"] = bool(c) and "transfer_only" not in issues
        if c:
            step = "counter_receipts"
            row["seconds"] = (c["end_qpc"] - c["start_qpc"]) / s["frequency"]
            if not hot:
                row["accepted"] = accepted(c)
            row["processing_snapshots"] = processing_snapshots(c, row["accepted"], hot)
            if row["accepted"]["hdr"]:
                row["hdr"] = pick(c["dev_after"]["hdr"], "input_format", "output_format", "output", "backend")
            step = "pcl"
            if not hot and wires and "display_unverified" not in issues:
                row["pcl"] = pcl(c, folder)
                if c.get("reflex") and not row["pcl"]:
                    issues.append("pcl_unverified")
            if (hot and (c.get("reflex") or {}).get("frayxel")
                    and any(e["key"] == frayxel_trace.HUD_KEY for e in c["hot_settings"])):
                step = "frayxel_unverified"
                switches = frayxel_switches(c, folder, m)
                if not switches:
                    issues.append(step)
                else:
                    for seg in segments:
                        if seg["after_event"] in switches:
                            seg["setting"]["frayxel_verified_groups"] = switches[seg["after_event"]]
            step = "telemetry"
            row["telemetry"] = telemetry(c)
            if c.get("telemetry") and not row["telemetry"]:
                issues.append("telemetry_unverified")
        step = "memory_trend"
        trend = memory_trend(diagnostics, s, c)
        after = diagnostics.stat()
        if (before.st_ino, before.st_size, before.st_mtime_ns) != (after.st_ino, after.st_size, after.st_mtime_ns):
            raise ValueError("diagnostics changed")
        row["memory_trend"] = trend
    except (OSError, ValueError, KeyError, TypeError, IndexError, OverflowError, AttributeError):
        # Exception text may include absolute paths or raw JSON fragments.
        issues.append(step)
    return row


def fmt(value):
    if value is None:
        return "—"
    if isinstance(value, bool):
        return "是" if value else "否"
    return f"{value:.2f}" if isinstance(value, float) else str(value)


def cells(*values):
    return " / ".join(map(fmt, values))


def markdown(rows):
    lines = ["# Carrier 本地采集对照", "",
             "逐轮列示。破折号表示未测或证据不足。源帧按已接收的有效帧统计，低帧率需至少 100 个间隔。"
             "H 是硬件整刷新，O 是仅有 OS 时间的显示。混合样本统一使用 OS 时钟，时钟冲突时保留计数。", ""]

    def table(name, headings, values, labels=None):
        lines.extend(["## " + name, "", "| 轮次 | " + " | ".join(headings) + " |",
                      "|" + " --- |" * (len(headings) + 1)])
        for label, values_row in zip(labels if labels is not None else (r["label"] for r in rows), values):
            lines.append("| " + label + " | " + " | ".join(map(fmt, values_row)) + " |")
        lines.append("")

    status, routes, fps, counts, timings, memory, identities, utilization = [], [], [], [], [], [], [], []
    labels, waits = [], []
    clients, snapshots, snapshot_labels = [], [], []
    transitions, transition_labels = [], []
    for r in rows:
        p, s = r.get("protection", {}), r.get("route", {})
        kind = {"pipeline": "合成", "steam": "Steam", "xonotic": "Xonotic", "legacy": "旧游戏"}.get(r["kind"])
        status.append([r.get("game", kind), p.get("lifecycle"), p.get("runner"), r["capture"], p.get("exit"),
                       p.get("exit_code"), p.get("expected_exit_code"), p.get("exit_error"),
                       p.get("close_status_accepted"), p.get("guard"), p.get("restored"),
                       p.get("inventory_empty", p.get("carrier_exited")),
                       ", ".join(r["issues"]) or r.get("display", {}).get("reason")])
        size = lambda prefix: "×".join(fmt(s.get(prefix + k)) for k in ("width", "height"))
        routes.append([r.get("api"), r.get("requested_api"), r.get("adapter"), r.get("upgrade_d3d9_requested"),
                       s.get("source_bits"), r.get("laa"),
                       size(""), size("output_"), s.get("format"), r.get("hdr", {}).get("output_format"),
                       r.get("scope"), r.get("seconds")])
        for snap in r.get("processing_snapshots", []):
            when = {"dev_before": "采集前", "dev_after": "采集后"}.get(snap["point"])
            if when is None:
                when = f"第 {snap['after_event'] + 1} 次切换读回"
            snapshot_labels.append(r["label"])
            snapshots.append([when, "Present SR" if snap["stage"] == "present_sr" else "VSR",
                              f"{snap['input_width']}×{snap['input_height']}",
                              f"{snap['output_width']}×{snap['output_height']}",
                              cells(snap.get("nr_before"), snap.get("nr_after")), snap["accepted_total"]])
        candidate = r.get("candidate", {})
        source_host = "host_x64" if s.get("source_bits") == 64 else "host_x86"
        identities.append([(candidate.get(k) or "—")[:12]
                           for k in (source_host if source_host in candidate else "source_proxy",
                                     "host_x64" if "host_x64" in candidate else "carrier_proxy",
                                     "frontend", "carrier", "addon", "temporal", "monitor")])
        sample = r.get("telemetry") or {}
        cpu, board = sample.get("cpu_percent_one_logical", {}), sample.get("whole_adapter", {})
        utilization.append([cells(*((data.get(key) or {}).get(k) for k in ("mean", "p95", "samples", "span_fraction")))
                            for data, names in ((cpu, bridge_telemetry.CPU_FIELDS), (board, bridge_telemetry.GPU_FIELDS))
                            for key in names])
    for parent in rows:
        for r in parent.get("segments", [parent]):
            label = parent["label"] + ("（失败）" if "run_failed" in parent["issues"] else "")
            if "display_epoch" in r:
                event = r["after_event"]
                setting = r["setting"] or {}
                change = "初始"
                if event is not None:
                    name = f"{setting['key']}={fmt(setting['value'])}" if setting["key"] else "未识别设置"
                    change = f"{event + 1}. {name}"
                label += f" E{r['display_epoch']} {change}"
                trim = r.get("display_trim_ms", {})
                transition_labels.append(label)
                transitions.append([setting.get("status"), "仅回执" if setting.get("evidence") == "receipt"
                                    else setting.get("evidence"), setting.get("receipt_to_readback_ms"),
                                    cells(trim.get("start"), trim.get("end")), setting.get("frayxel_verified_groups")])
            labels.append(label)
            client = r.get("client_size", {})
            sizes = client.get("sizes", [])
            seen = [f"{s['width']}×{s['height']}（{s['frames']}）" for s in sizes[:6]]
            if len(sizes) > 6:
                seen.append(f"共 {len(sizes)} 种，详见 JSON")
            clients.append(["、".join(seen) or None, cells(client.get("samples"), client.get("missing")),
                            cells(client.get("changes"), client.get("comparisons"))])
            append_metrics(r, fps, counts, timings, waits, memory)
    table("执行与保护", ["类型", "整轮记录", "Runner", "采集", "退出", "退出码", "预期码", "退出异常",
                       "收尾接受", "保护核验", "恢复", "进程退出核验", "证据缺口"], status)
    lines.extend(["整轮记录来自原始生命周期。采集成功或保护恢复成功均不能推定整轮通过。"
                  "旧游戏的恢复列确认显示状态，Steam 确认临时部署恢复。", ""])
    if any(r["kind"] == "doom3" for r in rows):
        lines.extend(["DOOM 3 的恢复列核对配置和临时部署回执。transfer 仅确认源帧传输，缺少可归因显示链。"
                      "受保护终止仍判整轮失败。", ""])
    table("路由", ["接入 API", "请求变体", "转换器", "请求升级 9Ex", "位数", "LAA",
                 "源共享纹理", "Carrier 应用交换链", "共享 DXGI 格式", "HDR 输出格式", "范围", "秒"], routes)
    table("可见帧的客户区尺寸", ["宽×高（帧数）", "有效帧 / 缺测帧", "尺寸变化 / 可比较间隔"], clients, labels)
    lines.extend(["应用交换链是 Carrier 接收源画面的交换链。客户区取有效可见帧绑定的窗口目标，"
                  "仅比较同一连续可见段的相邻有效尺寸。两者均不能确定物理送显缓冲区的尺寸。", ""])
    if snapshots:
        table("超分处理快照", ["查询时点", "处理方式", "处理输入", "处理输出", "处理前 / 后 NR 遍数",
                             "累计接受次数"], snapshots, snapshot_labels)
        lines.extend(["仅列出 DEV 实际报告为活动的处理快照。前后遍数指在超分之前和之后执行的 NR 处理。"
                      "累计值只到该次查询，不是单段增量，也不确认 GPU 完成或显示。"
                      "热切命令与读回之间可能已有画面变化，快照不代表整个分段。", ""])
    if transitions:
        table("热切命令与显示边界", ["命令状态", "设置证据", "回执到查询结束 ms", "显示首 / 尾裁切 ms",
                                  "Frayxel HUD 符合请求的 SDK 组"], transitions, transition_labels)
        lines.extend(["E 代表可见输出代次。仅回执表示缺少独立设置读回。分段排除命令在途与隐藏交棒，"
                      "显示再按段内首帧提交和末帧 Present 返回裁切。段内可能含预热或排队尾帧，短段不作为稳态性能。", ""])
        if any(t[-1] is not None for t in transitions):
            lines.extend(["HUD 列按 SDK 源批次记录时间统计，从命令回执到下一命令或末帧 Present 返回，"
                          "计入 GPU 完成、HUD 应用值与请求一致且独立排帧确认的组。"
                          "显示完整组另按段内提交与上屏回执统计，两列之差不能作为丢帧数。", ""])
    table("节奏（FPS / 1% Low / P95 ms）", ["秒", "接收源", "源回调 FPS", "跳号", "显示时钟", "显示",
                                      "H / O", "H 非重复 FPS", "H 的 B / G / R / U", "B / G / R / U",
                                      "显示 B FPS", "Timedemo 中位 FPS"], fps, labels)
    lines.extend(["混合时“显示”和“显示 B FPS”使用统一的 OS 时间戳，不能直接当作硬件整刷新率。"
                  "H 非重复 FPS 只用同一可见段内"
                  "的硬件整刷新时间，排除明确标记的重复帧，跨段不连算。混合时仅反映 H 采样覆盖，"
                  "不推算 O 是否整刷新。H 角色计数包含重复帧，U 保留为未标记。", ""])
    table("DEV 前后计数差与独立上屏证据", ["NR", "Present SR", "原生 SR 成功", "VSR", "HDR", "VFG 生成提交",
                                      "SDK 完整组", "Reflex 组", "PCL 样本", "输入到 B P50 / P95 ms"], counts, labels)
    lines.extend(["计数差覆盖采集前后两次查询，可能包含边界外的帧。成功调用、GPU 完成与物理显示各自独立。"
                  "PCL 为软件探针到基础帧整刷新，不能换算成鼠标按键到面板发光的时间。", ""])
    table("各阶段 P50 / P95（ms）", [*STAGES.values(), "源采集到 H", "配对样本 B / U"], timings, labels)
    lines.extend(["源采集到 H 仅统计同一可见区间内与单次 Present 唯一配对的硬件整刷新。"
                  "B、G、R、U 分别是基础、生成、重复和未标记。Present 返回与上屏分别计量。", ""])
    if any(part.get("acquire_wait") for row in rows for part in row.get("segments", [row])):
        table("发布至接收的等待分解（P50 / P95 ms）", ["输出较迟 / 源 GPU 较迟 / 未知", "发布到最后前提",
              "最后前提到接收", "源就绪下界", "源就绪上界", "复制可复用为最后前提的次数"], waits, labels)
        lines.extend(["等待包括排帧。就绪上下界来自独立 Fence 观测，不能直接计为 GPU 阻塞耗时。", ""])
    if any(r.get("telemetry") for r in rows):
        table("整轮采集窗口的 CPU 与整卡指标（均值 / P95 / 样本数 / 首末样本跨度占比）",
              ["源 CPU %", "处理 CPU %", "整卡 W", "整卡利用率 %", "图形 MHz", "显存 MHz"], utilization)
        lines.extend(["单个逻辑处理器满载为 100%。整卡读数包含其他进程的负载。热切各段不分摊整轮统计。"
                      "Ampere（GA100 除外）及更新显卡的 NVML 功率为约一秒滑动平均，相邻样本可能重叠。", ""])
    table("采样峰值及可用空间低点（MiB）", ["采样数", "源 Commit / 工作集 / 显存 / 预算 / 空闲低点 / 最大块低点",
                                     "处理 Commit / 工作集 / 显存 / 预算 / 空闲低点 / 最大块低点"], memory, labels)
    if any(r.get("memory_trend", {}).get("samples") for r in rows):
        lines.extend(["上表按采集窗口或热切分段统计。缺少采集记录时使用所选会话。", ""])
        coverage, trends, roles = [], [], []
        for r in rows:
            t = r.get("memory_trend", {})
            coverage.append([t.get("samples"), cells(t.get("first_seconds"), t.get("last_seconds")),
                             t.get("max_gap_seconds"), t.get("final_seconds"),
                             cells(*(t.get("capture_seconds") or (None, None))), t.get("other_sessions")])
            for role, label in (("source", "源"), ("processor", "Carrier")):
                fields = t.get(role, {})
                if not fields:
                    continue
                roles.append(r["label"] + " " + label)
                values = []
                for key in TREND_FIELDS:
                    stat = fields.get(key, {})
                    divisor = 1 if key == "fragmentation_permille" else 1048576
                    values.append(cells(*(stat[k] / divisor if stat.get(k) is not None else None
                                          for k in ("first", "warm", "last", "warm_delta"))))
                trends.append(values)
        table("DEV 会话内存采样范围（相对会话开始，秒）",
              ["常规样本", "首 / 末", "最大间隔", "退出采样", "PM 窗口起 / 止", "另有会话"], coverage)
        table("DEV 会话内存趋势（首值 / 热身后 / 末值 / 热身后增量）",
              ["私有 Commit", "工作集", "空闲地址空间", "最大连续空闲块", "碎片率 ‰", "本地显存", "显存预算"], trends, roles)
        lines.extend(["趋势按同一进程组合、资源代际和会话统计，不受 PM 采集窗口限制。退出采样单列，热切不分摊。"
                      f"按指标取首末有效值，热身后取第 {WARMUP_SECONDS} 秒起首个有效值，至少两个热身后样本才计算增量。"
                      "除碎片率及其千分点变化外，单位为 MiB。显存按进程计。增长本身不能判定泄漏。", ""])
    table("候选 SHA-256 前 12 位", ["源宿主", "处理宿主", "前端", "Carrier", "插件", "Temporal", "监视器"], identities)
    return "\n".join(lines)


def append_metrics(r, fps, counts, timings, waits, memory):
    d = r.get("display", {})
    rate = lambda k: cells(*(k.get(v) for v in ("fps", "one_percent_low", "p95_ms")))
    fps.append([r.get("seconds"), rate(r.get("source", {})), r.get("callback_fps"), r.get("skipped"), d.get("basis"),
                rate(d.get("cadence") or {}), cells(d.get("hardware_displays"), d.get("os_only")),
                d.get("hardware_fps"),
                cells(*(d.get("hardware_" + k) for k in ("base", "generated", "repeated", "unknown"))),
                cells(*(d.get(k) for k in ("base", "generated", "repeated", "unknown"))),
                d.get("displayed_base_fps"), r.get("timedemo", {}).get("median_timedemo_fps")])
    latency = r.get("pcl") or {}
    pair = lambda v: cells((v or {}).get("p50_ms"), (v or {}).get("p95_ms"))
    counts.append([*r.get("accepted", accepted({})).values(), sum(d["sdk_groups"].values()) if "sdk_groups" in d else None,
                   latency.get("groups"), latency.get("linked"), pair(latency.get("input_to_base"))])
    linked = d.get("source_to_hardware", {})
    timings.append([pair(r.get("timings", {}).get(key)) for key in STAGES]
                   + [pair(linked), cells(linked.get("base"), linked.get("unknown"))])
    wait = r.get("acquire_wait") or {}
    waits.append([cells(*(wait.get("classification", {}).get(k) for k in ("output", "source_gpu", "unknown"))),
                  *(pair(wait.get(k)) for k in ("post_to_gate", "gate_to_acquire",
                                               "source_ready_lower_bound", "source_ready_upper_bound")),
                  wait.get("latest_gate", {}).get("copy_reusable")])
    resources_row = r.get("resources", {})
    memory.append([resources_row.get("samples"), *[
        cells(*(n / 1048576 if n is not None else None
                for k in ("private_commit_bytes", "working_set_bytes", "local_usage", "local_budget",
                          "free_bytes", "largest_free_bytes") for n in (resources_row.get(role, {}).get(k),)))
        for role in ("source", "processor")]])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--run", action="append", required=True, metavar="LABEL=DIRECTORY")
    parser.add_argument("--json", type=Path)
    parser.add_argument("--markdown", type=Path)
    args = parser.parse_args()
    runs = {}
    for entry in args.run:
        name, _, path = entry.partition("=")
        if not LABEL.fullmatch(name) or name in runs or not path:
            parser.error("Expected unique, short run labels and explicit directories")
        runs[name] = Path(path)
    rows = [summarize(label, path) for label, path in runs.items()]
    if args.json:
        with args.json.open("x", encoding="utf-8") as output:
            json.dump(dict(schema="nr-nexus-bridge-summary/1", runs=rows), output,
                      ensure_ascii=False, indent=2, allow_nan=False)
    if args.markdown:
        with args.markdown.open("x", encoding="utf-8") as output:
            output.write(markdown(rows))
    elif not args.json:
        print(markdown(rows))


if __name__ == "__main__":
    main()
