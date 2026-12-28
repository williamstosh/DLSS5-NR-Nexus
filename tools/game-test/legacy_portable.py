"""Bounded smoke test for reviewed, unpacked x86 games in the private legacy fixture tree."""
import argparse
from contextlib import ExitStack
import ctypes as ct
from ctypes import wintypes as wt
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import time

import carrier_guard
import desktop
import guard
import normal_process
import runner
import carrier_capture
import xonotic as bridge

ROOT = runner.ROOT
GAMES = ROOT / "tmp/cross-api/legacy/games"
PROFILES = {"doukutsu.exe": {"ddraw"}, "lfs.exe": {"dx8", "dx8.1"},
            "turok3dfxdemo.exe": {"glide2"}, "unrealtournament.exe": {"glide2", "dx7"},
            "tomb2.exe": {"dx2"}, "tomb4.exe": {"dx6"}}
HOST = {"dx9": "d3d9.dll", "dx11": "dxgi.dll", "dx12": "dxgi.dll", "vk": "ReShade32.dll"}
BLOCKED = {"d3d8.dll", "d3d9.dll", "ddraw.dll", "d3dimm.dll", "glide2x.dll", "glide3x.dll",
           "dxgi.dll", "d3d11.dll", "d3d12.dll", "vulkan-1.dll", "reshade32.dll", "reshade.ini",
           "reshade.log", "reshade32.json", "dxvk.conf", "dgvoodoo.conf", "nr-nexus-carrier"}
UT348_EXE = "99926741f08b1687278d11467c5731518721339daf31fe2afe9fe9c210e125b0"
UT348_USER = "061ea0a4630b05af65cb5777ee6dcda0ea79afeb7f74401c2c97713564466156"
UT_VIEWPORT = "UnrealTournamentUnrealWWindowsViewportWindow"


def game_paths(request):
    exe = Path(os.path.abspath(ROOT / request["exe"]))
    root = Path(os.path.abspath(ROOT / request["root"])) if request["root"] else exe.parent
    if (GAMES not in root.parents or root not in exe.parents or root.drive.casefold() != "d:"
            or request["legacy"] not in PROFILES.get(exe.name.casefold(), ())):
        raise ValueError("Expected a reviewed game and API under tmp/cross-api/legacy/games/<fixture>")
    return guard._plain_path(root), guard._plain_path(exe, file=True)


def game_inputs(root, exe, mutable):
    writable = {Path(name) for name in mutable}
    pending = [root]
    while pending:
        directory = pending.pop()
        for child in sorted(directory.iterdir()):
            path = guard._plain_path(child)
            if path.parent == exe.parent and (path.name.casefold() in BLOCKED or
                                              path.suffix.lower().startswith(".addon")):
                raise ValueError(f"Existing proxy or bridge input in the unpacked fixture: {path.name}")
            if path.is_dir():
                pending.append(path)
                continue
            relative = path.relative_to(root)
            suffix = path.suffix.lower()
            copy = suffix in {".ini", ".cfg", ".conf"} or relative in writable
            if copy and suffix not in {".ini", ".cfg", ".conf", ".dat", ".opt", ".plr", ".sav", ".txt"}:
                raise ValueError(f"Not a writable game configuration: {relative}")
            writable.discard(relative)
            yield dict(relative=str(Path("game") / relative), source=str(guard._plain_path(path, file=True)),
                       sha256=runner.sha(path), role="config" if copy else "asset")
    if writable:
        raise ValueError(f"Missing mutable configuration: {writable}")


def bridge_inputs(req, base, plan):
    candidate = bridge.project_path(ROOT / req["candidate"])
    stage = bridge.project_path(ROOT / req["stage"]) if req["stage"] else ROOT / ".local/reshade-bridge"
    carrier = bridge.project_path(ROOT / req["official_carrier"]) if req.get("official_carrier") else None
    files = {Path(i["relative"]): i for i in bridge.candidate_links(candidate, 32, True, stage, carrier)}
    plan["bridge"] = bridge.verified_bridge(candidate, files, 32, bool(req["seconds"]))
    if req["seconds"] and bridge.PROCESSOR.parent / carrier_capture.MONITOR not in files:
        raise ValueError("Capture requires the x64 PresentMon helper")
    source = files.pop(Path("opengl32.dll"))
    for host, bits in ((source, 32), (files[bridge.PROCESSOR.parent / "dxgi.dll"], 64)):
        plan["hosts"].append(bridge.verified_host(host["source"], bits, host["sha256"], True))
    files[Path(HOST[req["api"]])] = source
    official_vk = req["api"] == "vk" and plan["hosts"][0]["schema"] == "nr-nexus-reshade-official/1"
    wsi = req.get("vulkan_wsi")
    if bool(wsi) != (official_vk and not req.get("no_vulkan_wsi")):
        raise ValueError("Expected matching official Vulkan WSI selection")
    if wsi:
        for item in bridge.component_links(candidate, plan["bridge"], wsi, 32, wsi=True):
            files[Path(item["relative"])] = item
        plan["required"].append(wsi["dll"])
    early = official_vk and req["adapter"].lower() == "dxvk" and req["mode"] == "borderless"
    wgl = req.get("wgl_component")
    if bool(wgl) != (early and not req.get("no_wgl_proxy")):
        raise ValueError("Expected matching DXVK fullscreen component selection")
    if wgl:
        for item in bridge.component_links(candidate, plan["bridge"], wgl, 32):
            files[Path(item["relative"])] = item
        plan["required"].append(wgl["dll"])
    if req["api"] == "vk":
        host = plan["hosts"][0]
        if host["schema"] == "nr-nexus-reshade-official/1":
            manifest = guard._plain_path(stage / host["manifest"], file=True)
            expected = host["manifestSha256"]
        else:
            manifest = guard._plain_path(stage / "stage32/Vulkan/ReShade32.json", file=True)
            receipt = json.loads((stage / "stage32/SOURCE.json").read_text(encoding="utf-8-sig"))
            if receipt["vulkanManifest"]["path"] != "Vulkan/ReShade32.json":
                raise ValueError("Vulkan manifest path mismatch")
            expected = receipt["vulkanManifest"]["sha256"].lower()
        digest = runner.sha(manifest)
        if (expected != digest
                or Path(json.loads(manifest.read_text(encoding="utf-8-sig"))["layer"]["library_path"])
                != Path("ReShade32.dll")):
            raise ValueError("Vulkan manifest identity mismatch")
        files[Path(manifest.name)] = dict(source=str(manifest), sha256=digest)
    plan["settings"] = bridge.carrier_settings(bridge.project_path(ROOT / req["ini"]) if req["ini"] else None)
    for relative, item in files.items():
        yield dict(item, relative=str(base / relative), role="bridge")


