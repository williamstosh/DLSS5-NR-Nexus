"""Bind a predeployed game bridge and its own carrier without taking desktop ownership."""
import configparser
from contextlib import ExitStack, contextmanager
import ctypes
import json
import os
from pathlib import Path
import re
import subprocess
import time

import desktop
from guard import _kernel, _open_reader, _plain_path, _stream
import runner


BRIDGE = "renodx-dlss5-bridge.addon64"
BRIDGE32 = "renodx-dlss5-bridge.addon32"
LEGACY_APIS = {"portal2": "dx9", "portal2-vulkan": "vulkan", "just-cause-2": "dx10", "tomb-raider-2013": "dx11",
               "batman-dx9": "dx9", "batman-dx11": "dx11",
               "crysis-dx9": "dx9", "crysis-dx10": "dx10"}
SOURCE_APIS = {"stray": "dx11", "bridge-curse-dx11": "dx11", "bridge-curse-dx12": "dx12", "bg3-vulkan": "vulkan",
               "crysis64-dx9": "dx9", "crysis64-dx10": "dx10"}
SOURCE_APIS.update(LEGACY_APIS)
MARKER = re.compile(r"\bNR-BRIDGE source_pid=(\d+) source_hwnd=(\d+) api=(\w+) carrier_pid=(\d+) generation=(\d+)\b")
FILETIME_EPOCH = 116444736000000000


def source_window_details(source):
    """Inspect only this bound HWND and its same-process visible static labels/buttons."""
    if not desktop.window_alive(source):
        return dict(available=False, reason="window_identity_changed")
    user, W = desktop.u, desktop.W
    user.GetClassNameW.argtypes = [W.HWND, W.LPWSTR, ctypes.c_int]
    user.IsChild.argtypes = [W.HWND, W.HWND]
    send = user.SendMessageTimeoutW
    send.argtypes = [W.HWND, W.UINT, W.WPARAM, W.LPARAM, W.UINT, W.UINT, ctypes.POINTER(ctypes.c_size_t)]
    send.restype = W.LPARAM

    def name(hwnd):
        value = ctypes.create_unicode_buffer(128)
        return value.value if user.GetClassNameW(hwnd, value, len(value)) else ""

    def owned(hwnd):
        pid = W.DWORD()
        return (user.GetWindowThreadProcessId(hwnd, ctypes.byref(pid)) and pid.value == source["pid"]
                and user.IsChild(source["hwnd"], hwnd) and user.IsWindowVisible(hwnd))

    controls = []
    deadline = time.monotonic() + .6

    @ctypes.WINFUNCTYPE(W.BOOL, W.HWND, W.LPARAM)
    def observe(hwnd, _):
        if len(controls) >= 12 or time.monotonic() >= deadline:
            return False
        if not owned(hwnd):
            return True
        kind = name(hwnd)
        if kind.casefold() not in ("static", "button"):
            return True
        caption, count = ctypes.create_unicode_buffer(256), ctypes.c_size_t()
        # WM_GETTEXT with SMTO_ABORTIFHUNG. No edit controls or other applications.
        if (owned(hwnd) and send(hwnd, 0x000D, len(caption), ctypes.addressof(caption), 0x0002, 100,
                                ctypes.byref(count)) and 0 < count.value < len(caption) and owned(hwnd)):
            controls.append(dict(kind=kind, text=caption.value))
        return True

    window_class = name(source["hwnd"])
    user.EnumChildWindows(source["hwnd"], observe, 0)
    if not desktop.window_alive(source) or name(source["hwnd"]) != window_class:
        return dict(available=False, reason="window_identity_changed")
    return dict(available=True, window_class=window_class, dialog=window_class == "#32770", controls=controls)


def read_ini(directory):
    ini = configparser.RawConfigParser(strict=False, allow_no_value=True)
    ini.read(_plain_path(directory / "ReShade.ini"), encoding="utf-8-sig")
    return ini


