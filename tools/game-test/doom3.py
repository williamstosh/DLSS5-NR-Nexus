"""Protected DOOM 3 Store activation, native observation or isolated x64 WGL/Carrier capture."""

import argparse
from contextlib import ExitStack, contextmanager
import ctypes as ct
from ctypes import wintypes as wt
import json
import hashlib
import os
from pathlib import Path
import re
import stat
import subprocess
import threading
import time
import uuid
from xml.etree import ElementTree as ET

import guard


ROOT = Path(__file__).resolve().parents[2]
FAMILY = "BethesdaSoftworks.Doom32004_3275kfvn8vcwc"
AUMID = FAMILY + "!Game"
GAME = "Doom3.exe"
LAUNCHER = "GameLaunchHelper.exe"
MONITOR = ROOT / "build/Release/NR-Nexus/monitor/nexus-presentmon.exe"
GRAPHICS = {"d3d9.dll", "d3d10.dll", "d3d10_1.dll", "d3d11.dll", "d3d12.dll", "dxgi.dll",
            "opengl32.dll", "vulkan-1.dll", "nvoglv64.dll", "atio6axx.dll", "ig9icd64.dll"}
GUID = ct.c_ubyte * 16
CONFIG = Path("id Software/DOOM 3/base/D3Config.cfg")
DISPLAY_KEYS = ("r_windowWidth", "r_windowHeight", "r_customWidth", "r_customHeight", "r_fullscreen")
EARLY = "nexus-wgl64.dll"
PROXY = "opengl32.dll"


def registration():
    command = r"""
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
$p = @(Get-AppxPackage -Name 'BethesdaSoftworks.Doom32004')
if ($p.Count -ne 1 -or $p[0].Status -ne 'Ok' -or $p[0].SignatureKind -ne 'Store' -or
    $p[0].IsDevelopmentMode -or $p[0].Architecture -ne 'X64') { throw 'Expected one healthy x64 Store package.' }
$p = $p[0]
$app = @((Get-AppxPackageManifest -Package $p.PackageFullName).Package.Applications.Application)
if ($app.Count -ne 1 -or $app[0].Id -ne 'Game' -or $app[0].Executable -ne 'GameLaunchHelper.exe' -or
    $app[0].EntryPoint -ne 'Windows.FullTrustApplication') { throw 'Unexpected Xbox activation contract.' }
@{family=$p.PackageFamilyName; full=$p.PackageFullName; version=$p.Version.ToString(); publisher=$p.Publisher;
  location=$p.InstallLocation; sid=[Security.Principal.WindowsIdentity]::GetCurrent().User.Value;
  documents=[Environment]::GetFolderPath('MyDocuments')} | ConvertTo-Json -Compress
"""
    result = subprocess.run(["pwsh.exe", "-NoProfile", "-NonInteractive", "-Command", command],
                            check=True, capture_output=True, timeout=25, creationflags=subprocess.CREATE_NO_WINDOW)
    package = json.loads(result.stdout.decode("utf-8-sig"))
    if package["family"] != FAMILY or Path(package["location"]).name != package["full"]:
        raise ValueError("Unexpected DOOM 3 registration")
    return package


def manifests(content, package):
    appx = content / "appxmanifest.xml"
    game = content / "MicrosoftGame.Config"
    identity = dict(Name=FAMILY.split("_")[0], Publisher=package["publisher"], Version=package["version"])
    for path in (appx, game):
        root = ET.parse(guard._plain_path(path, file=True)).getroot()
        actual = root.find("{*}Identity")
        if actual is None or any(actual.get(key) != value for key, value in identity.items()):
            raise ValueError("Package identity differs from installation")
        if path == appx:
            apps = root.findall("{*}Applications/{*}Application")
            if (actual.get("ProcessorArchitecture") != "x64" or len(apps) != 1 or apps[0].get("Id") != "Game"
                    or apps[0].get("Executable", "").casefold() != LAUNCHER.casefold()):
                raise ValueError("Unexpected package launcher")
        else:
            games = root.findall("ExecutableList/Executable")
            if (len(games) != 1 or games[0].get("Id") != "Game" or games[0].get("Name") != GAME
                    or root.findtext("DesktopRegistration/ProcessorArchitecture") != "x64"):
                raise ValueError("Unexpected game executable")
    return appx, game


def saved_games():
    folder = GUID.from_buffer_copy(uuid.UUID("4c5c32ff-bb9d-43b0-b5b4-2d72e54eaaa4").bytes_le)
    output = wt.LPWSTR()
    ct.OleDLL("shell32").SHGetKnownFolderPath(ct.byref(folder), 0x4000, None, ct.byref(output))
    try:
        return Path(output.value)
    finally:
        ct.WinDLL("ole32").CoTaskMemFree(output)


def verify_data_root(path, expected, mapping):
    # Only accept the specific Store-managed, per-user volume mapping.
    # No write, backup or restoration follows a directory junction.
    if mapping is None:
        guard._plain_path(path)
    elif Path(mapping.removeprefix("\\\\?\\")) != expected:
        raise ValueError("Unexpected Store user-data junction")


def profile_data(folder):
    """Only the known, independent config may be present. Do not walk a save tree."""
    base = guard._plain_path(folder / "base")
    cfg = base / CONFIG.name
    if set(folder.iterdir()) != {base} or not base.is_dir() or set(base.iterdir()) != {cfg}:
        raise ValueError("Unexpected DOOM 3 profile, saves or additional configuration")
    info = guard._plain_path(cfg, file=True).stat()
    if info.st_nlink != 1 or not 0 < info.st_size <= 1024 * 1024:
        raise ValueError("Expected an independent DOOM 3 configuration")
    return cfg


def user_data(content, package):
    local = Path(os.environ["LOCALAPPDATA"])
    profile = guard._plain_path(local / "Packages" / FAMILY)
    system = Path(content.anchor) / "WpSystem" / package["sid"] / "AppData/Local/Packages" / FAMILY
    counts = {}
    names = ("AppData", "LocalState", "LocalCache", "RoamingState", "SystemAppData", "Settings")
    if any(path.name not in (*names, "AC", "TempState") for path in profile.iterdir()):
        raise ValueError("Unrecognized Xbox user-data directory")
    for name in (*names, "AC", "TempState"):
        path = profile / name
        if name in ("AC", "TempState") and not path.exists():
            continue
        info = path.lstat()
        mapping = (os.readlink(path) if info.st_reparse_tag == stat.IO_REPARSE_TAG_MOUNT_POINT else None)
        verify_data_root(path, system / name, mapping)
        if name in ("AC", "TempState"):
            continue  # Store-managed cache roots. Never traverse, lock or restore their contents.
        if name == "Settings":
            # These are Windows-managed files. Never lock or restore the package hive.
            if any(p.name.casefold() not in ("settings.dat", "roaming.lock") or not stat.S_ISREG(p.lstat().st_mode)
                   or p.lstat().st_file_attributes & guard.FILE_ATTRIBUTE_REPARSE_POINT for p in path.iterdir()):
                raise ValueError("Unrecognized package settings data")
        elif name == "SystemAppData":
            # This is opaque Store-managed state. Never descend into wgs or Helium.
            entries = list(path.iterdir())
            if any(item.name not in ("Helium", "wgs") or not stat.S_ISDIR(item.lstat().st_mode)
                   or item.lstat().st_file_attributes & guard.FILE_ATTRIBUTE_REPARSE_POINT for item in entries):
                raise ValueError("Unrecognized Xbox system data")
            counts[name] = sorted(item.name for item in entries)
        else:
            counts[name] = sum(1 for _ in path.iterdir())
    for number, base in enumerate((saved_games(), local, Path(os.environ["APPDATA"]), Path(package["documents"]))):
        if not base.is_absolute():
            raise ValueError("Missing user data root")
        for title in ("DOOM 3", "DOOM3", "DOOM 3 BFG", "DOOM 3 BFG Edition", "DOOM3BFG"):
            folder = guard._plain_path(base / "id Software" / title)
            if folder.exists():
                if number or title != "DOOM 3":
                    raise ValueError("Unrecognized DOOM 3 profile")
                counts["config"] = str(profile_data(folder))
    return counts