def ut348_profile(plan, base):
    req = plan["request"]
    args = [arg.casefold() for arg in req["arguments"]]
    files = {Path(i["relative"]): i for i in plan["links"]}
    user = files.get(base / "User.ini", {})
    ini = [arg[4:] for arg in args if re.fullmatch(r"ini=[a-z0-9_-]+\.ini", arg)]
    if (plan["source"]["sha256"] != UT348_EXE or Path(plan["source"]["path"]).name.lower() != "unrealtournament.exe"
            or base != Path("game/System") or user.get("role") != "config" or user.get("sha256") != UT348_USER
            or "expected_close_status" in req or base / "NRLog.log" in files or len(ini) != 1
            or len(args) != 5 or not re.fullmatch(r"[a-z0-9_-]+\.unr", args[0])
            or Path("game/Maps") / args[0] not in files
            or set(args[1:]) != {"-nosound", "ini=" + ini[0], "userini=user.ini", "log=nrlog.log"}):
        raise ValueError("Expected the reviewed UT 348 demo, local map, INI, stock User.ini and fresh NRLog.log")
    settings = files.get(base / ini[0], {})
    if settings.get("role") != "config":
        raise ValueError("Expected a staged UT 348 game INI")
    lines = Path(settings["source"]).read_bytes().splitlines()
    if b"FirstRun=348" not in lines or b"Input=Engine.Input" not in lines:
        raise ValueError("Expected UT 348 with Engine.Input")
    return dict(ini=ini[0], key="F6", command="OnRelease Exit")


def bind_ut348_exit(cwd, profile):
    # Use the release edge so the key is already up when the game exits.
    user = guard._plain_path(cwd / "User.ini", file=True)
    with user.open("r+b") as stream:
        data = stream.read()
        if os.fstat(stream.fileno()).st_nlink != 1 or hashlib.sha256(data).hexdigest() != UT348_USER:
            raise ValueError("UT 348 requires a private stock User.ini copy")
        binding = (profile["key"] + "=" + profile["command"]).encode("ascii")
        updated, count = re.subn(rb"(?m)^F6=(?=\r?$)", binding, data)
        if count != 1:
            raise ValueError("Expected one unassigned F6 binding")
        stream.seek(0)
        stream.write(updated)
    return hashlib.sha256(updated).hexdigest()


def dxvk_seed(plan, directory):
    """Seed one private, writable DXVK cache from a completed run of this exact game and wrapper."""
    req = plan["request"]
    previous = guard._plain_path(Path(directory))
    out = Path(req["output"])
    if (req["api"] != "vk" or req["adapter"].lower() != "dxvk" or GAMES.parent not in previous.parents
            or GAMES in previous.parents or previous == GAMES or previous == out
            or previous in out.parents or out in previous.parents):
        raise ValueError("Expected an isolated prior DXVK run under tmp/cross-api/legacy")

    def read(name):
        return json.loads(guard._plain_path(previous / name, file=True).read_text("utf-8-sig"))

    def wrappers(records):
        return {Path(i["relative"]).name: i["sha256"] for i in records if i["role"] == "adapter"}

    inputs = read("inputs.json")
    if (inputs["source"]["sha256"] != plan["source"]["sha256"] or inputs["request"]["api"] != "vk"
            or wrappers(inputs["links"]) != wrappers(plan["links"]) or not read("restoration.json")["inputs_unchanged"]
            or not read("display-boundaries.json")["restored"] or read("exit.json")["status"] != 0):
        raise ValueError("DXVK cache requires matching game, conversion DLLs and confirmed recovery")
    folder = guard._plain_path(previous / "profile/Local/dxvk")
    files = sorted(folder.iterdir())
    if (len(files) != 2 or files[0].suffix != ".bin" or files[1] != files[0].with_suffix(".lut")
            or not re.fullmatch(r"[0-9a-f]{16}\.dxvk", files[0].stem)):
        raise ValueError("Expected one DXVK shader cache and its matching lookup table")
    for f in files:
        path = guard._plain_path(f, file=True)
        yield dict(relative=str(path.relative_to(previous)), source=str(path), sha256=runner.sha(path), role="dxvk-cache")