def configure(cfg, modules, *, preview_host=None):
    """Seal both image sets. Offline preview checks the verified proxy input before staging."""
    exe = Path(cfg["executable"])
    root = Path(cfg.get("bridge_root") or exe.parent)
    frontend = root / cfg["required_module"]
    output = root / "NR-Nexus-Carrier"
    processor = output / "nexus-carrier.exe"
    if runner.process_inventory(processor):
        raise RuntimeError("Existing carrier process before preflight")
    candidate = Path(cfg["candidate_dir"]) if cfg.get("candidate_dir") else None
    source_api = SOURCE_APIS[cfg["game"]]
    host = exe.parent / "dxgi.dll"
    source_components = {}
    service = None
    if cfg.get("bridge_root"):
        import bridge_deploy
        if cfg["game"] in ("portal2", "portal2-vulkan"):
            inputs = bridge_deploy._read(root / "bridge-inputs.json")
            service = bridge_deploy.installed_source(root, exe, inputs)
            if service:
                if candidate != Path(inputs["candidate"]) or cfg["game"] != inputs["game"]:
                    raise ValueError("RHI service candidate or game changed before carrier setup")
                cfg["rhi_service_plan"] = inputs["installedLayout"]
                cfg["rhi_service_launch"] = dict(argv=service["argv"], environment=service["environment"])
        host = bridge_deploy.proxy_path(cfg["game"], exe, root)
        source_components = bridge_deploy.source_components(root, cfg["game"])
    elif source_api == "vulkan":
        # Steam owns the launch environment. Require the existing registered
        # x64 ReShade layer; never install a layer or change its registration.
        command = """$ErrorActionPreference='Stop'; [Console]::OutputEncoding=[Text.UTF8Encoding]::new($false)
. ./distribution/vulkan/Layer.ps1
. ./distribution/vulkan/FindLayer.ps1
Find-NexusVulkanHost -GameExe $env:NR_GUARD_EXE -PackageVulkan ./distribution/vulkan | ConvertTo-Json -Compress"""
        result = subprocess.run(runner.PS + [command], cwd=runner.ROOT, env=os.environ | {"NR_GUARD_EXE": str(exe)},
                                check=True, capture_output=True, timeout=20)
        host = Path(json.loads(result.stdout.decode("utf-8-sig"))["Path"])
        if not host.is_absolute():
            raise ValueError("Invalid registered ReShade Vulkan host")

    required = {frontend: "bridge/" + frontend.name, host: None, processor: "bridge/" + processor.name,
                output / "dxgi.dll": None, output / modules[0]: modules[0]}
    required.update(source_components)
    optional = {output / relative: relative for relative in modules[1:]
                if (output / relative).is_file() or (candidate and (candidate / relative).is_file())}
    hashes = {}
    for installed, declared in (required | optional).items():
        actual = preview_host if installed == host and preview_host else installed
        digest = runner.sha(_plain_path(actual, file=True))
        if service:
            key = bridge_deploy.RHI_PROXY if installed == host and source_api == "dx9" else installed.relative_to(root).as_posix()
            if digest != inputs["sha256"][key].lower() or (actual != installed and actual != root / key):
                raise ValueError("RHI image differs from the sealed installation: " + key)
        if candidate and declared and runner.sha(_plain_path(candidate / declared, file=True)) != digest:
            raise ValueError("Carrier candidate is not installed: " + declared)
        hashes[str(installed)] = digest
        if not cfg.get("bridge_root") and str(installed) not in cfg["lock_files"]:
            cfg["lock_files"].append(str(installed))
    if hashes[str(frontend)] != cfg["addon_sha256"]:
        raise ValueError("Bridge changed during preflight")
    if service:
        # Keep the actual game modules and plan pinned independently of the
        # installation's data-only fixture. Never treat the fixture as a game.
        hashes[cfg["rhi_service_plan"]["plan"]] = cfg["rhi_service_plan"]["sha256"].lower()
        hashes[str(root / "bridge-inputs.json")] = runner.sha(root / "bridge-inputs.json")
        hashes.update({str(exe.parent / key): digest.lower() for key, digest in service["source"]["files"].items()})
        hashes.update({str(root / key): digest.lower() for key, digest in inputs["sha256"].items()
                       if key.startswith("NR-Nexus-Carrier/NR-Nexus/")
                       and Path(key).suffix.lower() in {".dll", ".exe", ".dxil", ".fatbin", ".onnx", ".bin", ".dat", ".json"}})

    if cfg.get("bridge_root"):
        if preview_host:
            cfg["preview_proxy_input"] = str(preview_host)
        elif Path(read_ini(exe.parent).get("INSTALL", "BasePath", fallback="") or "") != root:
            raise ValueError("Game ReShade.ini does not point to the selected bridge root")
        # The outer deployment transaction owns the game-local redirect.
        redirect = exe.with_name("ReShade.ini")
        cfg["restorable_files"] = [path for path in cfg["restorable_files"] if Path(path) != redirect]
    for directory in (root, output):
        ini = read_ini(directory)
        base = ini.get("INSTALL", "BasePath", fallback="") or ""
        addon_path = ini.get("ADDON", "AddonPath", fallback="") or ""
        base_from = (root / "bin" if service and directory == root and source_api == "dx9" and base == ".."
                     else directory)
        if ((base and _plain_path(base_from / base) != directory)
                or (addon_path and _plain_path(directory / addon_path) != directory)):
            raise ValueError("Carrier guard expects an in-place ReShade base: " + str(directory))
        cfg["restorable_files"].extend(str(path) for path in
            [*sorted(directory.glob("*.ini")), directory / "ReShade.ini", directory / "ReShadePreset.ini"])

    cfg.setdefault("restore_wait_executables", []).append(str(processor))
    cfg["carrier"] = dict(executable=str(processor), source_host=str(host), api=source_api, hashes=hashes,
                          frontend=str(frontend), source_log=str(root / "ReShade.log"),
                          source_bits=32 if frontend.name == BRIDGE32 else 64,
                          game_sha256=runner.sha(exe), addon=modules[0], optional=list(map(str, optional)),
                          trace_prefix=runner.script_log_identity(_plain_path(output / "NR-Nexus-Bridge.jsonl")))
    if source_components:
        cfg["carrier"]["source_runtime"] = list(map(str, source_components))