def display_config(raw, width, height):
    # Preserve all bindings, unknown cvars, encoding, line endings and swap interval byte-for-byte.
    settings = {}
    for name in DISPLAY_KEYS:
        prefix = rb"[ \t]*seta?[ \t]+" + re.escape(name.encode("ascii")) + rb"[ \t]+"
        lines = list(re.finditer(rb"(?im)^" + prefix + rb"[^\r\n]*", raw))
        match = re.fullmatch(prefix + rb'"(-?\d+)"[ \t]*', lines[0][0], re.I) if len(lines) == 1 else None
        if not match:
            raise ValueError("Ambiguous or missing DOOM 3 setting: " + name)
        settings[name] = int(match[1])
        if width and name != "r_fullscreen":
            value = width if name.endswith("Width") else height
            start = lines[0].start() + match.start(1)
            raw = raw[:start] + str(value).encode("ascii") + raw[start + len(match[1]):]
    if settings["r_fullscreen"] != 0:
        raise ValueError("Expected DOOM 3's windowed configuration; refusing to change an existing fullscreen request")
    return raw, settings


def config_plan(data, width, height):
    if bool(width) != bool(height) or (width and not (320 <= width <= 8192 and 200 <= height <= 8192)):
        raise ValueError("Specify a supported width and height together")
    if not data.get("config"):
        if width:
            raise ValueError("A protected resolution change requires the existing D3Config.cfg")
        return None
    path = guard._plain_path(data["config"], file=True)
    info = path.stat()
    if path != saved_games() / CONFIG or (width and info.st_file_attributes & stat.FILE_ATTRIBUTE_READONLY):
        raise ValueError("Unexpected or read-only DOOM 3 configuration")
    raw = path.read_bytes()
    changed, values = display_config(raw, width, height)
    return dict(path=str(path), identity=[info.st_dev, info.st_ino], mtime_ns=info.st_mtime_ns,
                sha256=hashlib.sha256(raw).hexdigest(), selected_sha256=hashlib.sha256(changed).hexdigest(),
                width=width, height=height, original=values)


def window_arguments(config):
    width, height = (config or {}).get("width"), (config or {}).get("height")
    if type(width) is not int or type(height) is not int or not (320 <= width <= 8192 and 200 <= height <= 8192):
        raise ValueError("SetWindowArgs requires validated display dimensions")
    return (f"+set r_windowWidth {width} +set r_windowHeight {height} "
            f"+set r_customWidth {width} +set r_customHeight {height} +set r_fullscreen 0")


def child_arguments(command, expected):
    """Report only the requested contiguous display tokens, never arbitrary launcher arguments."""
    if not command or not expected:
        return None
    shell = ct.WinDLL("shell32", use_last_error=True)
    parse = shell.CommandLineToArgvW
    parse.argtypes, parse.restype = [wt.LPCWSTR, ct.POINTER(ct.c_int)], ct.POINTER(wt.LPWSTR)
    count = ct.c_int()
    argv = parse(command, ct.byref(count))
    if not argv:
        return None
    try:
        wanted = expected.split()
        actual = argv[1:count.value]
        return any(actual[i:i + len(wanted)] == wanted for i in range(len(actual) - len(wanted) + 1))
    finally:
        free = ct.WinDLL("kernel32").LocalFree
        free.argtypes, free.restype = [ct.c_void_p], ct.c_void_p
        free(argv)


def bridge_plan(args):
    import carrier_capture
    import xonotic
    candidate = xonotic.project_path(args.candidate)
    depot = xonotic.project_path(args.official)
    if not xonotic.official_layout(depot) or not args.wgl:
        raise ValueError("A complete official ReShade and x64 WGL component are required")
    links = list(xonotic.candidate_links(candidate, 64, True, depot))
    indexed = {Path(item["relative"]): item for item in links}
    source = indexed[Path(PROXY)]
    if (source["source"] != indexed[xonotic.PROCESSOR.parent / "dxgi.dll"]["source"]
            or xonotic.PROCESSOR.parent / carrier_capture.MONITOR not in indexed):
        raise ValueError("Expected the same official x64 host on both sides and the matching collector")
    host = xonotic.official_host(Path(source["source"]), 64, source["sha256"])
    build = xonotic.verified_bridge(candidate, indexed, 64, True)
    wgl = json.loads(args.wgl)
    links.extend(xonotic.component_links(candidate, build, wgl, 64))
    settings = xonotic.carrier_settings(xonotic.project_path(args.ini) if args.ini else None)
    return dict(links=links, host=host, bridge=build, wgl_component=wgl, settings=settings,
                fullscreen_mode=args.fullscreen_mode or "follow", source=dict(bits=64, sha256=None),
                capture_seconds=args.seconds, reflex=args.reflex)


def control_plan(args):
    import xonotic
    if not args.official or any((args.candidate, args.wgl, args.ini, args.fullscreen_mode, args.reflex)):
        raise ValueError("ReShade-only control cannot install a Bridge, WGL proxy or add-on")
    path = xonotic.project_path(args.official) / "ReShade64.dll"
    image = xonotic.image(path, 64)
    return dict(host=xonotic.official_host(path, 64, image["sha256"]))


def content_directory(content):
    path = guard._plain_path(content)
    if path.parts[1:] != ("XboxGames", "DOOM 3", "Content"):
        raise ValueError("Expected the Xbox DOOM 3 Content directory")
    return path


def plan(content, args=None):
    # Fail before activation if the existing sidecar reader cannot load.
    import carrier_capture  # noqa: F401
    import runner
    content = content_directory(content)
    package = registration()
    files = manifests(content, package)
    for entry in content.iterdir():
        if (entry.name.lower() in GRAPHICS | {"version.dll", "dinput8.dll", "winmm.dll", "nr-nexus",
                                             "nr-nexus-carrier", EARLY, "gshade.ini"}
                or entry.suffix.lower() in (".addon", ".addon32", ".addon64")
                or entry.name.casefold().startswith("reshade")):
            raise ValueError("Only an unmodified game directory can be observed")
    data = user_data(content, package)
    if (not isinstance(data.get("SystemAppData"), list)
            or any(v for k, v in data.items() if k not in ("SystemAppData", "config"))):
        raise ValueError("Existing Xbox or game data: requires a separate protection plan")
    configuration = config_plan(data, getattr(args, "width", 0), getattr(args, "height", 0))
    arguments = window_arguments(configuration) if getattr(args, "set_window_args", False) else None
    region = None
    if getattr(args, "hdr_region_dll", None):
        import hdr_region
        region = hdr_region.prepare(ROOT, args.hdr_region_dll)
    bridge = bridge_plan(args) if getattr(args, "candidate", None) else None
    control = control_plan(args) if getattr(args, "reshade_only", False) else None
    if (bridge or control) and not configuration:
        raise ValueError("Initialize the Store profile before deploying a test host")
    conflict = "Name='Doom3.exe' OR Name='GameLaunchHelper.exe' OR Name='nexus-presentmon.exe'"
    if bridge:
        conflict += " OR Name='nexus-carrier.exe'"
    if runner.query_processes(conflict):
        raise RuntimeError("Pre-existing game, launcher, Carrier or collector")
    # The Store may deny opening the game's binary. Do not alter its ACL:
    # runtime identity comes from the activation receipt and package on the held handle.
    binaries = {}
    for image in (GAME, LAUNCHER):
        info = guard._plain_path(content / image, file=True).stat()
        binaries[image] = [info.st_dev, info.st_ino, info.st_size, info.st_mtime_ns]
    return dict(package=package["full"], aumid=AUMID, roots=[str(content), package["location"]],
                data=data, binaries=binaries, hashes={str(p): runner.sha(p) for p in files}, configuration=configuration,
                bridge=bridge, reshade_only=control, window_arguments=arguments, hdr_region=region,
                pre_roll_seconds=getattr(args, "pre_roll", 0),
                monitor_sha256=None if bridge else runner.sha(guard._plain_path(MONITOR, file=True)))