def make_plan(req):
    root, exe = game_paths(req)
    depth = req.get("source_depth_dx9", 0)
    if type(depth) is not int or depth not in (0, 1, 2):
        raise ValueError("SourceDepthDX9 requires 0, 1 or 2")
    if depth and (req["only"] or req["api"] != "dx9"):
        raise ValueError("SourceDepthDX9 requires a DX9 Bridge host")
    if req["only"] and req.get("official_carrier"):
        raise ValueError("AdapterOnly cannot select a Carrier host")
    if req.get("upgrade_d3d9") and (req["only"] or req["api"] != "dx9" or req["adapter"].lower() != "d3d8to9"):
        raise ValueError("UpgradeD3D9 requires the d3d8to9 route and a DX9 Bridge host")
    expected = req.get("expected_close_status", 0)
    if type(expected) is not int or not 0 <= expected <= 0x7fffffff:
        raise ValueError("Expected a nonnegative application close status")
    out = bridge.output_path(req["output"])
    if out.is_relative_to(GAMES) or GAMES.is_relative_to(out):
        raise ValueError("Output must be separate from the fixture tree")
    base = Path("game") / exe.parent.relative_to(root)
    records = list(game_inputs(root, exe, req["mutable"]))
    plan = dict(request=req, source=bridge.image(exe, 32), cwd=str(out / base), hosts=[], links=records)
    if req.get("unreal_tournament_demo"):
        plan["ut348"] = ut348_profile(plan, base)
    if exe.name.casefold() == "tomb2.exe":
        import tr2_demo
        plan["tr2_demo"] = tr2_demo.verify_profile(plan)
        tr2_demo.level_input(plan)["role"] = "exclusive-read-asset"
    if exe.name.casefold() == "tomb4.exe":
        import tr4_game
        plan["tr4_game"] = tr4_game.verify_profile(plan)
    if req["region"]:
        import hdr_region
        plan["hdr_region"] = hdr_region.prepare(ROOT, req["region"])
    if req["seconds"] + req["warmup"] >= req["timeout"]:
        raise ValueError("Allow time for startup before capture")
    for name, source in req["adapter_files"].items():
        if name.casefold() not in BLOCKED or Path(name).name != name:
            raise ValueError("Unexpected adapter file")
        path = bridge.project_path(source)
        digest = bridge.image(path, 32)["sha256"] if name.lower().endswith(".dll") else runner.sha(path)
        records.append(dict(relative=str(base / name), source=str(path), sha256=digest, role="adapter"))
    dlls = [name.lower() for name in req["adapter_files"] if name.lower().endswith(".dll")]
    primary = {"glide2": "glide2x.dll", "dx8": "d3d8.dll", "dx8.1": "d3d8.dll"}.get(req["legacy"], "ddraw.dll")
    required = {primary, *(name.lower() for name in req["require"])}
    if req["adapter"].lower() == "dxvk":
        required.add("d3d9.dll")
    if not required.issubset(dlls):
        raise ValueError("RequireModule must name a selected adapter DLL")
    plan["required"] = sorted(required)
    if req.get("dxvk_cache_from"):
        records.extend(dxvk_seed(plan, req["dxvk_cache_from"]))
    if not req["only"]:
        records.extend(bridge_inputs(req, base, plan))
    if len({Path(row["relative"]) for row in records}) != len(records):
        raise ValueError("A staged input would overwrite another file")
    return plan


def setup(plan, out, stack):
    req, cwd = plan["request"], Path(plan["cwd"])
    bridge_links = []
    for item in plan["links"]:
        target = guard._plain_path(out / item["relative"], file=True)
        if item["role"] == "exclusive-read-asset":
            import tr2_demo
            if item is not tr2_demo.level_input(plan):
                raise ValueError("Unexpected exclusive-read game asset")
            runner.dump(out / "tr2-level-input.json", dict(
                before=tr2_demo.protect_level_copy(item, out, stack)))
            continue
        if item["role"] in ("config", "dxvk-cache"):
            if target.samefile(item["source"]) or not os.access(target, os.W_OK) or runner.sha(target) != item["sha256"]:
                raise ValueError("Invalid writable configuration copy")
            continue
        if not target.samefile(item["source"]):
            raise ValueError(f"Input is not the registered hardlink: {target}")
        if item["role"] in ("adapter", "bridge"):
            bridge_links.append(dict(item, relative=str(target.relative_to(cwd))))
        else:
            handle, _ = guard._open_reader(target)
            stack.callback(guard._kernel.CloseHandle, handle)
            if guard._stream(handle)[0] != item["sha256"]:
                raise ValueError(f"Changed fixture asset: {target}")
    cfg = bridge.carrier_config(dict(links=bridge_links, source=plan["source"]), cwd)
    cfg["carrier"].update(source_host=str(cwd / HOST[req["api"]]),
                          api="vulkan" if req["api"] == "vk" else req["api"])
    stack.enter_context(carrier_guard.fixed_inputs(cfg))
    if "ut348" in plan:
        updated = bind_ut348_exit(cwd, plan["ut348"])
        runner.dump(out / "ut348-input.json", dict(**plan["ut348"], original=UT348_USER, staged=updated))
    if req["only"]:
        return None
    with (cwd / "ReShade.ini").open("x", encoding="ascii") as stream:
        stream.write(bridge.source_ini(req["mode"], upgrade_d3d9=req.get("upgrade_d3d9", False),
                                       wgl=req.get("wgl_component"), early_only=True,
                                       depth_dx9=req.get("source_depth_dx9", 0)))
    with (cwd / bridge.PROCESSOR.parent / "ReShade.ini").open("x", encoding="ascii") as stream:
        stream.write(bridge.COMMON_INI + "[RenoDX.DLSS5.Update]\nAutoCheck=0\n[RenoDX.DLSS5]\n")
        for key, value in plan["settings"].items():
            stream.write(f"{key}={value}\n")
    return cfg