def configure_control(cfg, mode, preview_host):
    """Use the identical ownership and data guards without requiring an absent front end."""
    import bridge_deploy

    exe, root = Path(cfg["executable"]), Path(cfg["bridge_root"])
    api = SOURCE_APIS[cfg["game"]]
    if mode not in ("native", "reshade-only") or api == "vulkan":
        raise ValueError("Unrecognized graphics control group")
    policy = cfg["bridge_control"] = dict(mode=mode, api=api, game_sha256=runner.sha(exe))
    cfg["restorable_files"] = [path for path in cfg["restorable_files"] if Path(path) != exe.with_name("ReShade.ini")]
    if mode == "native":
        return
    host = bridge_deploy.proxy_path(cfg["game"], exe, root)
    policy.update(source_host=str(host), host_sha256=runner.sha(preview_host or host),
                  source_log=str(root / "ReShade.log"))
    if preview_host:
        cfg["preview_proxy_input"] = str(preview_host)
    elif Path(read_ini(exe.parent).get("INSTALL", "BasePath", fallback="") or "") != root:
        raise ValueError("ReShade-only proxy does not point to this fixture")
    cfg["restorable_files"].extend(str(root / name) for name in ("ReShade.ini", "ReShadePreset.ini"))


def verify_control(cfg, source, out):
    policy = cfg["bridge_control"]
    if runner.sha(source["path"]) != policy["game_sha256"] or cfg.get("preview_proxy_input"):
        raise RuntimeError("Invalid control executable or read-only preview")
    system = {Path(os.environ["WINDIR"]) / name for name in ("System32", "SysWOW64")}
    graphics = {"dxgi.dll", "d3d9.dll", "d3d10.dll", "d3d10_1.dll", "d3d11.dll", "d3d12.dll",
                "opengl32.dll", "reshade32.dll", "reshade64.dll", "nexus-temporal.dll"}
    expected = {"dx9": {"d3d9.dll"}, "dx10": {"d3d10.dll", "d3d10_1.dll"}, "dx11": {"d3d11.dll"}}[policy["api"]]
    host = Path(policy["source_host"]) if policy.get("source_host") else None
    deadline, since = time.monotonic() + (30 if cfg.get("batman") else 12), None
    while time.monotonic() < deadline:
        if not desktop.window_alive(source):
            raise RuntimeError("Control process or window disappeared during startup")
        paths = [Path(p) for p in desktop.modules(source)]
        selected = [p for p in paths if p.name.casefold() in graphics or p.suffix.casefold() in (".addon", ".addon32", ".addon64")]
        unexpected = [str(p) for p in selected if p.parent not in system and p != host]
        report = dict(time=runner.stamp(), source=source, mode=policy["mode"], modules=list(map(str, selected)),
                      unexpected=unexpected, game_sha256=policy["game_sha256"])
        if unexpected:
            runner.dump(out / "control-modules.json", report)
            raise RuntimeError("Unexpected local graphics proxy or add-on in control group")
        mapped = any(p.name.casefold() in expected and p.parent in system for p in selected)
        if cfg.get("batman"):
            report.update(requested_api=policy["api"], api_evidence="module_inventory_only",
                          runtime_candidates=sorted({p.name.lower() for p in selected if p.parent in system
                                                     and p.name.lower() in {"d3d9.dll", "d3d11.dll"}}))
        if host:
            observed = {}
            if source_marker(policy, source, observed) or observed.get("announcement"):
                raise RuntimeError("A carrier was announced in the ReShade-only control group")
            mapped = mapped and selected.count(host) == 1 and observed.get("header_matches")
            report.update(proxy=str(host), log=observed)
        if mapped:
            if since is None:
                since = time.monotonic()
                runner.dump(out / "control-startup.json", report)
            # Do not close immediately when modules appear: early startup
            # failures can occur after a launcher window has been created.
            if time.monotonic() - since >= 3:
                if host and runner.sha(host) != policy["host_sha256"]:
                    raise RuntimeError("ReShade-only proxy changed during startup")
                runner.dump(out / "control-modules.json", report)
                return policy["mode"] + "_graphics_modules_confirmed"
        else:
            since = None
        time.sleep(.25)
    runner.dump(out / "control-modules.json", report)
    raise TimeoutError("Control graphics modules did not stabilize")