def file_identity(path):
    info = guard._plain_path(path, file=True).stat()
    return [info.st_dev, info.st_ino]


@contextmanager
def protected_config(config, out, before_restore=None):
    """The game can read this test's settings but cannot overwrite the player's file."""
    if not config:
        yield
        return
    import runner
    path = Path(config["path"])
    if path != saved_games() / CONFIG or out.drive.casefold() != "d:":
        raise ValueError("Unexpected configuration or backup destination")
    directory = out / "profile"
    expected = config["sha256"]
    modified = config["mtime_ns"]

    def verify(entry, record, handle):
        if (handle is None or entry["identity"] != config["identity"] or file_identity(path) != config["identity"]
                or record["observed_sha256"] != expected or record["observed_mtime_ns"] != modified):
            raise RuntimeError("Concurrent DOOM 3 config change; preserving both versions without overwriting")

    with guard.restorable_settings([path], directory, before_restore=before_restore, verify_held=verify):
        entry, = json.loads((directory / "before.json").read_text(encoding="utf-8"))
        if any(entry[key] != config[key] for key in ("path", "sha256", "identity", "mtime_ns")):
            raise ValueError("DOOM 3 configuration changed during backup")
        raw = Path(entry["backup_path"]).read_bytes()
        selected, _ = display_config(raw, config["width"], config["height"])
        if hashlib.sha256(selected).hexdigest() != config["selected_sha256"]:
            raise ValueError("DOOM 3 configuration differs from the selected profile")
        if selected != raw:
            handle = guard._config_handle(path, guard.GENERIC_READ | guard.GENERIC_WRITE, guard.OPEN_EXISTING)
            wrote = False
            try:
                if (file_identity(path) != config["identity"] or path.stat().st_mtime_ns != modified
                        or guard._stream(handle) != (expected, len(raw))):
                    raise RuntimeError("Concurrent modification before selecting the test resolution")
                if not guard._kernel.SetFilePointerEx(handle, 0, None, 0):
                    raise ct.WinError(ct.get_last_error())
                count = wt.DWORD()
                wrote = True
                if (not guard._kernel.WriteFile(handle, selected, len(selected), ct.byref(count), None)
                        or count.value != len(selected) or not guard._kernel.SetEndOfFile(handle)
                        or not guard._kernel.FlushFileBuffers(handle)
                        or guard._stream(handle) != (config["selected_sha256"], len(selected))):
                    raise OSError("Could not write and verify the selected DOOM 3 resolution")
            finally:
                try:
                    # Even a short write belongs to this exclusive handle.
                    if wrote:
                        expected = guard._stream(handle)[0]
                finally:
                    guard._kernel.CloseHandle(handle)
                if wrote:
                    modified = path.stat().st_mtime_ns
        lock, _ = guard._open_reader(path)
        try:
            if (file_identity(path) != config["identity"] or path.stat().st_mtime_ns != modified
                    or guard._stream(lock) != (config["selected_sha256"], len(selected))):
                raise RuntimeError("DOOM 3 configuration changed before activation")
            # Independently exercise an ordinary reader while the immutable lock is held.
            if runner.sha(path) != expected:
                raise RuntimeError("Selected DOOM 3 config is not readable under the test lock")
            runner.dump(directory / "selected.json", dict(sha256=expected, mtime_ns=modified, shared_read=True,
                        writes_blocked=True, width=config["width"], height=config["height"]))
            yield
        finally:
            guard._kernel.CloseHandle(lock)


def setup_bridge(out, bridge):
    import xonotic
    cfg = xonotic.carrier_config(bridge, out)
    wgl = bridge["wgl_component"]
    cfg["carrier"]["source_runtime"] = [str(out / EARLY)]
    with (out / "ReShade.ini").open("x", encoding="ascii") as ini:
        ini.write(xonotic.source_ini(bridge["fullscreen_mode"], wgl=wgl))
    with (out / xonotic.PROCESSOR.parent / "ReShade.ini").open("x", encoding="ascii") as ini:
        ini.write(xonotic.COMMON_INI + "[RenoDX.DLSS5.Update]\nAutoCheck=0\n[RenoDX.DLSS5]\n")
        for key, value in bridge["settings"].items():
            ini.write(f"{key}={value}\n")
        ini.write("[NR-Nexus-Bridge]\nStatistics=1\n")
    return cfg


def check_control_base(out):
    import configparser
    ini = configparser.RawConfigParser(strict=False, allow_no_value=True)
    ini.read(guard._plain_path(out / "ReShade.ini", file=True), encoding="utf-8-sig")
    if (ini.defaults() or any(section.casefold() in ("addon", "proxy", "install") for section in ini.sections())
            or any(p.name.casefold() == "nr-nexus-carrier" or p.suffix.casefold() in (".addon", ".addon32", ".addon64")
                   or p.suffix.casefold() == ".dll" and p.name.casefold() != PROXY for p in out.iterdir())):
        raise ValueError("Non-isolated ReShade-only base directory")


def setup_control(out, control):
    import xonotic
    proxy = guard._plain_path(out / PROXY, file=True)
    if not proxy.samefile(control["host"]["path"]):
        raise ValueError("ReShade-only proxy is not the verified test input")
    with (out / "ReShade.ini").open("x", encoding="ascii") as ini:
        ini.write(xonotic.COMMON_INI)
    check_control_base(out)
    return dict(carrier=dict(hashes={str(proxy): control["host"]["dllSha256"]}))


@contextmanager
def deploy_host(content, out, cfg, before_restore=None):
    """The Store installation receives two owned new files only, never links into the test depot."""
    import bridge_deploy
    import runner
    content = content_directory(content)
    proxy = out / PROXY
    payload = {"ReShade.ini": f"[INSTALL]\r\nBasePath={out}\r\n".encode("utf-8"), PROXY: proxy.read_bytes()}
    policy = cfg["carrier"]
    if hashlib.sha256(payload[PROXY]).hexdigest() != policy["hashes"][str(proxy)]:
        raise ValueError("Changed staged official OpenGL host")
    records = {name: dict(sha256=hashlib.sha256(data).hexdigest()) for name, data in payload.items()}
    state = dict(content=str(content), files=records, phase="preparing")
    journal = out / "deployment.json"

    def publish():
        runner.dump(journal, state)

    publish()
    try:
        with ExitStack() as locks:
            for name, data in payload.items():
                bridge_deploy._install(content / name, data, records[name], publish, locks)
            policy["source_host"] = str(content / PROXY)
            policy["hashes"][policy["source_host"]] = records[PROXY]["sha256"]
            state["phase"] = "deployed"
            publish()
            yield
    finally:
        if before_restore:
            before_restore()
        # Validate every identity and digest before marking any file for deletion.
        with ExitStack() as locks:
            handles = []
            for name, record in records.items():
                if "identity" not in record:
                    continue
                path = content / name
                handle = guard._config_handle(path, guard.GENERIC_READ | guard.DELETE, guard.OPEN_EXISTING)
                locks.callback(guard._kernel.CloseHandle, handle)
                if (bridge_deploy._identity(handle) != record["identity"]
                        or guard._stream(handle)[0] != record["sha256"]):
                    raise RuntimeError("Recovery refused for changed or unowned temporary game file: " + name)
                handles.append(handle)
            for handle in handles:
                bridge_deploy._delete_on_close(handle, True)
        if any((content / name).exists() for name, record in records.items() if "identity" in record):
            raise RuntimeError("Temporary DOOM 3 deployment was not restored")
        state["phase"] = "restored"
        publish()