def child_env(plan, out):
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith(("RESHADE_", "VK_", "DXVK_", "NR_NEXUS_"))}
    # These are process-local hints, not a registry or Known Folder sandbox.
    for key, directory in (("TMP", "temp"), ("TEMP", "temp"), ("TMPDIR", "temp"), ("USERPROFILE", "profile"),
                           ("APPDATA", "profile/Roaming"), ("LOCALAPPDATA", "profile/Local")):
        (out / directory).mkdir(parents=True, exist_ok=True)
        env[key] = str(out / directory)
    req = plan["request"]
    if req.get("process_dpi_aware"):
        cwd = Path(plan["cwd"])
        executables = [cwd / Path(plan["source"]["path"]).name]
        if not req["only"]:
            executables.append(cwd / bridge.PROCESSOR)
        bridge.check_dpi_compatibility(executables)
        env["__COMPAT_LAYER"] = "HIGHDPIAWARE"
    env["NR_NEXUS_BRIDGE_STATS"] = "1" if req["seconds"] else "0"
    if req["api"] == "vk":
        env["DXVK_LOG_PATH"] = str(out)
        env["DXVK_STATE_CACHE_PATH"] = str(out / "temp")
        env["DXVK_CONFIG_FILE"] = str(Path(plan["cwd"]) / "dxvk.conf")
        if not req["only"]:
            env["VK_ADD_IMPLICIT_LAYER_PATH"] = plan["cwd"]
            if wsi := req.get("vulkan_wsi"):
                env["VK_ADD_LAYER_PATH"] = str(Path(plan["cwd"]) / wsi["directory"])
                env["VK_LOADER_LAYERS_ENABLE"] = wsi["enable"]
    return env


def adapter_modules(plan, modules):
    cwd, req = Path(plan["cwd"]), plan["request"]
    loaded = {Path(p) for p in modules}
    found = {}
    for key in ("vulkan_wsi", "wgl_component"):
        component = req.get(key)
        if component and (mapped := bridge.mapped_component(component, cwd, loaded)):
            found[component["dll"]] = mapped
    for item in plan["links"]:
        name = Path(item["relative"]).name
        if item["role"] != "adapter" or not name.lower().endswith(".dll"):
            continue
        target = cwd / name
        if target in loaded:
            if runner.sha(target) != item["sha256"]:
                raise RuntimeError(f"Mapped adapter image changed: {name}")
            found[name.lower()] = dict(path=str(target), sha256=item["sha256"])
    if req["only"] and any(p.suffix.lower().startswith(".addon") or
                           p.name.casefold().startswith(("reshade", "nexus-")) for p in loaded):
        raise RuntimeError("Unexpected add-on or host in adapter-only baseline")
    renderer = {"dx9": "d3d9.dll", "dx11": "d3d11.dll", "dx12": "d3d12.dll", "vk": "vulkan-1.dll"}[req["api"]]
    native = [str(p) for p in loaded if p.name.lower() == renderer and p.parent in {
        Path(os.environ["WINDIR"]) / folder for folder in ("System32", "SysWOW64")}]
    return dict(loaded=found, missing=sorted(set(plan["required"]) - set(found)), renderer=native)


def unique_window(owned):
    matches = [w for w in desktop.windows(owned["path"])
               if w["pid"] == owned["pid"] and w["created"] == owned["created"] and desktop.window_alive(w)]
    if Path(owned["path"]).name.casefold() == "unrealtournament.exe":
        # UT 348 keeps the startup log as a second visible top-level window.
        # A real modal or a second viewport must still stop the run.
        viewports = []
        for window in matches:
            details = carrier_guard.source_window_details(window)
            if not details.get("available") or details["dialog"]:
                return None
            if details["window_class"] == UT_VIEWPORT:
                viewports.append(window)
            elif details["window_class"] != "UnrealTournamentUnrealWLog":
                return None
        matches = viewports
    return matches[0] if len(matches) == 1 else None