@contextmanager
def fixed_inputs(cfg):
    """Hold verified read locks on staged inputs without duplicating large runtime files."""
    if cfg.get("preview_proxy_input"):
        raise ValueError("A read-only preview cannot launch a game")
    with fixed_hashes(cfg["carrier"]["hashes"]):
        yield


@contextmanager
def fixed_hashes(hashes):
    with ExitStack() as stack:
        for path, digest in hashes.items():
            handle, _ = _open_reader(path)
            stack.callback(_kernel.CloseHandle, handle)
            if _stream(handle)[0] != digest:
                raise ValueError("Fixed input changed before protected launch: " + path)
        yield


def source_frontend(policy, source):
    return Path(policy.get("frontend") or Path(source["path"]).with_name(BRIDGE))


def source_log(policy, source):
    return Path(policy.get("source_log") or source_frontend(policy, source).with_name("ReShade.log"))


def _source_alias(policy, source, pair):
    """One caller-verified package pair. Never read files through a reported alias."""
    host, exe = map(Path, pair)
    actual_host, actual_exe = Path(policy["source_host"]), Path(source["path"])
    if (not host.is_absolute() or not exe.is_absolute() or ".." in host.parts or ".." in exe.parts
            or host.parent != exe.parent or actual_host.parent != actual_exe.parent or host.parent == actual_host.parent
            or host.name.casefold() != actual_host.name.casefold() or exe.name.casefold() != actual_exe.name.casefold()):
        raise ValueError("Invalid preverified source image pair")
    return host, exe


def source_marker(policy, source, observed=None, *, source_alias=None):
    """The final complete bridge announcement identifies the current resource generation."""
    log = source_log(policy, source)
    if not log.is_file():
        return None
    with _plain_path(log, file=True).open("rb") as stream:
        info = os.fstat(stream.fileno())
        fresh = info.st_mtime_ns // 100 + FILETIME_EPOCH >= source["created"]
        if observed is not None:
            observed.update(fresh=fresh, size=info.st_size)
        if not fresh:
            return None
        header = stream.readline(32768).decode("utf-8-sig", errors="replace")
        expected = f"loaded from '{policy['source_host']}' into '{source['path']}'"
        header_matches = expected.casefold() in header.casefold()
        if source_alias is not None:
            host, exe = _source_alias(policy, source, source_alias)
            alternate = f"loaded from '{host}' into '{exe}'"
            header_matches = (header.casefold().count("loaded from '") == 1
                              and (header_matches or alternate.casefold() in header.casefold()))
        if observed is not None:
            observed["header_matches"] = header_matches
        if not header_matches:
            return None
        # The generation is logged only once. A busy scene can append a long
        # effect log after it, so a fixed tail can lose the only binding.
        match = None
        while stream.tell() < info.st_size:
            line = stream.readline(32768)
            if not line:
                break
            if b"NR-BRIDGE source_pid=" in line:
                if not line.endswith(b"\n"):
                    return None
                message = line.decode("utf-8", errors="replace")
                match = MARKER.search(message)
                bits = re.search(r"\bbits=(\d+)\b", message)
    if not match:
        return None
    pid, hwnd, api, child, generation = match.groups()
    if observed is not None:
        observed.update(announcement=dict(pid=int(pid), hwnd=int(hwnd), api=api, carrier_pid=int(child),
                                          generation=int(generation)))
    if int(pid) != source["pid"] or int(hwnd) != source["hwnd"]:
        return None
    if api != policy["api"] or not 0 < int(generation) < 2 ** 64 or not 0 < int(child) < 2 ** 32:
        raise RuntimeError("Unexpected source API or bridge generation: " + str(match.groups()))
    if policy.get("source_bits") and (bits or policy["source_bits"] == 32):
        if not bits or int(bits.group(1)) != policy["source_bits"]:
            raise RuntimeError("Bridge source bitness did not match the selected frontend")
    return int(child), int(generation)