def activate(stack, target):
    # IApplicationActivationManager::ActivateApplication, AO_NONE. Its PID
    # identifies the contract recipient, not necessarily the final game.
    arguments = window_arguments(target["configuration"]) if target.get("window_arguments") else None
    if arguments != target.get("window_arguments"):
        raise ValueError("Unexpected Store activation arguments")
    ole = ct.OleDLL("ole32")
    ole.CoInitializeEx(None, 0)
    try:
        clsid = GUID.from_buffer_copy(uuid.UUID("45ba127d-10a8-46ea-8ab7-56ea9078943c").bytes_le)
        iid = GUID.from_buffer_copy(uuid.UUID("2e941141-7f97-4756-ba1d-9decde894a3d").bytes_le)
        manager = ct.c_void_p()
        ole.CoCreateInstance(ct.byref(clsid), None, 4, ct.byref(iid), ct.byref(manager))
        vtable = ct.cast(manager, ct.POINTER(ct.POINTER(ct.c_void_p))).contents
        try:
            call = ct.WINFUNCTYPE(wt.LONG, ct.c_void_p, wt.LPCWSTR, wt.LPCWSTR, wt.DWORD, ct.POINTER(wt.DWORD))(vtable[3])
            pid = wt.DWORD()
            before = time.time_ns() // 100 + 116444736000000000
            result = call(manager, AUMID, arguments, 0, ct.byref(pid))
            after = time.time_ns() // 100 + 116444736000000000
            if result or not pid.value:
                raise RuntimeError(f"Xbox activation failed ({result:#x})")
            # Retain the exact recipient before releasing COM. Xbox can
            # relinquish its helper as soon as the game starts.
            return dict(pid=pid.value, before=before, after=after, requested=arguments), hold(stack, pid.value, target)
        finally:
            ct.WINFUNCTYPE(wt.ULONG, ct.c_void_p)(vtable[2])(manager)
    finally:
        ct.WinDLL("ole32").CoUninitialize()


def hold(stack, pid, target):
    import desktop
    handle = desktop.k.OpenProcess(desktop.QUERY_SYNC, False, pid)
    if not handle:
        raise ct.WinError(ct.get_last_error())
    stack.callback(desktop.k.CloseHandle, handle)
    path = desktop._path(handle)
    name = ct.create_unicode_buffer(256)
    size = wt.UINT(len(name))
    read = desktop.k.GetPackageFullName
    read.argtypes = [wt.HANDLE, ct.POINTER(wt.UINT), wt.LPWSTR]
    if not path or read(handle, ct.byref(size), name) or name.value != target["package"]:
        raise ValueError("Cannot bind process to registered package")
    if Path(path) not in {Path(root) / exe for root in target["roots"] for exe in (GAME, LAUNCHER)}:
        raise ValueError("Activation returned an unexpected image")
    return handle, dict(pid=pid, path=path, created=desktop._process_times(handle)[0])


def proven(receipt, root, leaf, parent=None, root_exit=0):
    if (not receipt["pid"] or root["pid"] != receipt["pid"]
            or not receipt["before"] <= root["created"] <= receipt["after"]
            or Path(leaf["path"]).name.casefold() != GAME.casefold()):
        return False
    if root["pid"] == leaf["pid"]:
        return root["created"] == leaf["created"] and root["path"] == leaf["path"]
    return (Path(root["path"]).name.casefold() == LAUNCHER.casefold()
            and root["pid"] == parent and root["created"] < leaf["created"]
            and (not root_exit or leaf["created"] <= root_exit))


def game_image_matches(target, actual, reported):
    # The Store can report WindowsApps to CIM while the held process handle
    # names the Xbox Content directory. Never expand this to a basename match.
    actual, reported = Path(actual), Path(reported or "")
    if actual == reported:
        return True
    roots = [Path(root) for root in target.get("roots", ())]
    return (len(roots) == 2 and all(root.is_absolute() for root in roots)
            and roots[1].name == target.get("package") and target.get("aumid") == AUMID
            and {actual, reported} == {root / GAME for root in roots})


def bind(stack, target, out):
    import desktop
    import runner
    receipt, (handle, root) = activate(stack, target)
    runner.dump(out / "activation.json", dict(receipt=receipt, recipient=root))
    if not receipt["before"] <= root["created"] <= receipt["after"]:
        raise RuntimeError("Activation recipient did not originate in this request")
    if Path(root["path"]).name.casefold() == GAME.casefold():
        if proven(receipt, root, root) and desktop.same_process(root):
            if target.get("window_arguments"):
                row, metrics = runner.steam_launch_parent(root["pid"])
                command = row.get("CommandLine") if (row and metrics and row.get("ProcessId") == root["pid"]
                          and metrics["created"] == root["created"] and desktop._same_handle(handle, root)) else None
                runner.dump(out / "child-arguments.json", dict(
                    pid=root["pid"], created=root["created"], requested=target["window_arguments"],
                    observed=child_arguments(command, target["window_arguments"])))
            return handle, root
        raise RuntimeError("Activation recipient predates the request or changed identity")
    deadline = time.monotonic() + 90
    while time.monotonic() < deadline:
        rows = runner.process_inventory(GAME)
        if not rows:
            if desktop._process_times(handle)[1]:
                break
            time.sleep(.25)
            continue
        if len(rows) != 1:
            raise RuntimeError("Ambiguous game identity")
        child, leaf = hold(stack, rows[0]["ProcessId"], target)
        row, metrics = runner.steam_launch_parent(leaf["pid"])
        born, exited, _, _ = desktop._process_times(handle)
        if (row and metrics and row.get("ProcessId") == leaf["pid"] == rows[0]["ProcessId"]
                and metrics["created"] == leaf["created"] and born == root["created"]
                and proven(receipt, root, leaf, row.get("ParentProcessId"), exited)
                and game_image_matches(target, leaf["path"], row.get("ExecutablePath"))
                and desktop.same_process(leaf) and desktop._same_handle(child, leaf)):
            # Keep the held path for desktop identity checks and teardown.
            if target.get("window_arguments"):
                runner.dump(out / "child-arguments.json", dict(
                    pid=leaf["pid"], created=leaf["created"], requested=target["window_arguments"],
                    observed=child_arguments(row.get("CommandLine"), target["window_arguments"])))
            return child, leaf
        break
    raise RuntimeError("No verified launcher-to-game lifetime overlap")


def owned_windows(owned):
    """Enumerate the held process's top-level HWNDs, including its hidden bootstrap context."""
    import desktop
    user = desktop.u
    rows = []
    user.GetClassNameW.argtypes = [wt.HWND, wt.LPWSTR, ct.c_int]
    user.GetWindowRect.argtypes = [wt.HWND, ct.POINTER(wt.RECT)]
    user.IsWindowEnabled.argtypes = [wt.HWND]

    @ct.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
    def collect(hwnd, _):
        pid = wt.DWORD()
        tid = user.GetWindowThreadProcessId(hwnd, ct.byref(pid))
        if not tid or pid.value != owned["pid"]:
            return True
        name, rect, client = ct.create_unicode_buffer(256), wt.RECT(), wt.RECT()
        if (not user.GetClassNameW(hwnd, name, len(name)) or not user.GetWindowRect(hwnd, ct.byref(rect))
                or not user.GetClientRect(hwnd, ct.byref(client))):
            return True
        row = dict(hwnd=int(hwnd), thread=tid, window_class=name.value, visible=bool(user.IsWindowVisible(hwnd)),
                   enabled=bool(user.IsWindowEnabled(hwnd)),
                   foreground=user.GetForegroundWindow() == hwnd, minimized=bool(user.IsIconic(hwnd)),
                   hung=bool(user.IsHungAppWindow(hwnd)), client_size=[client.right, client.bottom],
                   rect=[rect.left, rect.top, rect.right, rect.bottom])
        if user.GetWindowThreadProcessId(hwnd, ct.byref(pid)) == tid and pid.value == owned["pid"]:
            rows.append(row)
        return True

    if not user.EnumWindows(collect, 0):
        raise ct.WinError(ct.get_last_error())
    return sorted(rows, key=lambda row: row["hwnd"])