def find_window(proc, owned, plan, out, deadline):
    tr2_history = []
    tr2_attempted = set()
    while proc.poll() is None and time.monotonic() < deadline:
        window = unique_window(owned)
        if window:
            details = carrier_guard.source_window_details(window)
            modules = adapter_modules(plan, desktop.modules(window))
            runner.dump(out / "startup.json", dict(window=window, details=details, modules=modules))
            if ("tr2_demo" in plan or "tr4_game" in plan) and details.get("available") and details["dialog"]:
                if "tr4_game" in plan:
                    import tr4_game as classic
                    history_name = "tr4-window-history.json"
                else:
                    import tr2_demo as classic
                    history_name = "tr2-window-history.json"
                controls = classic.setup_controls(window)
                action = classic.dialog_action(window["title"], controls)
                evidence = dict(window=window, controls=controls, action=action, modules=modules)
                if not tr2_history or evidence != tr2_history[-1]["evidence"]:
                    tr2_history.append(dict(time=runner.stamp(), evidence=evidence))
                    runner.dump(out / history_name, tr2_history)
                if action == "original_cd_required":
                    raise RuntimeError("Original Tomb Raider II demo requests its CD; no retry or patch")
                attempt = (window["hwnd"], action)
                if action in ("graphics_setup", "demo_notice") and attempt not in tr2_attempted:
                    tr2_attempted.add(attempt)
                    try:
                        classic.configure_dialog(window, action)
                        tr2_history[-1]["configuration"] = "confirmed"
                    except (RuntimeError, OSError) as error:
                        # Leave the original configuration dialog for the owner.
                        tr2_history[-1]["configuration"] = str(error)
                    runner.dump(out / history_name, tr2_history)
            if details.get("available") and not details["dialog"] and not modules["missing"] and modules["renderer"]:
                return window
        time.sleep(.25)
    raise RuntimeError(f"No unique owned render window with the required modules, status {proc.poll()}")


def require_bound_source(carrier):
    carrier.require_current()
    expected = carrier.identity["pid"], carrier.identity["generation"]
    if carrier_guard.source_marker(carrier.policy, carrier.source) != expected:
        raise RuntimeError("Source announcement changed after Carrier binding")


def bind_stable_carrier(proc, carrier, out, warmup, deadline):
    # A borderless resize can retire the initial child. Observe the real
    # client rectangle and the current source announcement independently:
    # a low-resolution source can legitimately fill a larger client area.
    window = carrier.source
    changes = []
    previous = None
    stable = False
    try:
        while time.monotonic() < deadline:
            if proc.poll() is not None or proc.pid != window["pid"] or not desktop._same_handle(int(proc._handle), window):
                raise RuntimeError("Lost source before Carrier binding")
            desktop.require_foreground(window, "Carrier pre-bind")
            try:
                rect = desktop.client_screen_rect(window)
            except desktop.ClientAreaUnavailable:
                # Startup or a borderless resize can temporarily collapse
                # the client. Restart warmup within the original deadline.
                rect = None
            marker = carrier_guard.source_marker(carrier.policy, window) if rect else None
            now = time.monotonic()
            if (rect, marker) != previous:
                previous, since = (rect, marker), now
                changes.append(dict(time=runner.stamp(), client_rect=rect, marker=marker))
            elif marker and now - since >= warmup:
                if (unique_window(window) or {}).get("hwnd") != window["hwnd"]:
                    raise RuntimeError("Render window changed before Carrier binding")
                carrier.bind()
                require_bound_source(carrier)
                desktop.require_foreground(window, "Carrier binding")
                if ((carrier.identity["pid"], carrier.identity["generation"]) != marker
                        or desktop.client_screen_rect(window) != rect):
                    raise RuntimeError("Source changed during Carrier binding")
                stable = True
                return
            time.sleep(.25)
        raise TimeoutError("No stable client and source announcement before Carrier sampling")
    finally:
        runner.dump(out / "carrier-prebind.json", dict(warmup=warmup, changes=changes, stable=stable))


def sample_carrier(window, carrier, out, seconds, deadline, region):
    identity = carrier.identity
    exe = Path(identity["path"])
    binding = dict(source=window, child=identity, bits=32, api=carrier_capture.SOURCE_API[identity["api"]], offset=0)
    args = argparse.Namespace(source_pid=window["pid"], source_created=window["created"],
                              carrier=exe, generation=identity["generation"], binding=binding,
                              jsonl=exe.with_name("NR-Nexus-Bridge.jsonl"),
                              presentmon=exe.parent / carrier_capture.MONITOR, output=out / "carrier-capture",
                              dev="required", warmup_frames=30, timeout=min(20, deadline - time.monotonic() - seconds),
                              seconds=seconds, reflex=False)
    if args.timeout <= 0:
        raise TimeoutError("Not enough time for a complete Carrier sample")
    require_bound_source(carrier)
    desktop.require_foreground(window, "legacy Carrier sample")
    runner.dump(out / "collecting.json", dict(time=runner.stamp()))
    if region:
        region.collectors_stopped = False
    try:
        sample = carrier_capture.capture(args)
    finally:
        carrier_capture.ensure_collectors_stopped(args.output, binding)
        runner.dump(out / "collectors-stopped.json", dict(time=runner.stamp()))
        if region:
            region.collectors_stopped = True
    require_bound_source(carrier)
    carrier_capture.check_binding(binding, sample["source"], sample["output"], sample["session"])
    carrier_capture.check_windows(sample["source"], sample["output"])
    if not sample["ok"] or sample["end_qpc"] - sample["start_qpc"] != seconds * sample["session"]["frequency"]:
        raise RuntimeError("Incomplete Carrier interval")
    return sample["output"]["hwnd"]