def mapped_images(paths, required, optional, hashes, forbidden):
    """The proxy and native API DLL coexist on both sides of the WOW64 boundary."""
    native = {Path(os.environ["WINDIR"]) / directory / dll
              for directory in ("System32", "SysWOW64")
              for dll in ("dxgi.dll", "opengl32.dll", "d3d9.dll", "d3d10.dll")}
    loaded = [Path(path) for path in paths if Path(path) not in native]
    if any(path.name.casefold() in forbidden for path in loaded):
        raise RuntimeError("Unexpected Nexus module in the wrong process")
    result = {}
    for expected in [*required, *optional]:
        matches = [path for path in loaded if path.name.casefold() == expected.name.casefold()]
        if not matches:
            if expected in required:
                return None
            continue
        if matches != [expected] or runner.sha(expected) != hashes[str(expected)]:
            raise RuntimeError("Carrier module path or hash mismatch: " + str(expected))
        result[str(expected)] = hashes[str(expected)]
    return result


class Carrier:
    def __init__(self, cfg, source, out):
        self.policy = cfg["carrier"]
        self.source = source
        self.out = out
        self.identity = None
        self.lifetime = ExitStack()
        self.times = None
        self.probed_child = None

    def bind(self):
        try:
            self._bind()
        except Exception as error:
            # The worker still owns the source here. Parent recovery often
            # runs after process exit and cannot reconstruct its loaded images.
            try:
                self._record_failure(error)
            except Exception as diagnostic:
                error.add_note("Carrier evidence unavailable: " + repr(diagnostic))
            raise

    def _record_failure(self, error, *, source_alias=None):
        source, policy = self.source, self.policy
        processor = Path(policy["executable"])
        frontend, host = source_frontend(policy, source), Path(policy["source_host"])
        log = source_log(policy, source)
        diagnostics = dict(time=runner.stamp(), error=str(error), api=policy["api"],
                           source_log=dict(path=str(log), exists=log.is_file()),
                           carrier_log=dict(path=str(processor.with_name("ReShade.log")),
                                            exists=processor.with_name("ReShade.log").is_file()))
        try:
            source_marker(policy, source, diagnostics["source_log"], source_alias=source_alias)
        except (OSError, RuntimeError, ValueError) as issue:
            diagnostics["source_log"]["error"] = str(issue)
        names = {"d3d9.dll", "dxgi.dll", "d3d10.dll", "d3d10_1.dll", "d3d11.dll", "d3d12.dll", "opengl32.dll",
                 "vulkan-1.dll", "reshade32.dll", "reshade64.dll", "shaderapidx9.dll", "shaderapivk.dll",
                 "dxvk_d3d9.dll", BRIDGE, BRIDGE32, "nexus-temporal.dll", policy["addon"].casefold()}
        for role, identity, required in (
                ("source", source, [host, frontend, *map(Path, policy.get("source_runtime", ()))]),
                ("carrier", self.probed_child, [processor, processor.parent / "dxgi.dll", processor.parent / policy["addon"]])):
            row = diagnostics[role] = dict(identity=identity)
            if not identity:
                continue
            try:
                row["same_process"] = desktop.same_process(identity)
                if role == "source":
                    row["same_window"] = desktop.window_alive(identity)
                if not row["same_process"]:
                    continue
                paths = [Path(path) for path in desktop.modules(identity)]
                row["modules"] = [str(path) for path in paths if path.name.casefold() in names or path in required]
                if role == "source" and source_alias is not None:
                    alias, _ = _source_alias(policy, source, source_alias)
                    paths = [host if path == alias else path for path in paths]
                row["expected"] = [dict(path=str(path), mapped=path in paths, sha256=policy["hashes"][str(path)])
                                   for path in required]
            except (OSError, RuntimeError, ValueError) as issue:
                row["error"] = str(issue)
        runner.dump(self.out / "carrier-bind-failure.json", diagnostics)

    def _bind(self):
        source = self.source
        if runner.sha(source["path"]) != self.policy["game_sha256"]:
            raise RuntimeError("Game image changed after carrier preflight")
        deadline = time.monotonic() + 12
        while time.monotonic() < deadline:
            if not desktop.window_alive(source):
                raise RuntimeError("Source window changed before carrier verification")
            marker = source_marker(self.policy, source)
            if marker:
                with ExitStack() as lifetime:
                    if self._bind_announced(marker, lifetime):
                        return
            time.sleep(.25)
        raise TimeoutError("Game bridge and matching carrier did not map the expected modules")

    def _bind_announced(self, marker, lifetime, *, source_alias=None):
        source, policy = self.source, self.policy
        pid, generation = marker
        processor = Path(policy["executable"])
        # Retain the original kernel object across the CIM query and collection.
        # A resource change during startup may have already retired this child.
        times = desktop.retain_process_lifetime(lifetime, pid, processor)
        if not times:
            return False
        rows = runner.process_inventory(processor)
        created, exited = times()
        if exited:
            return False
        if (created < source["created"] or len(rows) != 1 or rows[0]["ProcessId"] != pid
                or rows[0].get("ParentProcessId") != source["pid"]
                or Path(rows[0].get("ExecutablePath") or "") != processor
                or not re.fullmatch(r'"' + re.escape(str(processor)) + r'" --session [1-9]\d*',
                                    rows[0].get("CommandLine") or "", flags=re.I)):
            raise RuntimeError("Ambiguous carrier launch or parent identity mismatch")
        identity = dict(pid=pid, created=created, path=str(processor), source_pid=source["pid"],
                        source_hwnd=source["hwnd"], api=policy["api"], generation=generation)
        self.probed_child = identity
        hashes = policy["hashes"]
        frontend = source_frontend(policy, source)
        runtime = [Path(path) for path in policy.get("source_runtime", ())]
        source_paths = desktop.modules(source)
        alias_receipt = {}
        if source_alias is not None:
            alias, exe_alias = _source_alias(policy, source, source_alias)
            host = Path(policy["source_host"])
            alias_receipt["source_alias"] = dict(host=str(alias), executable=str(exe_alias),
                                                 host_mapped=any(Path(path) == alias for path in source_paths))
            # Preserve duplicates and all unrelated images for the normal path and digest checks.
            source_paths = [host if Path(path) == alias else path for path in source_paths]
        game = mapped_images(source_paths, [frontend, Path(policy["source_host"]), *runtime],
                             [], hashes, {policy["addon"].casefold(), "nexus-temporal.dll"})
        for attempt in range(2):
            try:
                paths = desktop.modules(identity)
                break
            except (OSError, RuntimeError) as error:
                if times()[1]:
                    return False
                # A DLL can unload between listing modules and resolving its
                # path. Retry the whole snapshot once on the same live child.
                if attempt or getattr(error, "winerror", None) != 6:  # ERROR_INVALID_HANDLE
                    raise
        child = mapped_images(paths,
                              [processor, processor.parent / "dxgi.dll", processor.parent / policy["addon"]],
                              [Path(name) for name in policy["optional"]], hashes,
                              {BRIDGE, BRIDGE32, frontend.name.casefold(), "nexus-dx10.dll"})
        if not game or not child or source_marker(policy, source, source_alias=source_alias) != marker or times()[1]:
            return False
        self.identity, self.times, self.lifetime = identity, times, lifetime.pop_all()
        self.require_current()
        runner.dump(self.out / "loaded-module.json", dict(time=runner.stamp(), pid=source["pid"],
                    path=str(frontend), sha256=hashes[str(frontend)]))
        runner.dump(self.out / "carrier-process.json", dict(time=runner.stamp(), source=source,
                    carrier=identity, source_modules=game, carrier_modules=child, game_sha256=policy["game_sha256"],
                    **alias_receipt))
        return True

    def require_current(self):
        if (not self.identity or self.times()[1] or not desktop.same_process(self.identity)
                or not desktop.window_alive(self.source)):
            raise RuntimeError("Carrier or game identity changed during capture")

    def confirm_exit(self):
        if not self.identity:
            return
        if not desktop.wait_exit(self.identity, 5):
            raise TimeoutError("Carrier remained alive after game exit")
        created, exited = self.times()
        if created != self.identity["created"] or not exited:
            raise RuntimeError("Original carrier exit is unconfirmed")
        runner.dump(self.out / "carrier-exit.json", dict(time=runner.stamp(), carrier=self.identity, exited=exited))

    def close(self):
        self.lifetime.close()