def main_window(rows):
    # DOOM 3 registers D3_WinConsole and D3_WGL_FAKE before its game window.
    games = [row for row in rows if row["window_class"] == "D3" and row["visible"]]
    if (len(games) != 1 or games[0]["hung"] or not games[0].get("enabled", True)
            or games[0]["minimized"] or min(games[0]["client_size"]) < 128):
        return None
    return games[0]


class WindowTimeline:
    """Record changes during startup, measurement and close without inspecting other applications."""
    def __init__(self, handle, owned, out):
        self.handle, self.owned, self.out = handle, owned, out
        self.stop = threading.Event()
        self.thread = threading.Thread(target=self.watch, name="doom3-owned-window", daemon=True)
        self.current = self.error = None
        self.closing = None

    def watch(self):
        import desktop
        previous = stable = None
        next_tick = 0
        start = time.monotonic()
        try:
            with (self.out / "window-timeline.jsonl").open("x", encoding="utf-8") as stream:
                while not self.stop.is_set() and desktop._same_handle(self.handle, self.owned):
                    rows = owned_windows(self.owned)
                    try:
                        modules = sorted(p for p in desktop.modules(self.owned)
                                         if Path(p).name.casefold() in GRAPHICS | {EARLY, "nexus-temporal.dll"}
                                         or Path(p).suffix.casefold() in (".addon", ".addon32", ".addon64"))
                        error = None
                    except (OSError, RuntimeError) as issue:
                        modules, error = [], str(issue)
                    if not desktop._same_handle(self.handle, self.owned):
                        break
                    record = dict(windows=rows, graphics_modules=modules, module_error=error)
                    now = time.monotonic()
                    closing = self.closing
                    if previous != record or (closing and now >= next_tick):
                        row = dict(record, pid=self.owned["pid"], created=self.owned["created"],
                                   elapsed_ms=round((now - start) * 1000), time_ns=time.time_ns())
                        if closing:
                            created, _, kernel, user = desktop._process_times(self.handle)
                            if created != self.owned["created"]:
                                raise RuntimeError("Original process changed during close")
                            row.update(close_elapsed_ms=round((now - closing) * 1000),
                                       kernel_100ns=kernel, user_100ns=user)
                            next_tick = now + 1
                        stream.write(json.dumps(row) + "\n")
                        stream.flush()
                        previous = record
                    main = main_window(rows)
                    key = (main["hwnd"], main["client_size"]) if main else None
                    if key != stable:
                        stable, since = key, now
                    self.current = (main, since) if main else None
                    self.stop.wait(.15)
        except Exception as error:
            self.error = error
        finally:
            self.current = None

    def close(self):
        self.stop.set()
        self.thread.join(3)
        if self.thread.is_alive() or self.error:
            raise RuntimeError("Incomplete DOOM 3 window timeline") from self.error

    def wait_main(self):
        import desktop
        deadline = time.monotonic() + 60
        while time.monotonic() < deadline and desktop._same_handle(self.handle, self.owned):
            if self.error:
                raise RuntimeError("Cannot observe the DOOM 3 process") from self.error
            snapshot = self.current
            if snapshot and time.monotonic() - snapshot[1] >= 2:
                main = main_window(owned_windows(self.owned))
                if (main and main["hwnd"] == snapshot[0]["hwnd"]
                        and main["client_size"] == snapshot[0]["client_size"]):
                    window = dict(self.owned, hwnd=main["hwnd"])
                    if desktop.window_alive(window):
                        return window
            time.sleep(.1)
        raise RuntimeError("No stable, unique D3 game window before process exit or timeout")


def exit_receipt(handle, owned):
    import desktop
    created, exited = desktop._process_times(handle)[:2]
    read_pid = desktop.k.GetProcessId
    read_pid.argtypes, read_pid.restype = [wt.HANDLE], wt.DWORD
    code = wt.DWORD()
    read = desktop.k.GetExitCodeProcess
    read.argtypes, read.restype = [wt.HANDLE, ct.POINTER(wt.DWORD)], wt.BOOL
    if (read_pid(handle) != owned["pid"] or created != owned["created"] or not exited
            or desktop._running(handle) or not read(handle, ct.byref(code))):
        raise RuntimeError("Cannot attribute the game exit code to the held process")
    return dict(pid=owned["pid"], created=created, exited=exited, exit_code=code.value,
                exit_hex=f"0x{code.value:08X}", duration_ms=(exited - created) / 10000)


def observe(handle, window, out, seconds):
    import carrier_capture
    import desktop
    import runner
    machine, native = wt.WORD(), wt.WORD()
    inspect = desktop.k.IsWow64Process2
    inspect.argtypes = [wt.HANDLE, ct.POINTER(wt.WORD), ct.POINTER(wt.WORD)]
    if not desktop._same_handle(handle, window) or not inspect(handle, ct.byref(machine), ct.byref(native)):
        raise RuntimeError("Cannot verify the game's machine type")
    result = dict(pid=window["pid"], created=window["created"], hwnd=window["hwnd"],
                  machine=machine.value, native_machine=native.value,
                  bits={0x14c: 32, 0x8664: 64, 0xaa64: 64}.get(machine.value or native.value),
                  graphics_api=None, graphics_modules=None, displayed_route=None)
    desktop.ensure_foreground(window)
    try:
        result["graphics_modules"] = sorted({Path(p).name.lower() for p in desktop.modules(window)
                                             if Path(p).name.lower() in GRAPHICS})
    except OSError as error:
        result["module_error"] = error.winerror
    runner.dump(out / "window.json", result)
    hz = carrier_capture.clock("QueryPerformanceFrequency")
    with carrier_capture.collector(MONITOR, window, hz, out, time.monotonic() + 15, False) as collector:
        desktop.require_foreground(window, "capture")
        begin = carrier_capture.clock()
        while carrier_capture.clock() - begin < seconds * hz:
            if collector.poll() is not None:
                raise RuntimeError("Collector exited during the observation")
            desktop.require_foreground(window, "capture")
            time.sleep(.1)
        end = carrier_capture.clock()
    desktop.require_foreground(window, "capture completion")
    # NPM1 reports the chain and displayed events, not the original rendering API.
    session = dict(processor_pid=window["pid"], output_window=window["hwnd"], frequency=hz)
    try:
        _, result["displayed_route"] = carrier_capture.output_packets(out / "presentmon.npm1", session, begin, end)
    except (RuntimeError, ValueError) as error:
        result["route_unavailable"] = str(error)
    result.update(begin_qpc=begin, end_qpc=end, frequency=hz)
    return result