def distinct_frames(samples):
    return len({s["sha256"] for s in samples if not s["uniform"]}) >= 2


DisplayMode = bridge.DisplayMode
display_mode = bridge.display_mode
display_snapshot = bridge.display_snapshot
display_restored = bridge.display_restored


def observe(proc, window, carrier, plan, out, deadline, region, displays):
    req = plan["request"]
    activation = desktop.ensure_foreground(window)
    first = bridge.window_geometry(window)
    displays["capture"] = dict(display_snapshot(), source=first)
    runner.dump(out / "display-boundaries.json", displays)
    output = sample_carrier(window, carrier, out, req["seconds"], deadline, region) if req["seconds"] else None
    if region:
        import hdr_region
        runner.dump(region.run / "owned-process.json", window)
        if carrier:
            runner.dump(region.run / "carrier-process.json", json.loads((out / "carrier-process.json").read_text("utf-8")))
    samples = []
    for i in range(3):
        if i:
            time.sleep(.5)
        if time.monotonic() >= deadline or proc.poll() is not None or not desktop._same_handle(int(proc._handle), window):
            raise RuntimeError("Lost original source process or observation timed out")
        if carrier:
            require_bound_source(carrier)
        desktop.require_foreground(window, "legacy frame capture")
        label = f"frame-{i}"
        if region:
            frame = hdr_region.capture(region.run, window, plan["hdr_region"], label=label,
                                       carrier=carrier.identity if carrier else None, roi=bridge.visible_roi(first))
            if output is not None and frame["output_hwnd"] != output:
                raise RuntimeError("Physical output window changed")
            output = frame["output_hwnd"]
        else:
            path = out / (label + ".png")
            metrics = desktop.capture(window, path, activate=False)
            frame = dict(sha256=runner.sha(path), uniform=metrics["std_luma"] == 0, **metrics)
        samples.append(frame)
        if distinct_frames(samples):
            break
    if carrier:
        require_bound_source(carrier)
    desktop.require_foreground(window, "legacy capture completion")
    last = bridge.window_geometry(window)
    physical = bridge.window_geometry(dict(carrier.identity, hwnd=output)) if carrier and output else None
    displays["capture_end"] = dict(display_snapshot(), source=last, carrier=physical)
    runner.dump(out / "display-boundaries.json", displays)
    modules = adapter_modules(plan, desktop.modules(window))
    runner.dump(out / "capture-boundary.json", dict(time=runner.stamp(), source=window, activation=activation,
                source_begin=first, source_end=last, output_hwnd=output, samples=samples, modules=modules,
                method="DDA" if region else "PIL", visual_acceptance=False))
    if (modules["missing"] or not modules["renderer"] or first["client_rect"] != last["client_rect"]
            or not distinct_frames(samples)):
        raise RuntimeError("Unstable module/window identity or fewer than two distinct nonuniform frames")


def ut348_exit(proc, owned, window, carrier, receipt):
    try:
        if (proc.pid != owned["pid"] or not desktop._same_handle(int(proc._handle), owned)
                or any(window[k] != owned[k] for k in ("pid", "path", "created"))
                or (unique_window(owned) or {}).get("hwnd") != window["hwnd"]):
            raise RuntimeError("UT viewport identity changed")
        if carrier:
            require_bound_source(carrier)
        user = guard._plain_path(Path(owned["path"]).with_name("User.ini"), file=True)
        data = user.read_bytes().splitlines()
        if ([line for line in data if line.lower().startswith(b"f6=")] != [b"F6=OnRelease Exit"]
                or data.index(b"[Engine.Input]") >= data.index(b"F6=OnRelease Exit")):
            raise RuntimeError("UT 348 binding changed")
        desktop.key(window, "F6", .05, activate=False)
        receipt["sent"] = True
        receipt["confirmed"] = desktop._wait_exit(int(proc._handle), 8000)
    except (OSError, ValueError, RuntimeError) as error:
        # Preserve the failed command as a test failure even if the ordinary
        # owned-process recovery subsequently succeeds.
        receipt["error"] = str(error)
    return receipt["confirmed"]


def ut348_log(cwd):
    try:
        lines = guard._plain_path(cwd / "NRLog.log", file=True).read_bytes().splitlines()
    except (OSError, ValueError):
        return None
    return dict(version_348=b"Init: Version: 348" in lines, requested=b"Log: appRequestExit(0)" in lines,
                engine_stopped=b"Exit: Game engine shut down" in lines, exiting=b"Exit: Exiting." in lines)


def tr2_exit(proc, owned, window, carrier, plan, receipt):
    import tr2_demo
    try:
        tr2_demo.verify_profile(plan)
        if (not window or proc.pid != owned["pid"] or not desktop._same_handle(int(proc._handle), owned)
                or any(window[k] != owned[k] for k in ("pid", "path", "created"))
                or (unique_window(owned) or {}).get("hwnd") != window["hwnd"]):
            raise RuntimeError("TR2 render window identity changed")
        if carrier:
            require_bound_source(carrier)
        receipt["hwnd"] = window["hwnd"]
        tr2_demo.quit_shortcut(window, receipt)
        receipt["sent"] = True
        receipt["confirmed"] = desktop._wait_exit(int(proc._handle), 8000)
        if not receipt["confirmed"]:
            remaining = unique_window(owned)
            if remaining:
                details = carrier_guard.source_window_details(remaining)
                receipt["remaining_window"] = dict(window=remaining, details=details)
                if details.get("available") and details["dialog"]:
                    controls = tr2_demo.setup_controls(remaining)
                    receipt["remaining_window"]["controls"] = controls
                    # The reviewed original demo shows resource 129 after
                    # Alt-F4 destroys the renderer. Complete that advertisement
                    # once, not a second generic close or an unknown dialog.
                    if (receipt.get("events_inserted") == 4
                            and details.get("window_class") == "#32770"
                            and remaining["hwnd"] != window["hwnd"]
                            and all(remaining[k] == owned[k] for k in ("pid", "path", "created"))
                            and tr2_demo.dialog_action(remaining["title"], controls) == "demo_notice"
                            and not desktop.window_exists(window["hwnd"])):
                        notice = receipt["demo_notice"] = dict(resource=129, action="IDOK", sent=False,
                                                               confirmed=False)
                        if (not desktop._same_handle(int(proc._handle), owned)
                                or (unique_window(owned) or {}).get("hwnd") != remaining["hwnd"]):
                            raise RuntimeError("TR2 exit notice lost identity")
                        tr2_demo.configure_dialog(remaining, "demo_notice")
                        notice["sent"] = True
                        notice["confirmed"] = receipt["confirmed"] = desktop._wait_exit(int(proc._handle), 8000)
    except (OSError, ValueError, RuntimeError) as error:
        receipt["error"] = str(error)
    return receipt["confirmed"]


def close_source(proc, owned, window, close):
    handle = int(proc._handle)
    if proc.pid != owned["pid"] or not desktop._same_handle(handle, owned):
        raise RuntimeError("Refusing to close a changed source identity")
    original = (window and all(window[key] == owned[key] for key in ("pid", "path", "created"))
                and desktop.window_alive(window))
    if original:
        # close_owned_or_terminate also reports a normal exit when the HWND
        # disappeared. Accept a nonzero code only after an actual WM_CLOSE
        # to the sampled HWND and a signalled original CreateProcess handle.
        close["hwnd"] = window["hwnd"]
        close["posted"] = bool(desktop.u.PostMessageW(window["hwnd"], 0x10, 0, 0))
        if close["posted"] and desktop._wait_exit(handle, 8000):
            close["confirmed"] = True
            return "normal_exit_confirmed"
    close["fallback"] = True
    if close["posted"]:
        return desktop.close_owned_or_terminate(owned, timeout=0)
    return desktop.close_owned_or_terminate(owned, unique_window(owned) if not original else window, timeout=8)