def check_store_source(target, handle, window):
    import desktop
    import runner
    # Opening the protected Store EXE to hash it is denied. Require the original
    # packaged process handle, Content image identity and both locked manifests.
    content = content_directory(target["roots"][0])
    game = content / GAME
    info = guard._plain_path(game, file=True).stat()
    if (Path(window["path"]) != game or target["aumid"] != AUMID or not desktop._same_handle(handle, window)
            or not desktop.window_alive(window) or target["package"] != Path(target["roots"][1]).name
            or target["binaries"][GAME] != [info.st_dev, info.st_ino, info.st_size, info.st_mtime_ns]
            or any(runner.sha(path) != digest for path, digest in target["hashes"].items())):
        raise RuntimeError("DOOM 3 Store source changed after activation")
    name = ct.create_unicode_buffer(256)
    size = wt.UINT(len(name))
    if desktop.k.GetPackageFullName(handle, ct.byref(size), name) or name.value != target["package"]:
        raise RuntimeError("DOOM 3 package no longer matches the held source process")
    machine, native = wt.WORD(), wt.WORD()
    inspect = desktop.k.IsWow64Process2
    inspect.argtypes = [wt.HANDLE, ct.POINTER(wt.WORD), ct.POINTER(wt.WORD)]
    if not inspect(handle, ct.byref(machine), ct.byref(native)) or machine.value or native.value != 0x8664:
        raise RuntimeError("Expected a native x64 Store game")


def official_evidence(target, out):
    """The loader reports either the registered package or Content, never accept a basename alone."""
    package = target.get("reshade_only") or target["bridge"]
    host = package["host"]
    path = out / "ReShade.log"
    log = guard._plain_path(path, file=True).read_text(encoding="utf-8-sig", errors="replace")
    content, registered = map(Path, target["roots"])
    if (target["aumid"] != AUMID or registered.name != target["package"]
            or host["architecture"] != "x64" or host["edition"] != "full-addon"):
        raise ValueError("Unexpected Store identity or official ReShade edition")
    origins = [root for root in (content, registered)
               if (f"ReShade version '{host['fileVersion']}' (64-bit) loaded from '{root / PROXY}' "
                   f"into '{root / GAME}'").casefold() in log.splitlines()[0].casefold()]
    if len(origins) != 1:
        raise ValueError("ReShade log lacks an exact same-package host and game pair")
    external = re.findall(r'Loading add-on (?:from |module )["\x27]([^"\x27]+)', log)
    if target.get("reshade_only"):
        check_control_base(out)
        if external or re.search(r'NR-WGL-|NR-BRIDGE|Registered add-on "NR Nexus', log):
            raise ValueError("Unexpected add-on or proxy in the official-only control")
    formats = re.findall(r"wglSetPixelFormat\(hdc = ([0-9A-Fa-f]+), iPixelFormat = (-?\d+)", log)
    errors = re.findall(r"(wgl\w+) failed with error code (\d+)", log)
    sizes = re.findall(r"Resizing device context ([0-9A-Fa-f]+) to (\d+)x(\d+)", log)
    return dict(origin=str(origins[0]), official_sha256=host["dllSha256"], external_addons=external,
                formats=[dict(hdc=dc, index=int(index)) for dc, index in formats],
                failures=[dict(call=call, code=int(code)) for call, code in errors],
                context_sizes=[dict(hdc=dc, size=[int(w), int(h)]) for dc, w, h in sizes],
                create_calls=len(re.findall(r"Redirecting wglCreateContext(?:AttribsARB)?\(", log)),
                delete_calls=log.count("Redirecting wglDeleteContext("))


def store_source_alias(target, handle, window, out):
    """Bind one Store name pair to the held package and the locked Content proxy."""
    import bridge_deploy
    check_store_source(target, handle, window)
    content, registered = map(Path, target["roots"])
    current = registration()
    deployment = json.loads(guard._plain_path(out / "deployment.json", file=True).read_text(encoding="utf-8-sig"))
    expected = (target.get("reshade_only") or target["bridge"])["host"]["dllSha256"].lower()
    if (current["family"] != FAMILY or current["full"] != target["package"]
            or not registered.is_absolute() or registered != Path(current["location"]) or ".." in registered.parts
            or registered.name != current["full"] or registered == content
            or deployment["phase"] != "deployed" or Path(deployment["content"]) != content
            or set(deployment["files"]) != {"ReShade.ini", PROXY}):
        raise ValueError("Store package or temporary deployment identity changed")
    for name, record in deployment["files"].items():
        reader, _ = guard._open_reader(content / name)
        try:
            digest = guard._stream(reader)[0]
            if (bridge_deploy._identity(reader) != record["identity"] or digest != record["sha256"]
                    or (name == PROXY and digest != expected)):
                raise ValueError("Store Content files no longer match the protected deployment")
        finally:
            guard._kernel.CloseHandle(reader)
    check_store_source(target, handle, window)
    return registered / PROXY, registered / GAME


def verify_control_modules(target, handle, window, out):
    import desktop
    alternate, _ = store_source_alias(target, handle, window, out)
    paths = [Path(p) for p in desktop.modules(window)]
    expected = Path(target["roots"][0]) / PROXY
    roots = {expected, alternate}
    matches = [p for p in paths if p in roots]
    system = Path(os.environ["WINDIR"]) / "System32" / PROXY
    if (len(matches) != 1
            or any(p.name.casefold() in (EARLY, "nexus-temporal.dll", "reshade64.dll")
                   or p.suffix.casefold() in (".addon", ".addon32", ".addon64")
                   or (p.name.casefold() == PROXY and p not in roots and p != system) for p in paths)):
        raise RuntimeError("Unexpected ReShade-only mapping or source host hash")
    check_control_base(out)
    return dict(module=str(matches[0]), verified_content=str(expected),
                graphics=[str(p) for p in paths if p.name.casefold() in GRAPHICS])


def bind_carrier(carrier, target, handle):
    import carrier_guard
    import runner
    pair = store_source_alias(target, handle, carrier.source, carrier.out)
    if (Path(carrier.policy["source_host"]) != Path(target["roots"][0]) / PROXY
            or carrier.policy["hashes"][carrier.policy["source_host"]] != target["bridge"]["host"]["dllSha256"].lower()):
        raise RuntimeError("Carrier source policy differs from the verified Content host")
    runner.dump(carrier.out / "source-package.json", dict(source=carrier.source, package=target["package"],
                image_stat=target["binaries"][GAME], manifests=target["hashes"], exe_sha256=None,
                source_alias=list(map(str, pair))))
    deadline = time.monotonic() + 20
    try:
        while time.monotonic() < deadline:
            marker = carrier_guard.source_marker(carrier.policy, carrier.source, source_alias=pair)
            if marker:
                check_store_source(target, handle, carrier.source)
                with ExitStack() as lifetime:
                    if carrier._bind_announced(marker, lifetime, source_alias=pair):
                        return
            time.sleep(.2)
        raise TimeoutError("Missing bound DOOM 3 OpenGL source or matching Carrier")
    except Exception as error:
        try:
            carrier._record_failure(error, source_alias=pair)
        except Exception as diagnostic:
            error.add_note("Carrier diagnostics unavailable: " + repr(diagnostic))
        raise


@contextmanager
def frame_review(out, target):
    """Finish only after the outer deployment and configuration guards have closed."""
    import runner
    review = runner.output_lifecycle.open_game_capture(ROOT, out / "hdr-region")
    status = "Failed"
    try:
        yield review
        status = "Passed"
    finally:
        unlaunched = not (out / "activation-pending.json").exists()
        exited = unlaunched or (out / "exit.json").is_file()
        stopped = ((not (out / "collector.json").exists() or (out / "collector-closed.json").is_file())
                   and (not (out / "collecting.json").exists() or (out / "collectors-stopped.json").is_file()))
        restored = False
        try:
            deployment = out / "deployment.json"
            backed = out / "profile/before.json"
            restored = ((not deployment.exists() or json.loads(deployment.read_text())["phase"] == "restored")
                        and (not backed.exists() or all(row["restored"] for row in
                             json.loads((out / "profile/after.json").read_text(encoding="utf-8"))))
                        and all(runner.sha(path) == digest for path, digest in target["hashes"].items()))
        finally:
            done = runner.output_lifecycle.finish_game_capture(
                review, status, collectors_stopped=stopped, game_exited=exited, originals_restored=restored)
        if not done and status == "Passed":
            raise RuntimeError("DOOM 3 frame review awaits verified recovery")


def first_frame(review, target, handle, window, out, carrier=None):
    import desktop
    import hdr_region
    import runner
    settings = target["hdr_region"]
    child = carrier.identity if carrier else None

    def verify():
        check_store_source(target, handle, window)
        main = main_window(owned_windows(window))
        if not main or main["hwnd"] != window["hwnd"]:
            raise RuntimeError("No unique bound D3 client for the protected frame")
        desktop.require_foreground(window, "DOOM 3 full-client observation")
        bounds = desktop.client_screen_rect(window)
        if carrier:
            carrier.require_current()
            visible = hdr_region._output_window(child)
            if desktop.client_screen_rect(dict(child, hwnd=visible)) != bounds:
                raise RuntimeError("Carrier output does not cover the exact D3 client")
        else:
            visible = window["hwnd"]
        return bounds, visible

    desktop.ensure_foreground(window)
    client, visible = verify()
    path = review / "target.json"
    runner.dump(path, dict(executable=window["path"], hdr_region=settings,
                          carrier=carrier.policy if carrier else None, inputs_sha256=runner.sha(out / "inputs.json")))
    files = [dict(name=p.name, sha256=runner.sha(p)) for p in (Path(__file__), Path(hdr_region.__file__))]
    runner.dump(review / "source-manifest.json", dict(files=files, target_sha256=runner.sha(path)))
    runner.dump(review / "owned-process.json", window)
    if carrier:
        binding = guard._plain_path(out / "carrier-process.json", file=True)
        runner.dump(review / "carrier-process.json", json.loads(binding.read_text(encoding="utf-8")))
    roi = (0, 0, client[2] - client[0], client[3] - client[1])
    receipt = hdr_region.capture(review, window, settings, label="first-d3", carrier=child, roi=roi)
    if (verify() != (client, visible) or receipt["output_hwnd"] != visible
            or receipt["output_pid"] != (child or window)["pid"] or receipt["hwnd"] != window["hwnd"]
            or (receipt["x"], receipt["y"], receipt["width"], receipt["height"]) != roi):
        raise RuntimeError("Incomplete or changed DOOM 3 full-client evidence")
    return receipt


def pre_roll(target, handle, window, out, carrier=None):
    """Keep the chosen interval separate from splash screens and the measured sample."""
    import desktop
    import runner
    seconds = target.get("pre_roll_seconds", 0)
    if not seconds:
        return
    desktop.ensure_foreground(window)
    begin = time.monotonic()
    while True:
        if not desktop._same_handle(handle, window):
            raise RuntimeError("Original process changed during pre-roll")
        desktop.require_foreground(window, "DOOM 3 pre-roll")
        if carrier:
            carrier.require_current()
        elapsed = time.monotonic() - begin
        if elapsed >= seconds:
            break
        time.sleep(min(.25, seconds - elapsed))
    runner.dump(out / "pre-roll.json", dict(source=window, requested_seconds=seconds, elapsed_seconds=elapsed))


def capture_bridge(target, handle, carrier, out, review=None):
    import desktop
    import runner
    import xonotic
    window = carrier.source
    bridge = target["bridge"]
    desktop.ensure_foreground(window)
    bind_carrier(carrier, target, handle)
    pre_roll(target, handle, window, out, carrier)
    desktop.require_foreground(window, "DOOM 3 source")
    begin = xonotic.window_geometry(window)
    runner.dump(out / "window.json", begin)
    output = xonotic.capture_carrier(bridge, window, carrier, out,
                                      time.monotonic() + bridge["capture_seconds"] + 30)
    check_store_source(target, handle, window)
    end = xonotic.window_geometry(window)
    runner.dump(out / "window-display.json", dict(source_begin=begin, source_end=end, output=output))
    if begin["client_rect"] != end["client_rect"]:
        raise ValueError("DOOM 3 resized during the measured interval")
    if bridge["fullscreen_mode"] == "borderless" and not all(
            item["client_equals_monitor"] for item in (begin, end, output)):
        raise ValueError("Unconfirmed full monitor coverage for the game and Carrier")
    frame = first_frame(review, target, handle, window, out, carrier) if review else None
    if frame and frame["output_hwnd"] != output["hwnd"]:
        raise RuntimeError("Carrier output changed between measurement and protected observation")
    return dict(pid=window["pid"], created=window["created"], hwnd=window["hwnd"], bits=64,
                graphics_api="opengl", source_geometry=end, output_geometry=output, carrier=carrier.identity,
                first_frame=frame)


def verify_bridge(target, result, out):
    import runner
    import xonotic
    bridge = target["bridge"]
    child = result["carrier"]
    processor = out / xonotic.PROCESSOR.parent
    source_log = (out / "ReShade.log").read_text(encoding="utf-8-sig", errors="replace")
    carrier_log = (processor / "ReShade.log").read_text(encoding="utf-8-sig", errors="replace")
    version = bridge["host"]["fileVersion"]
    header = f"ReShade version '{version}' (64-bit) loaded from '{processor / 'dxgi.dll'}' into '{out / xonotic.PROCESSOR}'"
    if (header.casefold() not in carrier_log.casefold() or 'Registered add-on "NR Nexus"' not in carrier_log
            or 'Registered add-on "NR Nexus Bridge"' not in source_log):
        raise ValueError("Unconfirmed official host or Nexus add-on")
    forced = bridge["fullscreen_mode"] == "borderless"
    entry = re.search(rf"NR-WGL-FSE/2 policy={int(forced)} installed=([01]) component=proxy", source_log)
    if not entry or "D3D12" not in carrier_log:
        raise ValueError("Missing WGL policy or D3D12 Carrier evidence")
    swaps = re.findall(r"NR-BRIDGE WGL delegated=([01]) [^\r\n]*?"
                       rf"generation={child['generation']} presented=(\d+) visible=([01])\b", source_log)
    result["wgl"] = dict(cds_installed=entry[1] == "1", swap_import="NR-WGL-SWAP/1 import=1" in source_log,
                         initial_source_swap=bool(swaps and swaps[0][0] == "0"),
                         delegated=any(active == visible == "1" and int(n) > 0 for active, n, visible in swaps))
    sample = json.loads((out / "carrier-capture/capture.json").read_text(encoding="utf-8"))
    metrics = xonotic.trace_summary(processor / "NR-Nexus-Bridge.jsonl", child, 64, sample=sample)
    runner.dump(out / "bridge-metrics.json", metrics)
    session = metrics["session"]
    result["transfer"] = {key: session[key] for key in ("width", "height", "output_width", "output_height",
                                                        "source_window", "output_window", "format", "color")}
    result["displayed_route"] = sample["presentmon"]
    if (session["output_window"] != result["output_geometry"]["hwnd"]
            or session["source_window"] != result["hwnd"] or not sample["presentmon"].get("displayed")):
        raise ValueError("Unbound or missing DOOM 3 displayed frames")


def verify_resolution(config, result):
    if not config or not config["width"]:
        return
    size = [config["width"], config["height"]]
    if result["source_geometry"]["client_size"] != size:
        raise RuntimeError("DOOM 3 client dimensions differ from the requested resolution")
    if transfer := result.get("transfer"):
        if [transfer["width"], transfer["height"]] != size:
            raise RuntimeError("OpenGL transfer dimensions differ from the requested resolution")
        if ([transfer["output_width"], transfer["output_height"]] != size
                or result["output_geometry"]["client_size"] != size):
            raise RuntimeError("Carrier output dimensions differ from the requested resolution")