def execute(plan, out, cfg, stack, region):
    req, cwd = plan["request"], Path(plan["cwd"])
    exe = cwd / Path(plan["source"]["path"]).name
    argv = [str(exe), *req["arguments"]]
    env = child_env(plan, out)
    if runner.query_processes(f"Name='{exe.name}' OR Name='nexus-carrier.exe'"):
        raise RuntimeError("Game or Carrier already running")
    expected = req.get("expected_close_status", 0)
    displays = dict(before_launch=display_snapshot(), restored=None)
    runner.dump(out / "display-boundaries.json", displays)
    deadline = time.monotonic() + req["timeout"]
    proc = owned = window = carrier = None
    sampled = False
    runner.dump(out / "launch.json", dict(time=runner.stamp(), argv=argv, cwd=str(cwd)))
    try:
        proc = subprocess.Popen(argv, cwd=cwd, env=env, stdin=subprocess.DEVNULL,
                                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                                creationflags=subprocess.CREATE_NO_WINDOW)
        handle = int(proc._handle)
        created, _, _, _ = desktop._process_times(handle)
        path = desktop._path(handle)
        if not created or not path or Path(path) != exe:
            raise RuntimeError("Unverified original source handle")
        owned = dict(pid=proc.pid, created=created, path=path)
        runner.dump(out / "owned-process.json", owned)
        runner.dump(out / "foreground-grant.json", desktop.grant_foreground_permission(proc.pid))
        window = find_window(proc, owned, plan, out, deadline)
        runner.dump(out / "window.json", window)
        try:
            activated = desktop.ensure_foreground(window)
        except desktop.ForegroundActivationDenied as denied:
            runner.dump(out / "activation.json", dict(ok=False, diagnostics=denied.diagnostics))
            raise
        runner.dump(out / "activation.json", dict(ok=True, activation=activated))
        if time.monotonic() + req["warmup"] >= deadline:
            raise TimeoutError("Warmup would exceed the run timeout")
        if cfg:
            carrier = carrier_guard.Carrier(cfg, window, out)
            stack.callback(carrier.close)
            bind_stable_carrier(proc, carrier, out, req["warmup"], deadline - req["seconds"])
        else:
            time.sleep(req["warmup"])
        observe(proc, window, carrier, plan, out, deadline, region, displays)
        sampled = True
    finally:
        recovery = "no_process"
        close = dict(hwnd=None, posted=False, confirmed=False, fallback=False)
        engine = dict(sent=False, confirmed=False) if "ut348" in plan else None
        tr2 = dict(method="Alt-F4", sent=False, confirmed=False) if "tr2_demo" in plan else None
        if proc:
            recovery = "automatic_exit"
            if owned and proc.poll() is None:
                if engine and sampled and ut348_exit(proc, owned, window, carrier, engine):
                    recovery = "engine_exit_confirmed"
                elif tr2 and sampled and tr2_exit(proc, owned, window, carrier, plan, tr2):
                    recovery = "tr2_alt_f4_confirmed"
                elif proc.poll() is None:
                    recovery = close_source(proc, owned, window, close)
            proc.wait(timeout=5)
            if owned:
                created, exited, _, _ = desktop._process_times(int(proc._handle))
                if proc.pid != owned["pid"] or created != owned["created"] or not exited:
                    raise RuntimeError("Original source exit not confirmed")
        if cfg:
            bridge.confirm_carrier(carrier, cwd)
        status = proc.returncode if proc else None
        accepted = (sampled and status == expected and recovery != "owned_process_terminated" and
                    ("expected_close_status" not in req or (close["confirmed"] and not close["fallback"])))
        if engine:
            engine["log"] = log = ut348_log(cwd)
            accepted = bool(accepted and engine["confirmed"] and log and log["version_348"]
                            and log["engine_stopped"] and log["exiting"])
        if tr2:
            accepted = bool(sampled and status == 0 and tr2["sent"] and tr2["confirmed"]
                            and recovery == "tr2_alt_f4_confirmed")
        receipt = dict(time=runner.stamp(), recovery=recovery, source=owned, status=status,
                       expected_close_status=expected, wm_close=close, ut348_exit=engine,
                       sample_completed=sampled, close_status_accepted=accepted)
        if tr2 is not None:
            receipt["tr2_exit"] = tr2
        runner.dump(out / "exit.json", receipt)
        displays["after_exit"] = display_snapshot()
        displays["restored"] = display_restored(displays["before_launch"], displays["after_exit"])
        runner.dump(out / "display-boundaries.json", displays)
    if not accepted:
        raise RuntimeError(f"Abnormal source shutdown: {recovery}, status {status}, expected {expected}")
    if displays["restored"] is not True:
        raise RuntimeError("Display restoration not confirmed. See display-boundaries.json")


def run(req):
    out = bridge.output_path(req["output"])
    marker = json.loads(guard._plain_path(out / "artifact-lifecycle.json", file=True).read_text("utf-8-sig"))
    if (marker["status"] != "Running" or Path(marker["entry"]) != Path(__file__).with_name("run-legacy-portable.ps1")
            or not runner.acceptance_owner_is_parent(marker["ownerPid"])):
        raise ValueError("Expected the active run-legacy-portable.ps1 owner")
    if not req["stage_only"]:
        if not req["verified"]:
            raise ValueError("The exact portable build must be reviewed for external writes before launch")
        normal_process.require_normal_context()
    with ExitStack() as stack:
        if not req["stage_only"]:
            stack.enter_context(runner.runner_lock())
        plan = make_plan(req)
        if json.loads((out / "inputs.json").read_text("utf-8-sig")) != plan:
            raise ValueError("Legacy test inputs changed after preflight")
        cfg = setup(plan, out, stack)
        if req["stage_only"]:
            return
        if "tr2_demo" in plan:
            import tr2_demo
            stack.enter_context(tr2_demo.registry_guard(
                out, lambda: bool(runner.query_processes("Name='TOMB2.EXE' OR Name='nexus-carrier.exe'"))))
        if "tr4_game" in plan:
            import tr4_game
            stack.enter_context(tr4_game.registry_guard(
                out, lambda: bool(runner.query_processes("Name='tomb4.exe' OR Name='nexus-carrier.exe'"))))
        region = None
        if req["region"]:
            source = dict(plan["source"], path=str(Path(plan["cwd"]) / Path(plan["source"]["path"]).name))
            region = stack.enter_context(bridge.RegionRun(out, dict(plan, source=source)))
            region.bind(cfg)
        try:
            execute(plan, out, cfg, stack, region)
        finally:
            if (out / "exit.json").is_file():
                verified = make_plan(req) == plan
                if "tr2_demo" in plan:
                    import tr2_demo
                    receipt = json.loads((out / "tr2-level-input.json").read_text("utf-8"))
                    receipt["after"] = tr2_demo.verify_level_copy(tr2_demo.level_input(plan), out)
                    runner.dump(out / "tr2-level-input.json", receipt)
                runner.dump(out / "restoration.json", dict(time=runner.stamp(), inputs_unchanged=verified))
                if region:
                    region.restored = verified
                if not verified:
                    raise ValueError("The original fixture or adapter changed during the run")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--request", required=True, type=json.loads)
    parser.add_argument("--plan", action="store_true")
    args = parser.parse_args()
    if args.plan:
        bridge.output_path(args.request["output"], fresh=True)
        print(json.dumps(make_plan(args.request)))
    else:
        run(args.request)