def run(args):
    import desktop
    import normal_process
    import runner
    normal_process.require_normal_context()
    out = guard._plain_path(args.output)
    if out.parent != ROOT / "tmp/cross-api/doom3" or out.drive.lower() != "d:":
        raise ValueError("Expected the dedicated project test directory")
    marker = json.loads(guard._plain_path(out / "artifact-lifecycle.json", file=True).read_text(encoding="utf-8-sig"))
    if (marker["status"] != "Running" or Path(marker["entry"]) != Path(__file__).with_name("run-doom3.ps1")
            or not runner.acceptance_owner_is_parent(marker["ownerPid"])):
        raise ValueError("Run from the protected PowerShell entry")
    with runner.runner_lock(), ExitStack() as stack:
        target = plan(args.content, args)
        if target != json.loads(guard._plain_path(out / "inputs.json", file=True).read_text(encoding="utf-8-sig")):
            raise RuntimeError("Package or profile changed after preflight")
        review = stack.enter_context(frame_review(out, target)) if target.get("hdr_region") else None
        protection = stack.enter_context(guard.ProtectedFiles([Path(p) for p in target["hashes"]], out / "protected"))
        if {row["path"]: row["sha256"] for row in protection.manifest} != target["hashes"]:
            raise RuntimeError("Installation changed during backup")
        bridge = target.get("bridge")
        control = target.get("reshade_only")
        config = target.get("configuration")
        if bridge or control:
            import carrier_guard
            import xonotic
            cfg = setup_bridge(out, bridge) if bridge else setup_control(out, control)
            stack.enter_context(carrier_guard.fixed_inputs(cfg))
        if not bridge:
            monitor, _ = guard._open_reader(MONITOR)
            stack.callback(guard._kernel.CloseHandle, monitor)
        if plan(args.content, args) != target:
            raise RuntimeError("Launch inputs changed while acquiring protection")
        if config:
            import xonotic
            before = xonotic.display_snapshot()
            runner.dump(out / "display-before.json", before)

        def require_idle():
            if runner.query_processes("Name='Doom3.exe' OR Name='GameLaunchHelper.exe'"):
                raise RuntimeError("Store title still active; keeping backups and deployment journal")

        if bridge or control:
            stack.enter_context(deploy_host(args.content, out, cfg, require_idle))
        stack.enter_context(protected_config(config, out, require_idle))
        owned = window = carrier = timeline = None
        receipt = {}
        runner.dump(out / "activation-pending.json", dict(time=runner.stamp(), aumid=AUMID))
        try:
            handle, owned = bind(stack, target, out)
            runner.dump(out / "owned-process.json", owned)
            timeline = WindowTimeline(handle, owned, out)
            timeline.thread.start()
            window = timeline.wait_main()
            runner.dump(out / "bound-window.json", window)
            if bridge:
                carrier = carrier_guard.Carrier(cfg, window, out)
                stack.callback(carrier.close)
                result = capture_bridge(target, handle, carrier, out, review)
            else:
                if control:
                    mapped = verify_control_modules(target, handle, window, out)
                    runner.dump(out / "control-modules.json", mapped)
                # Store activation can leave a separate splash over an already
                # bound D3 window. Observe the game first, then sample the
                # unobscured client with the same ownership and focus checks.
                pre_roll(target, handle, window, out)
                result = observe(handle, window, out, args.seconds)
                if review:
                    runner.dump(out / "observation.json", result)
                result["first_frame"] = first_frame(review, target, handle, window, out) if review else None
                if control and verify_control_modules(target, handle, window, out)["module"] != mapped["module"]:
                    raise RuntimeError("ReShade-only mapping changed during capture")
                if config:
                    result["source_geometry"] = xonotic.window_geometry(window)
            last = main_window(owned_windows(owned))
            if not last or last["hwnd"] != window["hwnd"]:
                raise RuntimeError("Bound DOOM 3 game window changed during observation")
            runner.dump(out / "observation.json", result)
        finally:
            try:
                if owned:
                    # This timestamp marks the request, not its delivery or success. Keep
                    # sampling the original HWNDs through the normal close grace period.
                    closing = time.monotonic()
                    if timeline:
                        timeline.closing = closing
                    begun = time.time_ns()
                    mode = desktop.close_owned_or_terminate(owned, window)
                    if not desktop._wait_exit(handle, 1000):
                        raise RuntimeError("Original game handle is still live")
                    receipt = exit_receipt(handle, owned)
                    receipt.update(close_begin_ns=begun, close_hwnd=window["hwnd"] if window else None,
                                   close_elapsed_ms=round((time.monotonic() - closing) * 1000))
                    runner.dump(out / "process-exit.json", receipt)
                else:
                    mode = "unbound_no_process_control"
                    runner.dump(out / "unbound.json", dict(time=runner.stamp(), control=False))
            finally:
                others = [LAUNCHER, MONITOR.name]
                if bridge:
                    others.append(str(out / xonotic.PROCESSOR))
                runner.wait_for_fixture_exit(dict(executable=GAME, restore_wait_executables=others), out)
                if timeline:
                    timeline.close()
            if bridge:
                xonotic.confirm_carrier(carrier, out)
            after = user_data(args.content, registration())
            runner.dump(out / "exit.json", dict(time=runner.stamp(), mode=mode, data_after=after, **receipt))
            if (bridge or control) and (out / "ReShade.log").is_file():
                runner.dump(out / "official-wgl.json", official_evidence(target, out))
        if after != target.get("data", {}):
            raise RuntimeError("New game data was preserved. Review exit.json before another launch.")
        if mode != "normal_exit_confirmed" or receipt.get("exit_code"):
            raise RuntimeError("DOOM 3 did not exit normally: " + mode)
        if config:
            display = xonotic.display_snapshot()
            runner.dump(out / "display-after.json", display)
            if xonotic.display_restored(before, display) is not True:
                raise RuntimeError("DOOM 3 desktop restoration unconfirmed")
        if bridge or control:
            result["host"] = official_evidence(target, out)
        if control:
            result["graphics_api"] = "opengl" if result["host"]["context_sizes"] else None
            if not result["graphics_api"]:
                raise RuntimeError("Official host did not observe an active WGL swapchain")
        if bridge:
            verify_bridge(target, result, out)
        verify_resolution(config, result)
    runner.dump(out / "result.json", result)
    print(json.dumps(result))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--content", type=Path, required=True)
    parser.add_argument("--seconds", type=int, choices=range(3, 31), default=8)
    parser.add_argument("--pre-roll", type=int, choices=range(121), default=0)
    parser.add_argument("--width", type=int, default=0)
    parser.add_argument("--height", type=int, default=0)
    parser.add_argument("--set-window-args", action="store_true")
    parser.add_argument("--hdr-region-dll", type=Path)
    parser.add_argument("--candidate", type=Path)
    parser.add_argument("--official", type=Path)
    parser.add_argument("--reshade-only", action="store_true")
    parser.add_argument("--ini", type=Path)
    parser.add_argument("--wgl")
    parser.add_argument("--reflex", action="store_true")
    parser.add_argument("--fullscreen-mode", choices=("follow", "borderless"))
    operation = parser.add_mutually_exclusive_group(required=True)
    operation.add_argument("--plan", action="store_true")
    operation.add_argument("--output", type=Path)
    options = parser.parse_args()
    if ((options.reshade_only and (not options.official or options.candidate))
            or (options.candidate and not (options.official and options.wgl))
            or (not options.candidate and any((options.official and not options.reshade_only, options.wgl, options.ini,
                                                options.reflex, options.fullscreen_mode)))):
        parser.error("The WGL bridge requires a candidate and an official ReShade directory")
    if options.plan:
        print(json.dumps(plan(options.content, options)))
    else:
        run(options)
