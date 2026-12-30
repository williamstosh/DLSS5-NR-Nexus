"""Reuse the protected runner for Steam games with an evidenced launch path."""
import argparse
from contextlib import ExitStack, contextmanager
import ctypes
import hashlib
import io
from pathlib import Path
import json
import os
import re
import secrets
import subprocess
import sys
import time
from datetime import datetime, timezone
import winreg
import _winapi

import desktop
import normal_process
import runner
import stray_scene
import ffxv_scene
import steam_tracking
from static_capture import CARRIER_CAPTURE_MIN_HOLD, CARRIER_CAPTURE_MIN_REMAINING
import virtual_controller
import bridge_curse_scene


PROFILES = {
    **{
        game: {
            "app_id": "620", "install_dir": "Portal 2", "exe": "portal2.exe",
            "direct_steam_environment": True, "scenes": ("window", "laser-intro"),
            "legacy_args": ("-game", "portal2", "-steam", "-novid") + extra,
        } for game, extra in (("portal2", ()), ("portal2-vulkan", ("-vulkan",)))
    },
    "just-cause-2": {
        "app_id": "8190", "install_dir": "Just Cause 2", "exe": "JustCause2.exe",
        "direct_steam_environment": True, "scenes": ("window", "benchmark"),
        "legacy_args": (),
        "documents_dir": "Square Enix/Just Cause 2/Saves", "document_patterns": ("*.sav",),
        "document_config_paths": ("JC2Settings",),
    },
    "tomb-raider-2013": {
        "app_id": "203160", "install_dir": "Tomb Raider", "exe": "TombRaider.exe",
        "direct_steam_environment": True, "scenes": ("window", "benchmark"),
        "legacy_args": ("-nolauncher",),
        "documents_dir": "Tomb Raider", "document_patterns": ("*/save*.dat",),
        "document_config_paths": ("Tomb Raider.log",),
        "document_config_patterns": ("*/profile.dat",),
    },
    **{
        "batman-" + api: {
            "app_id": "200260", "install_dir": "Batman Arkham City GOTY",
            "exe": "Binaries/Win32/BatmanAC.exe", "scenes": ("window", "benchmark"),
            "direct_steam_environment": True, "direct_window_prefix": "BATMAN",
            "legacy_args": (flag, "-NoVSync", "-NOINI", "-NoStartupMovies"),
            "documents_dir": "WB Games/Batman Arkham City GOTY/BmGame",
            "document_patterns": ("Save/**/*", "SaveData/**/*", "Config/*.ini"),
        } for api, flag in (("dx9", "-d3d9"), ("dx11", "-d3d11"))
    },
    **{
        game + "-" + api: {
            "app_id": "17300", "install_dir": "Crysis", "exe": exe,
            "direct_steam_environment": True, "scenes": ("window", "gpu-benchmark"),
            "legacy_args": ("-" + api,),
            "documents_dir": "My Games/Crysis",
            "document_patterns": ("SaveGames/**/*", "Profiles/*/SaveGames/**/*"),
            "document_config_paths": ("game.cfg", "Profiles/default/attributes.xml", "Profiles/default/profile.xml",
                                      "Profiles/default/actionmaps.xml", "Profiles/default/game.cfg"),
            "document_config_patterns": ("Profiles/*/*.xml", "Profiles/*/*.cfg", "*.cfg"),
        } for game, exe in (("crysis", "Bin32/Crysis.exe"), ("crysis64", "Bin64/Crysis64.exe"))
        for api in ("dx9", "dx10")
    },
    "rdr2": {
        "app_id": "1174180", "install_dir": "Red Dead Redemption 2", "exe": "RDR2.exe",
        "scenes": ("window",),
        "documents_dir": "Rockstar Games/Red Dead Redemption 2",
        "document_patterns": ("Profiles/*/SRDR*",),
        "document_config_paths": ("Settings/system.xml",),
        "document_config_patterns": ("Profiles/*/ProfileSettings",),
        "snapshot_patterns": ("Profiles/*/cfg.dat", "Profiles/*/cloudsave*.dat", "Profiles/*/Player"),
    },
    "skyrim-se": {
        "app_id": "489830", "install_dir": "Skyrim Special Edition", "exe": "SkyrimSE.exe",
        "direct_steam_environment": True, "direct_window_titles": ("skyrim", "skyrim special edition",
                                                                  "the elder scrolls v: skyrim special edition"),
        "scenes": ("window",), "documents_dir": "My Games/Skyrim Special Edition",
        "document_patterns": ("Saves/*.ess", "Saves/*.skse", "Saves/*.bak"),
        "document_config_paths": ("Skyrim.ini", "SkyrimPrefs.ini"),
        "document_config_patterns": ("*.ini",),
    },
    "cyberpunk2077": {
        "app_id": "1091500", "install_dir": "Cyberpunk 2077", "exe": "bin/x64/Cyberpunk2077.exe",
        "scenes": ("window",),
    },
    "luto": {
        "app_id": "1729740", "install_dir": "Luto", "exe": "Luto/Binaries/Win64/Luto-Win64-Shipping.exe",
        "save_dir": "Luto/Saved/SaveGames", "save_glob": "*.sav", "scenes": ("main-title",),
    },
    "ffxv": {
        "app_id": "637650", "install_dir": "FINAL FANTASY XV", "exe": "ffxv_s.exe",
        "direct_steam_environment": True, "direct_window_prefix": "FINAL FANTASY XV",
        "scenes": ("window", "hammerhead-05"),
    },
    **{
        "bridge-curse-" + api: {
            "app_id": "1611430", "install_dir": "TheBridgeCurse",
            "exe": "TBC/Binaries/Win64/TBC-Win64-Shipping.exe",
            "save_dir": "TBC/Saved/SaveGames", "save_glob": "*.sav",
            "direct_steam_environment": True, "steam_arguments": ("-" + api,),
            "scenes": ("window", "continue"),
        } for api in ("dx11", "dx12")
    },
    "bg3-vulkan": {
        "app_id": "1086940", "install_dir": "Baldurs Gate 3", "exe": "bin/bg3.exe",
        "scenes": ("window", "continue-save"),
    },
    "mhr": {
        "app_id": "1446780", "install_dir": "MonsterHunterRise", "exe": "MonsterHunterRise.exe",
        "scenes": ("window", "title-probe"), "installed_mod": "renodx-mhrise.addon64",
    },
    "re4-dx12": {
        "app_id": "2050650", "install_dir": "RESIDENT EVIL 4  BIOHAZARD RE4", "exe": "re4.exe",
        "scenes": ("window", "title-probe", "story-probe", "continue-probe", "checkpoint"),
    },
    "mafia-de": {
        "app_id": "1030840", "install_dir": "Mafia Definitive Edition",
        "exe": "mafiadefinitiveedition.exe", "direct_steam_environment": True,
        "direct_window_titles": ("mafia: definitive edition", "mafia definitive edition",
                                 "《四海兄弟: 最终版》"),
        "scenes": ("window",),
    },
    "forest": {
        "app_id": "1326470", "install_dir": "Sons Of The Forest", "exe": "SonsOfTheForest.exe",
        "scenes": ("window", "day-00"),
    },
    "the-forest": {
        "app_id": "242760", "install_dir": "The Forest", "exe": "TheForest.exe",
        "scenes": ("window",),
    },
    "pal7": {
        "app_id": "1543030", "install_dir": "仙剑奇侠传七",
        "exe": "Pal7/Binaries/Win64/Pal7-Win64-Shipping.exe",
        "save_dir": "Pal7/Saved/steam", "save_glob": "*/*.sav",
        "scenes": ("window", "continue-103"),
    },
    "stray": {
        "app_id": "1332010", "install_dir": "Stray",
        "exe": "Hk_project/Binaries/Win64/Stray-Win64-Shipping.exe",
        "save_dir": "Hk_project/Saved/SaveGames",
        "scenes": ("window", "dead-city", stray_scene.SLOT2_SCENE),
    },
}
MODULES = (
    "renodx-dlss5.addon64",
    "NR-Nexus/nexus-temporal.dll",
    "NR-Nexus/nexus-ffx-dx12.dll",
    "NR-Nexus/nvngx_dlss.dll",
)
FILETIME_EPOCH = 116444736000000000
# Limit unattended Steam preparation. The parent still protects the files
# after this point, even if the Steam action outlives the worker.
STEAM_PREPARATION_LIMIT = 300


def discover_install(steam, profile):
    libraries = [steam]
    index = steam / "steamapps/libraryfolders.vdf"
    if index.is_file():
        libraries += [Path(item.replace("\\\\", "\\")) for item in
                      re.findall(r'"path"\s+"([^"]+)"', index.read_text(encoding="utf-8-sig"))]
    matches = []
    for library in dict.fromkeys(path.resolve() for path in libraries):
        manifest = library / "steamapps" / ("appmanifest_" + profile["app_id"] + ".acf")
        if not manifest.is_file():
            continue
        fields = dict(re.findall(r'"(appid|installdir|buildid)"\s+"([^"]+)"',
                                 manifest.read_text(encoding="utf-8-sig")))
        if (fields.get("appid") != profile["app_id"]
                or fields.get("installdir") != profile["install_dir"]):
            raise RuntimeError("Unexpected Steam app manifest: " + str(manifest))
        install = (library / "steamapps/common" / profile["install_dir"]).resolve(strict=True)
        exe = (install / profile["exe"]).resolve(strict=True)
        if not exe.is_file() or not exe.is_relative_to(install):
            raise ValueError("Steam executable escaped its install directory")
        matches.append((install, exe, manifest, fields.get("buildid")))
    if len(matches) != 1:
        raise RuntimeError("Expected exactly one installed copy of this Steam game")
    return matches[0]


def has_flag(command, flag):
    return len(re.findall(r'(?<!\S)(?:"' + re.escape(flag) + r'"|' + re.escape(flag) + r')(?=\s|$)',
                          command or "")) == 1


def find_owned(cfg, launch, bg3_parent=None):
    """The launch nonce, real Windows creation time and executable identify the child."""
    if cfg.get("luto_launcher"):
        import luto_steam
        return luto_steam.find_owned(cfg, launch)
    if launch.get("bg3_broker"):
        import bg3_steam
        return bg3_steam.find_owned(cfg, launch, bg3_parent)
    exe = Path(cfg["executable"])
    candidates = []
    nonce = launch.get("nonce")
    required_argument = nonce or launch["required_argument"]
    for row in runner.process_inventory(exe):
        if (not row.get("ExecutablePath") or Path(row["ExecutablePath"]) != exe
                or not has_flag((row.get("CommandLine") or "").casefold(), required_argument.casefold())):
            continue
        pid = row["ProcessId"]
        leaf, identity = runner.steam_launch_parent(pid)
        if (not leaf or not identity or identity["created"] < launch["after"]
                or not leaf.get("ExecutablePath") or Path(leaf["ExecutablePath"]) != exe
                or not has_flag((leaf.get("CommandLine") or "").casefold(), required_argument.casefold())):
            continue
        owner = dict(pid=pid, created=identity["created"], path=str(exe), hwnd=0,
                     termination_authorized=True)
        if not nonce:
            record = steam_tracking.new_tracking_record(launch["steam_log"], cfg["app_id"], pid,
                                                        required_argument)
            if record is None:
                continue
            owner["steam_tracking_record"] = record
        if desktop.same_process(owner):
            candidates.append(owner)
    if len(candidates) > 1:
        raise RuntimeError("More than one game process carried the exact launch nonce")
    return candidates[0] if candidates else None


def bound_windows(owner):
    return [window for window in desktop.windows(owner["path"])
            if window["pid"] == owner["pid"] and window["created"] == owner["created"]
            and Path(window["path"]) == Path(owner["path"])]


def direct_window_matches(title, cfg):
    if cfg.get("batman"):
        match = BATMAN_RENDER_TITLE.fullmatch(title)
        return bool(match and "dx" + match[1] == cfg["batman"]["api"])
    options = cfg.get("direct_window_titles")
    if options:
        return title.replace("\u200b", "").strip().casefold() in options
    return title.upper().startswith(cfg.get("direct_window_prefix", ""))


def child_environment(cfg):
    env = os.environ | dict(SteamAppId=cfg["app_id"], SteamGameId=cfg["app_id"])
    layer_name = cfg.get("crysis_compatibility")
    if layer_name is not None:
        if (layer_name not in CRYSIS_COMPATIBILITY or not cfg.get("direct_steam_environment")
                or cfg.get("app_id") != "17300" or cfg.get("game") not in CRYSIS_GAMES):
            raise ValueError("--crysis-compatibility requires a new Crysis launch")
        if env.get("__COMPAT_LAYER"):
            raise ValueError("Cannot replace an existing __COMPAT_LAYER")
        # On x64 the original Steam launcher starts the renderer. Descendants
        # may inherit this request, including a Carrier spawned by the game.
        env["__COMPAT_LAYER"] = layer_name
    if cfg.get("private_vulkan_layer"):
        import bridge_deploy
        layer = Path(cfg["private_vulkan_layer"])
        if (cfg.get("game") != "portal2-vulkan"
                or layer != bridge_deploy.portal_layer_directory(Path(cfg["bridge_root"]))
                or Path(cfg["carrier"]["source_host"]) != layer / "ReShade32.dll"
                or set(layer.glob("*.json")) != {layer / "ReShade32.json"}
                or env.get("VK_IMPLICIT_LAYER_PATH") or env.get("VK_ADD_IMPLICIT_LAYER_PATH")
                or os.environ.get("DISABLE_VK_LAYER_reshade_1") == "1"):
            raise ValueError("Cannot establish the isolated x86 Vulkan layer search path")
        env["VK_ADD_IMPLICIT_LAYER_PATH"] = str(layer)
        # The game's embedded DXVK otherwise overwrites the player's
        # portal2_d3d9.log on every launch, even before the first Present.
        env["DXVK_LOG_PATH"] = cfg["bridge_root"]
        env["DXVK_STATE_CACHE_PATH"] = cfg["bridge_root"]
        env.update(bridge_deploy.private_vulkan_environment(cfg, env))
    if cfg.get("rhi_service_plan"):
        # The plan is an independent check, never a source of arguments or environment variables.
        launch = cfg["rhi_service_launch"]
        keys = ("__COMPAT_LAYER", "VK_ADD_IMPLICIT_LAYER_PATH", "VK_ADD_LAYER_PATH", "VK_LOADER_LAYERS_ENABLE")
        if (not cfg.get("direct_steam_environment") or cfg["app_id"] != "620"
                or cfg["game"] not in ("portal2", "portal2-vulkan") or cfg["steam_scene"] != "laser-intro"
                or cfg["steam_args"] != launch["argv"]
                or {key: env[key] for key in keys if key in env} != launch["environment"]):
            raise ValueError("Protected Steam launch differs from the verified RHI service plan")
    return env


TOMB_PROBE_SECONDS = 45


def prepare_benchmark(cfg, out, argv):
    """Prepare an exclusive evidence directory and seal original results before launch."""
    plan = cfg.get("benchmark_loop") or cfg["complete_benchmark"]
    directory = out / "benchmark"
    directory.mkdir()
    if plan["kind"] == "tomb-raider":
        from guard import _plain_path

        # The Steam build opens bigfile.000.tiger relative to CWD, even with an absolute -benchmarkini.
        cwd = Path(cfg["executable"]).parent
        _plain_path(cwd / "bigfile.000.tiger", file=True)
        existing = sorted(p.name for p in cwd.glob("benchmarkresults*.txt"))
        if existing != plan["existing_reports"]:
            raise RuntimeError("Tomb Raider report inventory changed before launch")
        # The stock documentation specifies two independent startup modes.
        # Keep the default fullscreen path free of INI parsing and path dependencies.
        details = dict(kind=plan["kind"], working_directory=str(cwd), existing_reports=existing,
                       loop=bool(cfg.get("benchmark_loop")), windowed_requested=plan["windowed"])
        if plan["windowed"]:
            # Use the protected run's short D: root, not the deeply nested evidence path.
            ini = _plain_path(Path(cfg["bridge_root"]) / "tr.ini")
            with ini.open("x", encoding="ascii") as stream:
                stream.write("Fullscreen=0\nExclusiveFullscreen=0\nVSyncMode=0\n")
            details.update(ini=str(ini), ini_sha256=runner.sha(ini))
            # On the current Steam build -benchmarkini alone leaves the
            # launcher open. The startup mode has to come first.
            argv += ["-benchmark", "-benchmarkini", str(ini)]
        else:
            argv.append("-benchmark")
        if details["loop"]:
            argv.append("-loop")
        runner.dump(directory / "start.json", details)
        return cwd
    demo = Path(plan["config"])
    if runner.sha(demo) != plan["config_sha256"]:
        raise RuntimeError("Crysis demo configuration changed after preflight")
    prefix = runner.script_log_identity(Path(plan["log"]))
    if prefix.get("exists") is not False and "sha256" not in prefix:
        raise RuntimeError("Cannot establish the pre-launch Crysis result prefix")
    runner.dump(directory / "start.json", dict(kind=plan["kind"], prefix=prefix))
    # The stock batch file resolves its level and native log from the game tree.
    return Path(cfg["executable"]).parent


def tomb_command_line(argv):
    # Preserve the literal quotes shown in benchmark_mode.docx even when the
    # private INI path contains no spaces. Popen's normal list conversion omits them.
    loop = argv[-1] == "-loop"
    args = argv[:-1] if loop else argv
    if args[-2] != "-benchmarkini" or '"' in args[-1] or not Path(args[-1]).is_absolute():
        raise ValueError("Expected a private absolute Tomb Raider benchmark INI")
    return subprocess.list2cmdline(args[:-1]) + ' "' + args[-1] + '"' + (" -loop" if loop else "")


def benchmark_metrics(content, plan):
    text = content.decode("utf-16" if content.startswith((b"\xff\xfe", b"\xfe\xff")) else "utf-8-sig",
                          errors="replace")
    runs = plan.get("runs", 1)
    if plan["kind"] == "crysis":
        completed = re.findall(r"TimeDemo Play Ended[^\n]*?\(\s*(\d+)\s+Runs?\s+Performed", text, re.I)
        if completed != [str(runs)]:
            raise ValueError("Crysis did not report the requested completed run count")
    fields = {}
    for key, label in (("minimum", "min(?:imum)?"), ("average", "av(?:erage|g)"), ("maximum", "max(?:imum)?")):
        matches = re.findall(r"\b" + label + r"\b\.?(?:\s*(?:FPS|frame\s*rate))?\s*[:=]?\s*(\d+(?:[.,]\d+)?)",
                             text, re.I)
        if len(matches) != runs:
            raise ValueError("Incomplete or ambiguous " + key + " FPS in the game benchmark report")
        fields[key] = [float(value.replace(",", ".")) for value in matches]
    rows = [dict(run=i + 1, **{key: values[i] for key, values in fields.items()}) for i in range(runs)]
    if any(not 0 <= row["minimum"] <= row["average"] <= row["maximum"] or row["average"] <= 0 for row in rows):
        raise ValueError("Invalid benchmark FPS order")
    return rows


def collect_tomb_report(plan, directory, cwd, owner, exited):
    import guard

    before = set(plan["existing_reports"])
    candidates = [path for path in cwd.glob("benchmarkresults*.txt") if path.name not in before]
    if len(candidates) != 1:
        raise ValueError("Expected one new Tomb Raider benchmarkresults timestamped report")
    source = candidates[0]
    match = re.fullmatch(r"benchmarkresults[ _](\d{4}-\d\d-\d\d)[ _](\d\d-\d\d-\d\d)\.txt", source.name, re.I)
    if not match or not exited or Path(owner["path"]).parent != cwd:
        raise ValueError("Unverified Tomb Raider result path or process lifetime")
    named = datetime.strptime(" ".join(match.groups()), "%Y-%m-%d %H-%M-%S").timestamp()
    timestamp = int(named) * 10_000_000 + FILETIME_EPOCH
    handle = guard._config_handle(source, guard.GENERIC_READ | guard.DELETE, guard.OPEN_EXISTING)
    try:
        info = guard._FileInfo()
        if not guard._kernel.GetFileInformationByHandle(handle, ctypes.byref(info)):
            raise ctypes.WinError(ctypes.get_last_error())
        created = info.created.dwHighDateTime << 32 | info.created.dwLowDateTime
        written = info.written.dwHighDateTime << 32 | info.written.dwLowDateTime
        if (not owner["created"] <= created <= written <= exited
                or not owner["created"] - 10_000_000 < timestamp <= exited
                or info.size_high or not 0 < info.size_low <= 2 * 1024 * 1024):
            raise ValueError("Stale or unowned Tomb Raider benchmark report; retaining original")
        report = dict(kind=plan["kind"], identity=owner, exited=exited, source=str(source),
                      file_identity=[info.volume, info.index_high, info.index_low], created=created,
                      written=written, units="game_reported_fps", restored=False)
        backup = directory / source.name
        # Obtain the verified backup and a durable receipt before deciding
        # whether the still-exclusively-held file belongs to this run.
        guard._capture_post_run(handle, backup, report, lambda: runner.dump(directory / "source.json", report))
        data = backup.read_bytes()
        digest = hashlib.sha256(data).hexdigest()
        if (digest != report["observed_sha256"] or guard._stream(handle) != (digest, len(data))
                or [p for p in cwd.glob("benchmarkresults*.txt") if p.name not in before] != [source]):
            raise RuntimeError("Tomb Raider report or inventory changed; retaining original")
        report.update(source_sha256=digest, bytes=len(data), offset=0)
        report["runs"] = benchmark_metrics(data, plan)
        runner.dump(directory / "source.json", report)
        delete = ctypes.c_ubyte(1)
        if not guard._kernel.SetFileInformationByHandle(handle, 4, ctypes.byref(delete), 1):
            raise ctypes.WinError(ctypes.get_last_error())
    finally:
        guard._kernel.CloseHandle(handle)
    if source.exists():
        raise RuntimeError("Tomb Raider report was recreated during restoration")
    report["restored"] = True
    runner.dump(directory / "result.json", report)
    return report["runs"]


def collect_benchmark(cfg, out, owner, *, exited=None):
    from guard import _kernel, _open_reader, _stream

    plan = cfg["complete_benchmark"]
    directory = out / "benchmark"
    start = json.loads((directory / "start.json").read_text(encoding="utf8"))
    if plan["kind"] == "tomb-raider":
        return collect_tomb_report(plan, directory, Path(cfg["executable"]).parent, owner, exited)
    source = Path(plan["log"])
    handle, _ = _open_reader(source)
    try:
        info = source.stat()
        if (info.st_nlink != 1 or not 0 < info.st_size <= 2 * 1024 * 1024
                or info.st_mtime_ns // 100 + FILETIME_EPOCH < owner["created"]):
            raise ValueError("Stale, linked or invalid benchmark result")
        buffer = io.BytesIO()
        digest, _ = _stream(handle, buffer)
        data = buffer.getvalue()
    finally:
        _kernel.CloseHandle(handle)
    prefix = start.get("prefix", {})
    offset = 0
    if prefix.get("exists"):
        if digest == prefix["sha256"]:
            raise ValueError("Crysis did not update its original benchmark log")
        if hashlib.sha256(data[:prefix["size"]]).hexdigest() == prefix["sha256"]:
            offset = prefix["size"]
    if plan["kind"] == "crysis":
        with (directory / "benchmark_gpu.log").open("xb") as output:
            output.write(data[offset:])
    report = dict(kind=plan["kind"], identity=owner, source=str(source), source_sha256=digest, offset=offset,
                  bytes=len(data) - offset, units="game_reported_fps")
    runner.dump(directory / "source.json", report)
    report["runs"] = benchmark_metrics(data[offset:], plan)
    runner.dump(directory / "result.json", report)
    return report["runs"]


def tomb_native_diagnostics(cfg, out, owner, exited):
    from guard import _plain_path

    native = cfg["tomb_native"]
    log = _plain_path(native["log"])
    report = dict(identity=owner, exited=exited, log_present=log.is_file(), dumps=[])
    for path in sorted(log.parent.glob("Tomb Raider-*.mdmp")):
        if path.name in native["prior_dumps"]:
            continue
        info = _plain_path(path, file=True).stat()
        created = info.st_birthtime_ns // 100 + FILETIME_EPOCH
        if owner["created"] <= created <= exited:
            report["dumps"].append(dict(name=path.name, created=created, bytes=info.st_size, sha256=runner.sha(path)))
    if log.is_file() and log.stat().st_mtime_ns // 100 + FILETIME_EPOCH >= owner["created"]:
        data = log.read_bytes()
        prefix = native["prefix"]
        if prefix.get("sha256") and hashlib.sha256(data[:prefix["size"]]).hexdigest() == prefix["sha256"]:
            data = data[prefix["size"]:]
        text = data.decode("utf-8-sig", errors="replace")
        cwd = re.search(r"\[Main\] Current directory: ([^\r\n]+)", text)
        report.update(cwd_matches_exe=Path(cwd.group(1).strip()) == Path(owner["path"]).parent if cwd else None,
                      missing_bigfile="Failed to open BIGFILE.000" in text, fatal_assert="[ASSERT] Fatal error" in text,
                      exception="[Crash] Unhandled exception" in text,
                      actual_dx11="[Render] Using DirectX 11" in text)
    runner.dump(out / "tomb-native.json", report)
    return bool(report["dumps"] or report.get("fatal_assert") or report.get("exception"))


RE4_CHECKPOINT_IMAGE = "re4-window-after.png"
RE4_REGIONS = {"checkpoint": [((0, 0, 1280, 720), .8), ((128, 72, 1152, 648), .8)]}


def re4_checkpoint(directory):
    return stray_scene.load_references(directory, regions=RE4_REGIONS, images={"checkpoint": RE4_CHECKPOINT_IMAGE})


def re4_title_text(text):
    visible = re.sub(r"\s+", "", text).casefold()
    return ("开始游戏" in visible or "startgame" in visible) and "capcom" in visible and "2023" in visible


def re4_story_selected(text):
    visible = re.sub(r"\s+", "", text)
    return "主线故事" in visible and "佣兵模式" in visible and ("进入主线故事" in visible or "亲身体验这场噩梦" in visible)


def re4_continue_selected(text):
    visible = re.sub(r"\s+", "", text)
    return "新的游戏" in visible and "从上次存档处继续游戏" in visible


def mhr_title_text(text):
    visible = re.sub(r"[^\w]", "", text.casefold())
    name = any(w in visible for w in ("monsterhunterrise", "怪物猎人", "怪物獵人"))
    prompt = any(w in visible for w in ("pressanykey", "pressanybutton", "按任意键", "按任意鍵"))
    return name and prompt


def preflight_steam_launch(steam_exe, app_id):
    """Read-only check before staging or submitting a nonce launch. Never authorizes recovery."""
    marker = steam_tracking.log_start(steam_exe, "console_log.txt")
    if not steam_tracking.launch_prompt(marker, app_id):
        return marker
    clients = runner.process_inventory(steam_exe)
    if len(clients) != 1 or Path(clients[0].get("ExecutablePath") or "") != Path(steam_exe):
        return marker
    with ExitStack() as handles:
        client = clients[0]
        lifetime = desktop.retain_process_lifetime(handles, client["ProcessId"], client["ExecutablePath"])
        if lifetime:
            # A response or a later launch can supersede the prompt during the inventory query.
            marker = steam_tracking.log_start(steam_exe, "console_log.txt")
            prompt = steam_tracking.launch_prompt(marker, app_id)
            created, exited = lifetime()
            started = datetime.fromtimestamp((created - FILETIME_EPOCH) / 10_000_000)
            if prompt and not exited and started <= prompt["time"] <= datetime.now():
                raise RuntimeError(f"Steam AppID {app_id} ActionID {prompt['action_id']} is waiting at "
                                   f"{prompt['task']}. Resolve the existing Steam prompt before retrying.")
    return marker


def preparation_seconds(out, now):
    """Exclude only a recorded Steam preparation from the parent's run budget."""
    receipt = out / "startup-pending.json"
    if not receipt.is_file():
        return 0
    preparation = json.loads(receipt.read_text(encoding="utf-8")).get("steam_preparation")
    if not preparation:
        return 0
    elapsed = preparation.get("resumed", now) - preparation["started"]
    return min(STEAM_PREPARATION_LIMIT, max(0, elapsed))


def wait_for_launch_process(cfg, out, launch, *, recovery=False):
    """Worker and watchdog share the same startup and Steam handoff deadlines."""
    with ExitStack() as handles:
        parent = None
        if launch.get("bg3_broker"):
            import bg3_steam
            parent = bg3_steam.LauncherBinding(handles)
        return _wait_for_launch_process(cfg, out, launch, recovery, parent)


def _wait_for_launch_process(cfg, out, launch, recovery, bg3_parent):
    deadline = launch["deadline"]
    marker = launch.get("steam_console")
    preparation = launch.get("steam_preparation")
    intervention = False
    while True:
        try:
            owner = find_owned(cfg, launch, bg3_parent) if bg3_parent else find_owned(cfg, launch)
            now = time.monotonic()
            if owner is None and now < deadline:
                time.sleep(min(.35, deadline - now))
                continue
            if not marker or (preparation and "resumed" in preparation):
                return owner, deadline
            if owner is None:
                progress = steam_tracking.launch_progress(marker, cfg["steam"], cfg["app_id"], launch["nonce"])
                if preparation and (not progress or (preparation["action_id"] is not None
                                                     and progress["action_id"] != preparation["action_id"])):
                    raise RuntimeError("Lost the pending Steam launch action")
                if not progress or progress["task"] in ("Failed", "Canceled", "CloudExit"):
                    return None, deadline
                changed = not preparation or preparation["task"] != progress["task"]
                if changed:
                    preparation = dict(started=deadline - cfg["startup_timeout"], **progress)
                    launch["steam_preparation"] = preparation
                if progress["task"] != "Completed":
                    if changed:
                        runner.dump(out / "startup-pending.json", launch)
                    if now - preparation["started"] >= STEAM_PREPARATION_LIMIT:
                        raise TimeoutError("Steam launch is still pending at " + progress["task"])
                    time.sleep(.35)
                    continue
            if preparation:
                # Completed can precede the real child of a launcher. Give the
                # process/window its normal budget once, across worker failure.
                preparation.update(resumed=now, handoff="owned_process" if owner else "Completed")
                deadline = launch["deadline"] = now + cfg["startup_timeout"]
                runner.dump(out / "startup-pending.json", launch)
                if owner is None:
                    continue
            return owner, deadline
        except (OSError, RuntimeError, subprocess.SubprocessError, ValueError) as error:
            if not recovery or not marker:
                raise
            # An unreadable log, ambiguous action or expired worker budget is
            # not proof that Steam has stopped preparing the game.
            if not intervention:
                intervention = True
                try:
                    print("HUMAN_INTERVENTION_REQUIRED=" + str(out), flush=True)
                except OSError:
                    pass  # A disconnected supervisor cannot release protection.
                try:
                    runner.dump(out / "steam-intervention-required.json", dict(
                        time=runner.stamp(), error=str(error), state="waiting_with_original_file_locks_held"))
                except OSError:
                    pass
            time.sleep(2)


def recover_launch(cfg, out, existing):
    # Parent watchdog can see a Steam child that appeared after the worker stopped.
    # Use only an existing receipt for the actual request and the same nonce proof.
    if existing or not (out / "startup-pending.json").is_file():
        return existing
    launch = json.loads((out / "startup-pending.json").read_text(encoding="utf-8"))
    if launch.get("direct_child"):
        # We cannot reconstruct the original launch handle after an interruption
        # before the owned-process receipt. The parent keeps its protection.
        return None
    owner, _ = wait_for_launch_process(cfg, out, launch, recovery=True)
    if owner:
        windows = bound_windows(owner)
        return owner | windows[0] if len(windows) == 1 else owner
    return None


CRYSIS_GAMES = {"crysis-dx9", "crysis-dx10", "crysis64-dx9", "crysis64-dx10"}
CRYSIS_COMPATIBILITY = ("WIN8RTM", "VISTASP2")
AFFINITY_GAMES = {"just-cause-2"} | CRYSIS_GAMES


def parse_test_affinity(text):
    if not re.fullmatch(r"(?:0[xX][0-9a-fA-F]{1,8}|[0-9]{1,10})", text):
        raise ValueError("Expected a decimal or 0x-prefixed processor mask")
    value = int(text, 16 if text.lower().startswith("0x") else 10)
    if not 0 < value <= 0xffffffff:
        raise ValueError("Expected a nonzero 32-bit processor mask")
    return value


def _affinity_masks(handle):
    mask, system = ctypes.c_size_t(), ctypes.c_size_t()
    get = desktop.k.GetProcessAffinityMask
    get.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_size_t), ctypes.POINTER(ctypes.c_size_t)]
    get.restype = ctypes.c_int
    if not get(handle, ctypes.byref(mask), ctypes.byref(system)):
        raise ctypes.WinError(ctypes.get_last_error())
    return mask.value, system.value


def _set_worker_affinity(mask):
    # The only writable process is this disposable runner worker. Never
    # request a writable handle for Steam, the launcher or its renderer.
    set_mask = desktop.k.SetProcessAffinityMask
    set_mask.argtypes = [ctypes.c_void_p, ctypes.c_size_t]
    set_mask.restype = ctypes.c_int
    if not set_mask(-1, mask):
        raise ctypes.WinError(ctypes.get_last_error())


@contextmanager
def launch_affinity(cfg, out):
    mask = cfg.get("test_affinity_mask")
    if mask is None:
        yield None
        return
    if (type(mask) is not int or not 0 < mask <= 0xffffffff or cfg["game"] not in AFFINITY_GAMES
            or not cfg.get("direct_steam_environment") or sys.argv[1:] != ["--worker", str(out)]
            or Path(sys.argv[0]).resolve() != Path(runner.__file__).resolve()):
        raise ValueError("Test affinity requires an isolated JC2 or Crysis worker")
    groups = desktop.k.GetActiveProcessorGroupCount
    groups.argtypes = []
    groups.restype = ctypes.c_ushort
    if groups() != 1:
        raise RuntimeError("Test affinity requires a single processor group")
    original, system = _affinity_masks(-1)
    if mask & ~(original & system):
        raise ValueError("Test affinity exceeds the worker's initial allowed processors")
    record = dict(worker_pid=os.getpid(), worker_original=original, system=system, requested=mask,
                  carrier_may_inherit=bool(cfg.get("carrier")), worker_restored=False)
    changed = launched = False
    try:
        if mask != original:
            _set_worker_affinity(mask)
            changed = True
        record["worker_at_launch"], _ = _affinity_masks(-1)
        if record["worker_at_launch"] != mask:
            raise RuntimeError("Worker did not observe the requested processor mask")
        yield record
        launched = True
    finally:
        # Do not lose the just-created child's handle if restoration fails.
        # Fail the trial after the normal ownership and recovery journal is bound.
        try:
            if changed:
                _set_worker_affinity(original)
            record["worker_after"], _ = _affinity_masks(-1)
            record["worker_restored"] = record["worker_after"] == original
        except OSError as error:
            record["restore_error"] = str(error)
        if not launched:
            runner.dump(out / "launch-affinity.json", record)


def observe_launch_affinity(record, stage, child, expected, requested):
    handle = int(child._handle)
    observation = dict(pid=child.pid, time=runner.stamp(), mask=None)
    record[stage] = observation
    try:
        created, exited, _, _ = desktop._process_times(handle)
        path = desktop._path(handle)
        if not path or Path(path) != Path(expected) or created < requested or exited:
            raise RuntimeError("Held launch handle is stale or does not match its executable")
        observation.update(created=created, path=path)
        mask, _ = _affinity_masks(handle)
        observation.update(mask=mask, processors=[i for i in range(mask.bit_length()) if mask & (1 << i)])
    except (OSError, RuntimeError) as error:
        observation["error"] = str(error)


def verify_launch_affinity(record, stage, owner):
    observed = record[stage]
    if (not record["worker_restored"] or observed["mask"] != record["requested"]
            or observed["pid"] != owner["pid"] or observed.get("created") != owner["created"]
            or Path(observed["path"]) != Path(owner["path"])):
        raise RuntimeError("Unverified renderer affinity or worker restoration. See launch-affinity.json")


class CrysisProcess:
    """Keep the renderer's query/synchronization handle, separate from the x86 stub."""
    def __init__(self, pid):
        self.pid, self.returncode = pid, None
        self._handle = desktop.k.OpenProcess(desktop.QUERY_SYNC, False, pid)
        if not self._handle:
            raise ctypes.WinError(ctypes.get_last_error())

    def poll(self):
        if self.returncode is None and not desktop._running(self._handle):
            self.returncode = _winapi.GetExitCodeProcess(self._handle)
        return self.returncode

    def wait(self, timeout):
        if not desktop._wait_exit(self._handle, desktop._timeout_ms(timeout)):
            raise subprocess.TimeoutExpired("Crysis64.exe", timeout)
        return self.poll()

    def close(self):
        if self._handle:
            desktop.k.CloseHandle(self._handle)
            self._handle = None


def crysis_handoff(cfg, out, stub, requested, deadline):
    launcher = cfg["crysis_launcher"]
    executable = Path(cfg["executable"])
    handle = int(stub._handle)
    created, exited, _, _ = desktop._process_times(handle)
    path = desktop._path(handle)
    if not path or Path(path) != Path(launcher["path"]) or created < requested:
        raise RuntimeError("Crysis launcher handle does not match the protected request")
    record = dict(pid=stub.pid, path=path, created=created, requested=requested, sha256=launcher["sha256"])
    runner.dump(out / "crysis-launcher.json", record)
    while time.monotonic() < deadline:
        rows = runner.process_inventory(executable)
        if not rows:
            # This stub can return 1 as soon as it creates a renderer.
            # A process-table snapshot may have raced with the handoff.
            if exited and stub.poll() is not None:
                raise RuntimeError(f"Crysis launcher exited without a renderer (code {stub.returncode})")
            _, exited, _, _ = desktop._process_times(handle)
            time.sleep(.15)
            continue
        if (len(rows) != 1 or rows[0].get("ParentProcessId") != stub.pid
                or Path(rows[0].get("ExecutablePath") or "") != executable):
            raise RuntimeError("Unverified or ambiguous Crysis64 launcher handoff")
        child = CrysisProcess(rows[0]["ProcessId"])
        try:
            leaf, metrics = runner.steam_launch_parent(child.pid)
            current = desktop._path(child._handle)
            born, ended, _, _ = desktop._process_times(child._handle)
            first, exited, _, _ = desktop._process_times(handle)
            if (not current or Path(current) != executable or not leaf or not metrics
                    or leaf.get("ProcessId") != child.pid or leaf.get("ParentProcessId") != stub.pid
                    or Path(leaf.get("ExecutablePath") or "") != executable or metrics["created"] != born
                    or first != created or born < created or (exited and born > exited)
                    or ended or child.poll() is not None or time.monotonic() >= deadline):
                raise RuntimeError("Crysis64 parent, creation time or retained handle changed")
            record.update(exited=exited, child_pid=child.pid, child_created=born, child_path=current)
            if cfg.get("crysis_float_exceptions_off"):
                line = leaf.get("CommandLine")
                record["float_exceptions_off_in_child_argv"] = (
                    bool(re.search(r'(?i)(?:^|\s)"?\+sys_float_exceptions"?\s+"?0"?(?:\s|$)', line))
                    if line else None)
            runner.dump(out / "crysis-launcher.json", record)
            return child
        except BaseException:
            child.close()
            raise
    raise TimeoutError("No verified Crysis64 renderer before the launch deadline")


class SteamSession(runner.Session):
    prepared_controller = None
    carrier = None

    def batman_renderer(self):
        """Wait for one stable UE3 renderer. Never select a splash by prefix or size alone."""
        owner, child = self.window, self.steam_game_child
        if child.pid != owner["pid"] or not desktop._same_handle(int(child._handle), owner):
            raise RuntimeError("Batman renderer lost the original game process")
        candidates, observations = [], []
        for window in bound_windows(owner):
            if not desktop.window_alive(window):
                continue
            try:
                details = batman_window_details(window)
            except (OSError, RuntimeError):
                details = dict(available=False)
            title = window.get("title", "")
            eligible = (direct_window_matches(title, self.cfg) and details.get("visible")
                        and details.get("window_class") == "LaunchUnrealUWindowsClient"
                        and details["width"] >= 320 and details["height"] >= 200 and desktop.window_alive(window))
            if len(observations) < 8:
                observations.append(dict(hwnd=window["hwnd"], title=title[:100], **details, eligible=bool(eligible)))
            if eligible:
                candidates.append((window, details))
        summary = dict(candidates=len(candidates), windows=observations)
        history = getattr(self, "_batman_windows", [])
        if not history or history[-1]["observation"] != summary:
            history = [*history[-7:], dict(time=runner.stamp(), observation=summary)]
            self._batman_windows = history
            runner.dump(self.out / "batman-windows.json", dict(pid=owner["pid"], created=owner["created"],
                        requested=self.cfg.get("display_request"), requested_api=self.cfg["batman"]["api"], history=history))
        if len(candidates) != 1:
            self._batman_pending = None
            return None
        window, details = candidates[0]
        signature = (window["hwnd"], window["title"], details["width"], details["height"])
        if getattr(self, "_batman_pending", None) != signature:
            self._batman_pending = signature
            return None
        return window

    def refresh_startup_window(self, *, require_title=False):
        if not self.cfg.get("batman"):
            return super().refresh_startup_window(require_title=require_title)
        candidate = self.batman_renderer()
        if not candidate:
            return False
        if candidate["hwnd"] != self.window["hwnd"]:
            if desktop.window_exists(self.window["hwnd"]):
                raise RuntimeError("Batman startup HWND was not retired before replacement")
            self.window = self.window | candidate
            runner.dump(self.out / "owned-process.json", self.window)
            self.event("batman_renderer_rebound", **self.window)
        return True

    def verified_batman_window(self):
        candidate = self.batman_renderer()
        return bool(candidate and candidate["hwnd"] == self.window["hwnd"])

    def batman_startup_resize(self, original):
        """Allow an initial render-size to desktop-size transition on the already bound HWND."""
        identity = self.window["hwnd"], self.window.get("title")
        if not original or original[:2] != identity or original == self._batman_pending:
            return None
        for _ in range(5):
            pending = self._batman_pending
            if not pending or pending[:2] != identity:
                return None
            rect = desktop.client_screen_rect(self.window)
            time.sleep(.2)
            # Re-enumerate the unique visible renderer and recheck the retained
            # process handle. Never adopt another window or settle during OCR.
            if not self.verified_batman_window():
                continue
            if (self._batman_pending == pending and pending[2:] == (rect[2] - rect[0], rect[3] - rect[1])
                    and desktop.client_screen_rect(self.window) == rect):
                self.event("batman_startup_resized", hwnd=identity[0], initial=original[2:], settled=pending[2:])
                return rect

    def launch_direct_steam_game(self):
        self.launch_started = time.monotonic()
        deadline = self.launch_started + self.cfg["startup_timeout"]
        # Bind the original process handle and use only a child-local Steam app environment.
        expected_steam = Path(self.cfg["steam"])
        steam = [row for row in runner.process_inventory(expected_steam)
                 if row.get("ExecutablePath") and Path(row["ExecutablePath"]) == expected_steam]
        if len(steam) != 1:
            raise RuntimeError("Direct Steam launch requires its exact already running client")
        executable = Path(self.cfg["executable"])
        fallback = self.cfg.get("batman", {}).get("launcher")
        if fallback and (runner.process_inventory(fallback["path"]) or runner.sha(fallback["path"]) != fallback["sha256"]):
            raise RuntimeError("An existing or changed Batman launcher cannot be adopted")
        launcher = self.cfg.get("crysis_launcher")
        if launcher and (runner.process_inventory(launcher["path"])
                         or runner.sha(launcher["path"]) != launcher["sha256"]):
            raise RuntimeError("An existing or changed Crysis launcher cannot be used")
        argv = [launcher["path"] if launcher else str(executable), *self.cfg.get("steam_args", ())]
        cwd = executable.parent
        if self.cfg.get("complete_benchmark") or self.cfg.get("benchmark_loop"):
            cwd = prepare_benchmark(self.cfg, self.out, argv)
        env = child_environment(self.cfg)
        if fallback and self.cfg["batman"].get("seeds"):
            # Same no-argument entry and working directory as RunLauncher.bat.
            # Never pass the launcher's PID or window to the game/capture gate.
            prepare_batman_launcher(self.cfg, self.out, env)
            self.launch_started = time.monotonic()
            deadline = self.launch_started + self.cfg["startup_timeout"]
        if self.cfg.get("portal_profile"):
            if portal_profile(self.cfg) != Path(self.cfg["portal_profile"]):
                raise RuntimeError("Steam user changed after Portal 2 preflight")
            if runner.sha(self.cfg["portal_profile"]) != self.cfg["portal_profile_sha256"]:
                raise RuntimeError("Portal 2 configuration changed before launch")
        if self.cfg.get("portal_configs"):
            verify_portal_configs(self.cfg, self.out)
            self.event("portal_configs_verified", protected_configs=len(self.cfg["portal_configs"]))
        command = argv
        if self.cfg["game"] == "tomb-raider-2013" and "-benchmarkini" in argv:
            command = tomb_command_line(argv)
        runner.dump(self.out / "startup-pending.json", dict(time=runner.stamp(), command=argv, cwd=str(cwd),
                    windows_command_line=command if isinstance(command, str) else subprocess.list2cmdline(argv),
                    deadline=deadline, direct_child=True))
        requested = FILETIME_EPOCH + time.time_ns() // 100
        with launch_affinity(self.cfg, self.out) as affinity:
            child = subprocess.Popen(command, cwd=cwd, env=env, creationflags=subprocess.CREATE_NO_WINDOW)
        try:
            if launcher:
                self.crysis_stub = child
                if affinity:
                    observe_launch_affinity(affinity, "launcher", child, launcher["path"], requested)
                child = crysis_handoff(self.cfg, self.out, child, requested, deadline)
            self.steam_game_child = child
            if affinity:
                observe_launch_affinity(affinity, "game", child, executable, requested)
            pid = self.steam_game_child.pid
            actual = desktop.process_path(pid)
            identity = desktop.process_metrics(pid)
            if not actual or Path(actual) != executable or not identity:
                raise RuntimeError("The directly launched PID did not map the configured game executable")
            self.window = dict(pid=pid, created=identity["created"], path=str(actual), hwnd=0,
                               termination_authorized=True)
            if not desktop.same_process(self.window):
                self.window = None
                raise RuntimeError("Directly launched process identity changed before binding")
            runner.dump(self.out / "owned-process.json", self.window)
        finally:
            if affinity:
                runner.dump(self.out / "launch-affinity.json", affinity)
        self.event("steam_direct_child_bound", **self.window)
        if affinity:
            verify_launch_affinity(affinity, "game", self.window)
        while time.monotonic() < deadline and self.steam_game_child.poll() is None:
            if self.cfg.get("batman"):
                renderer = self.batman_renderer()
                matches = [renderer] if renderer else []
            else:
                matches = [window for window in bound_windows(self.window)
                           if direct_window_matches(window["title"], self.cfg)]
            if len(matches) > 1:
                raise RuntimeError("Multiple render windows for this directly launched process")
            if matches and desktop.window_alive(matches[0]):
                self.window = self.window | matches[0]
                runner.dump(self.out / "owned-process.json", self.window)
                if affinity:
                    observe_launch_affinity(affinity, "window", child, executable, requested)
                    runner.dump(self.out / "launch-affinity.json", affinity)
                    verify_launch_affinity(affinity, "window", self.window)
                self.status["startup"] = ("crysis_launcher_child_and_window_confirmed" if launcher
                                          else "steam_direct_child_and_window_confirmed")
                self.event("window", **self.window)
                if self.cfg.get("tomb_native") or self.cfg.get("batman"):
                    from carrier_guard import source_window_details
                    runner.dump(self.out / "source-window.json", dict(time=runner.stamp(), identity=self.window,
                                cwd=str(cwd), **source_window_details(self.window)))
                return
            time.sleep(.4)
        raise TimeoutError("The owned Steam game did not open its verified window")

    def launch(self):
        if runner.process_inventory(self.cfg["executable"]):
            raise RuntimeError("Target already running before Steam request")
        if self.cfg.get("carrier") and runner.process_inventory(self.cfg["carrier"]["executable"]):
            raise RuntimeError("An existing carrier cannot be adopted")
        if self.cfg.get("controller_prepare"):
            controller_path = Path(self.cfg["controller_path"])
            if runner.sha(controller_path) != virtual_controller.VERIFIED_PREPARE_SHA256:
                raise RuntimeError("Qualified prepare/bind controller changed after preflight")
            self.prepared_controller = virtual_controller.BoundController(
                {"path": self.cfg["executable"]}, controller_path, self.out)
            self.prepared_controller.prepare()
        if self.cfg.get("direct_steam_environment"):
            self.launch_direct_steam_game()
            return
        deadline = time.monotonic() + self.cfg["startup_timeout"]
        if self.cfg.get("bg3_launcher"):
            import bg3_steam

            related = (self.cfg["bg3_launcher"], str(Path(self.cfg["executable"]).with_name("bg3_dx11.exe")))
            if any(runner.process_inventory(path) for path in related):
                raise RuntimeError("BG3 launcher or DirectX process is already running")
            self.bg3_before_logs = set(Path(self.cfg["executable"]).parent.glob("network.*.log"))
            argv = [self.cfg["steam"], "-applaunch", self.cfg["app_id"], *self.cfg["steam_args"]]
            proof = dict(bg3_broker=bg3_steam.log_start(self.cfg["steam"]))
        elif self.cfg.get("steam_uri"):
            argv = [self.cfg["steam"], self.cfg["steam_uri"]]
            proof = dict(steam_log=steam_tracking.log_start(self.cfg["steam"]),
                         required_argument=self.cfg["required_argument"])
        else:
            flag = "-NRNexusGameplayDiag=" + secrets.token_hex(12)
            argv = [self.cfg["steam"], "-applaunch", self.cfg["app_id"], flag, *self.cfg["steam_args"]]
            proof = dict(nonce=flag, steam_console=preflight_steam_launch(self.cfg["steam"], self.cfg["app_id"]))
            if self.cfg.get("luto_launcher"):
                import luto_steam
                proof.update(luto_broker=luto_steam.broker(self.cfg),
                             steam_log=steam_tracking.log_start(self.cfg["steam"]))
        launch = dict(time=runner.stamp(), command=argv, deadline=deadline,
                      after=time.time_ns() // 100 + FILETIME_EPOCH, **proof)
        runner.dump(self.out / "startup-pending.json", launch)
        subprocess.Popen(argv, cwd=self.out, creationflags=subprocess.CREATE_NO_WINDOW)
        self.window, deadline = wait_for_launch_process(self.cfg, self.out, launch)
        if self.window is not None:
            runner.dump(self.out / "owned-process.json", self.window)
            self.event("steam_launch_bound", **self.window)
            while time.monotonic() < deadline:
                if not desktop.same_process(self.window):
                    raise RuntimeError("Owned game exited before its first usable window")
                windows = bound_windows(self.window)
                if self.cfg.get("pal7_engine_log"):
                    windows = self.pal7_render_windows(windows)
                if self.cfg.get("game") == "forest":
                    windows = [window for window in windows if window["title"] == "SonsOfTheForest"]
                if self.cfg.get("bg3_launcher"):
                    windows = [window for window in windows if self.bg3_window_title(window)]
                if self.cfg.get("game") == "mhr":
                    windows = [window for window in windows if window["title"].strip() == "Monster Hunter Rise"]
                if self.cfg.get("luto_launcher"):
                    windows = [window for window in windows if window["title"].strip().casefold() == "luto"
                               and desktop.window_alive(window)]
                if len(windows) > 1:
                    raise RuntimeError("Multiple windows belong to this game; refusing input")
                if windows:
                    self.window.update(windows[0])
                    runner.dump(self.out / "owned-process.json", self.window)
                    self.status["startup"] = ("steam_luto_registration_and_window_confirmed"
                                              if self.cfg.get("luto_launcher") else
                                              "steam_bg3_ancestry_and_window_confirmed"
                                              if self.cfg.get("bg3_launcher") else
                                              "steam_app_tracking_and_window_confirmed" if self.cfg.get("steam_uri")
                                              else "steam_nonce_and_window_confirmed")
                    self.event("window", **self.window)
                    return
                time.sleep(.35)
        raise TimeoutError("Steam did not produce the exact game process and a window")

    def pal7_render_windows(self, windows):
        import pal7_scene

        title = Path(self.cfg["install"]).name
        matches = [window for window in windows
                   if window["title"] == title and desktop.window_alive(window)]
        if not matches:
            return []
        try:
            with Path(self.cfg["pal7_engine_log"]).open("rb") as stream:
                stream.seek(max(0, os.fstat(stream.fileno()).st_size - 2_500_000))
                log = stream.read(2_500_000).decode("utf-8", "replace")
        except FileNotFoundError:
            return []
        started = datetime.fromtimestamp((self.window["created"] - FILETIME_EPOCH) / 1e7)
        return matches if pal7_scene.login_ready(log, started) else []

    def pal7_continue(self):
        import pal7_scene

        save = Path(self.cfg["save_path"])
        template = Path(self.cfg["reference_image"])
        if runner.sha(template) != self.cfg["reference_sha256"]:
            raise RuntimeError("PAL7 reference changed after preflight")
        deadline = time.monotonic() + self.cfg["load_timeout"]
        scratch = self.out / "pal7-latest-menu.png"
        engine = Path(self.cfg["pal7_engine_log"])
        with pal7_scene.reference_image(template) as reference:
            while time.monotonic() < deadline:
                desktop.capture(self.window, scratch, activate=False)
                with pal7_scene.Image.open(scratch) as image:
                    found = pal7_scene.locate_continue(image, reference)
                if found is not None:
                    break
                time.sleep(.35)
            else:
                raise TimeoutError("The owned PAL7 window did not show the verified 4K Continue menu")
        if (pal7_scene.latest_continue_save(Path(self.cfg["pal7_save_root"])) != save
                or runner.sha(save) != self.cfg["save_sha256"]):
            raise RuntimeError("PAL7 Continue save changed after preflight")
        x, y, scores = found
        with engine.open("rb") as stream:
            initial = os.fstat(stream.fileno())
            offset = stream.seek(0, os.SEEK_END)
            self.event("pal7_continue", point=[x, y], scores=scores, log_offset=offset,
                       image_sha256=runner.sha(scratch))
            desktop.click(self.window, x, y, activate=False)
            while time.monotonic() < deadline:
                desktop.require_foreground(self.window, "PAL7 save confirmation")
                current = engine.stat()
                count = current.st_size - offset
                if (current.st_dev, current.st_ino) != (initial.st_dev, initial.st_ino) or count < 0:
                    raise RuntimeError("PAL7 log rotated or truncated during Continue")
                if count > 2_500_000:
                    raise RuntimeError("PAL7 log exceeded the bounded scene window")
                stream.seek(offset)
                fresh = stream.read(count).decode("utf-8", "replace").rpartition("\n")[0]
                if pal7_scene.loaded_save_103(fresh):
                    self.status["save_load"] = "pal7_save_103_level_001_confirmed"
                    runner.dump(self.out / "scene.json", dict(time=runner.stamp(), scene="continue-103",
                        save="103.sav", saved_file_sha256=self.cfg["save_sha256"], identity=self.window,
                        observed_map="Level_001", game_log_bytes_after_click=count))
                    return
                time.sleep(.25)
        raise TimeoutError("No scene receipt after the verified PAL7 Continue click")

    def forest_day_00(self):
        import forest_scene

        directory = Path(self.cfg["reference_dir"])
        references = forest_scene.load_references(directory)
        for name, digest in self.cfg["reference_sha256"].items():
            if runner.sha(directory / (name + ".png")) != digest:
                raise RuntimeError("Forest reference changed after preflight: " + name)
        scratch = self.out / "forest-latest.png"
        save_root = Path(self.cfg["forest_save_root"])
        log = Path(self.cfg["forest_engine_log"])
        before_click = None

        def observe():
            desktop.capture(self.window, scratch, activate=False)
            with forest_scene.Image.open(scratch) as image:
                return forest_scene.normalize(image) if image.size == forest_scene.SIZE else forest_scene.Image.new("L", (1, 1))

        def click(stage, x, y):
            nonlocal before_click
            if stage == "saves":
                actual = {str(p): runner.sha(p) for p in forest_scene.save_inputs(save_root)}
                if actual != self.cfg["forest_save_sha256"]:
                    raise RuntimeError("The verified Forest Day 00 save changed after preflight")
                stat = log.stat()
                before_click = (stat.st_dev, stat.st_ino, stat.st_size)
            desktop.click(self.window, x, y, activate=False)
            self.event("forest_input", state=stage, point=[x, y])

        def loaded():
            with log.open("rb") as stream:
                stat = os.fstat(stream.fileno())
                dev, ino, offset = before_click
                count = stat.st_size - offset
                if (stat.st_dev, stat.st_ino) != (dev, ino) or not 0 <= count <= 2_500_000:
                    raise RuntimeError("Forest Player.log changed identity or exceeded the scene window")
                stream.seek(offset)
                return forest_scene.loaded_since_click(stream.read(count).decode("utf-8", "replace"))

        def record(stage, image, scores):
            image.save(self.out / ("forest-" + stage + ".png"))
            self.event("forest_scene", state=stage, scores=scores)

        scene = forest_scene.navigate(references, observe, click, record, loaded,
                                      time.monotonic() + self.cfg["load_timeout"])
        self.status["save_load"] = "forest_day_00_visual_and_log_confirmed"
        runner.dump(self.out / "scene.json", dict(time=runner.stamp(), identity=self.window,
                    save_sha256=self.cfg["forest_save_sha256"], **scene))

    @staticmethod
    def bg3_window_title(window):
        title = window["title"].casefold()
        return title.startswith("baldur") and "(vulkan)" in title

    def bg3_continue(self):
        import bg3_scene

        save = Path(self.cfg["save_path"])
        profile = Path(self.cfg["bg3_profiles"])
        expected = self.cfg["bg3_save_name"]
        started = False
        needs_focus = True
        previous = None
        image = self.out / "bg3-latest-menu.png"
        observing = time.monotonic()
        deadline = observing + self.cfg["load_timeout"]
        stable_since = None
        while time.monotonic() < deadline:
            if needs_focus:
                # BG3 can rebuild the Vulkan swapchain on the same HWND about
                # five seconds after binding. Observe without taking focus or
                # reading pixels, including when ReShade is not installed.
                hwnd = self.window["hwnd"]
                if not self.refresh_startup_window():
                    stable_since = None
                elif not self.bg3_window_title(self.window):
                    raise RuntimeError("Recreated BG3 window is not the bound Vulkan renderer")
                elif desktop.u.IsHungAppWindow(self.window["hwnd"]):
                    stable_since = None
                elif stable_since is None or self.window["hwnd"] != hwnd:
                    stable_since = time.monotonic()
                now = time.monotonic()
                if now >= deadline:
                    continue
                if stable_since is None or now - stable_since < 6:
                    time.sleep(min(.25, deadline - now))
                    continue
                self.event("bg3_startup_window_stable", hwnd=self.window["hwnd"], pid=self.window["pid"],
                           elapsed_ms=round((now - observing) * 1000), stable_ms=round((now - stable_since) * 1000))
            try:
                if needs_focus:
                    self.activate(startup_observation=True)
                    needs_focus = False
                desktop.capture(self.window, image, activate=False)
            except desktop.WindowDestroyed:
                if started:
                    raise
                needs_focus = True
                stable_since = None
                previous = None
                continue
            except RuntimeError as error:
                if not started and not needs_focus:
                    foreground = desktop.u.GetForegroundWindow()
                    pid = ctypes.c_ulong()
                    if foreground:
                        desktop.u.GetWindowThreadProcessId(foreground, ctypes.byref(pid))
                    self.event("bg3_startup_capture_failed", hwnd=self.window["hwnd"], pid=self.window["pid"],
                               foreground_hwnd=int(foreground or 0), foreground_pid=pid.value, error=str(error))
                raise
            proc = subprocess.run([self.cfg["ocr_executable"], str(image)], cwd=self.out,
                                  capture_output=True, check=True, timeout=8)
            observation = json.loads(proc.stdout.decode("utf-8-sig"))
            if not started and bg3_scene.choose(observation["lines"], "title", ""):
                desktop.key(self.window, "ENTER", seconds=.18, activate=False)
                started = True
                previous = None
                self.event("bg3_title_started")
                time.sleep(.9)
                continue
            decision = bg3_scene.choose(observation["lines"], "main", "", continue_target_proven=True)
            if decision and decision[0] == "continue":
                x, y = bg3_scene.point(decision[1])
                if previous and abs(previous[0] - x) <= 12 and abs(previous[1] - y) <= 12:
                    runner.dump(self.out / "bg3-menu.json", observation)
                    break
                previous = (x, y)
            else:
                previous = None
            time.sleep(.55)
        else:
            raise TimeoutError("No unique BG3 Continue in two stable verified menu observations")
        target, _ = bg3_scene.latest_story_save(profile, expected)
        if target != save or runner.sha(save) != self.cfg["save_sha256"]:
            raise RuntimeError("BG3 expected Continue save changed after preflight")
        logs = [path for path in Path(self.cfg["executable"]).parent.glob("network.*.log")
                if path not in self.bg3_before_logs
                and path.stat().st_mtime_ns // 100 + FILETIME_EPOCH >= self.window["created"]]
        if len(logs) != 1:
            raise RuntimeError("Expected one newly created network log for the owned BG3 renderer")
        log = logs[0]
        with log.open("rb") as stream:
            initial = os.fstat(stream.fileno())
            if initial.st_size > 1 << 20:
                raise RuntimeError("BG3 new network log already exceeds the startup bound")
            prefix = stream.read(initial.st_size)
            if len(prefix) != initial.st_size:
                raise RuntimeError("BG3 network-log offset changed before Continue")
            desktop.click(self.window, x, y, activate=False)
            self.event("bg3_continue", point=[x, y], log_name=log.name, offset=len(prefix))
            finish = time.monotonic() + 46
            while time.monotonic() < finish:
                desktop.require_foreground(self.window, "BG3 exact Continue confirmation")
                current = log.stat()
                if (current.st_dev, current.st_ino) != (initial.st_dev, initial.st_ino):
                    raise RuntimeError("BG3 network log changed identity during Continue")
                stream.seek(0)
                raw = stream.read((1 << 21) + 1)
                if len(raw) > (1 << 21) or not raw.startswith(prefix):
                    raise RuntimeError("BG3 network log prefix changed during Continue or exceeded the guard")
                suffix = raw[len(prefix):].rpartition(b"\n")[0]
                if bg3_scene.loaded_exact_target(suffix, expected, require_running=True):
                    self.status["save_load"] = "bg3_exact_save_and_both_running_confirmed"
                    runner.dump(self.out / "scene.json", dict(time=runner.stamp(), scene="continue-save",
                        save_name=expected, save_sha256=self.cfg["save_sha256"], identity=self.window,
                        network_log=log.name, log_offset=len(prefix), server_running=True, client_running=True))
                    return
                time.sleep(.3)
        raise TimeoutError("BG3 did not confirm the expected save and both Running transitions")

    def mhr_title_probe(self):
        helper = Path(self.cfg["controller_path"])
        if runner.sha(helper) != virtual_controller.VERIFIED_SHA256:
            raise RuntimeError("Qualified title controller changed after preflight")
        deadline = time.monotonic() + self.cfg["load_timeout"]
        while time.monotonic() < deadline:
            reading = self.observe("mhr-title")
            if mhr_title_text(reading["text"]):
                break
            time.sleep(.55)
        else:
            raise TimeoutError("The owned Monster Hunter Rise window did not show the verified title prompt")
        self.evidence("mhr-title")
        pad = virtual_controller.BoundController(self.window, helper, self.out)
        try:
            pad.attach()
            pad.press("A")
        finally:
            pad.close()
        runner.dump(self.out / "scene.json", dict(time=runner.stamp(), identity=self.window,
                    scene="title-probe", controller_a_readback=True))
        self.status["functionality"] = "title_and_controller_readback_only"

    def verify_re4_modules(self, paths, phase):
        binary = Path(self.cfg["executable"]).parent
        expected = runner.expected_addon_path(self.cfg, MODULES[0])
        local = [p for p in map(Path, paths) if p.parent == binary and p != expected]
        proxies = {"dinput8.dll", "d3d12.dll", "xapofx1_5.dll"}
        unexpected = [str(p) for p in local if p.name.casefold() in proxies
                      or p.suffix.casefold() in (".addon", ".addon64")]
        runner.dump(self.out / f"re4-modules-{phase}.json", dict(time=runner.stamp(), pid=self.window["pid"],
                    unexpected=unexpected, modules=list(map(str, paths))))
        if not runner.addon_mapping_matches(self.cfg, paths, expected) or unexpected:
            raise RuntimeError("RE4 add-on isolation changed: " + str(unexpected))

    def re4_title_probe(self):
        deadline = time.monotonic() + self.cfg["load_timeout"]

        def wait(label, recognized):
            while time.monotonic() < deadline:
                if recognized(self.observe(label)["text"]):
                    self.evidence(label)
                    return
                time.sleep(.6)
            raise TimeoutError(f"RE4 menu was not confirmed: {label}")

        scene = self.cfg["steam_scene"]
        pad = virtual_controller.BoundController(self.window, Path(self.cfg["controller_path"]), self.out)
        try:
            # RE Engine can still be enumerating a newly attached controller
            # after XInput has already confirmed its first press.
            pad.attach()
            wait("re4-title", re4_title_text)
            pad.press("A")
            if scene in ("story-probe", "continue-probe", "checkpoint"):
                wait("re4-main", re4_story_selected)
                pad.press("A")
            if scene in ("continue-probe", "checkpoint"):
                wait("re4-story", re4_continue_selected)
                pad.press("A")
        finally:
            pad.close()
        record = dict(identity=self.window, scene=scene, controller_a_readback=True)
        if scene == "checkpoint":
            reference = re4_checkpoint(self.cfg["reference_dir"])
            path = self.out / "re4-checkpoint.png"
            while time.monotonic() < deadline:
                self.activate()
                desktop.capture(self.window, path, activate=False)
                with stray_scene.image(path) as image:
                    matched, scores = stray_scene.matches("checkpoint", image, reference, regions=RE4_REGIONS)
                self.event("re4_checkpoint", scores=scores, matched=matched)
                if matched:
                    self.status["save_load"] = "re4_continue_checkpoint_visual_match"
                    record.update(evidence="known_checkpoint", scores=scores, sha256=runner.sha(path),
                                  reference_sha256=self.cfg["reference_sha256"])
                    break
                time.sleep(.5)
            else:
                raise TimeoutError("RE4 did not reach the verified checkpoint")
        runner.dump(self.out / "scene.json", dict(time=runner.stamp(), **record))
        self.status["functionality"] = "known_checkpoint" if scene == "checkpoint" else "title_and_controller_readback_only"

    def re4_window_evidence(self, phase):
        windows = bound_windows(self.window)
        if len(windows) != 1 or windows[0]["hwnd"] != self.window["hwnd"]:
            raise RuntimeError("RE4 no longer owns a unique capture window")
        review = self.out / runner.output_lifecycle.CAPTURE_REVIEW
        review.mkdir(exist_ok=True)
        path = review / f"re4-window-{phase}.png"
        metrics = desktop.capture(self.window, path, activate=False)
        self.event("frame_capture", label=path.stem, pid=self.window["pid"], hwnd=self.window["hwnd"],
                   metrics=metrics, sha256=runner.sha(path))

    def verify_module(self):
        if self.cfg.get("bridge_control"):
            from carrier_guard import verify_control
            self.status["mod_load"] = verify_control(self.cfg, self.window, self.out)
            return
        if self.cfg.get("carrier"):
            from carrier_guard import Carrier

            self.carrier = Carrier(self.cfg, self.window, self.out)
            self.carrier.bind()
            self.status["mod_load"] = "game_bridge_and_carrier_addon_confirmed"
            self.status["carrier"] = self.carrier.identity
            return
        if self.cfg.get("native_game_control"):
            paths = [Path(p) for p in desktop.modules(self.window)]
            binary = Path(self.cfg["executable"]).parent
            system32 = Path(os.environ["WINDIR"]) / "System32"
            names = {"dxgi.dll", "d3d11.dll", "d3d12.dll", "reshade64.dll",
                     "nexus-temporal.dll", "frayxel_d3d12.dll"}
            unexpected = [p for p in paths if
                          (p.name.casefold() in names and p.parent != system32) or
                          p.suffix.casefold() in (".addon", ".addon64") or
                          ("nr-nexus" in {part.casefold() for part in p.parts})]
            verified = [str(p) for p in paths if p.name.casefold() == "dxgi.dll" and
                        p.parent == system32]
            runner.dump(self.out / "native-loaded-modules.json", dict(time=runner.stamp(),
                        pid=self.window["pid"], system_dxgi=verified,
                        unexpected=list(map(str, unexpected)), modules=list(map(str, paths))))
            if (unexpected or len(verified) != 1 or (binary / "dxgi.dll").exists()):
                raise RuntimeError("Native control: local graphics proxy or add-on present")
            self.status["mod_load"] = "native_no_plugin_confirmed"
            return
        # Candidate matching and module loading are separate evidence; neither
        # implies that NR or FG ran. Companions can load later, in the collector.
        required = runner.expected_addon_path(self.cfg, MODULES[0])
        deadline = time.monotonic() + 12
        while time.monotonic() < deadline:
            if not desktop.same_process(self.window):
                raise RuntimeError("Game exited before module verification")
            paths = desktop.modules(self.window)
            if runner.addon_mapping_matches(self.cfg, paths, required):
                if self.cfg.get("game") == "re4-dx12":
                    self.verify_re4_modules(paths, "loaded")
                digest = runner.sha(required)
                if digest != self.cfg["addon_sha256"]:
                    raise RuntimeError("Installed add-on changed after preflight")
                runner.dump(self.out / "loaded-module.json",
                            dict(time=runner.stamp(), path=str(required), sha256=digest, pid=self.window["pid"]))
                self.status["mod_load"] = "mapped_path_and_disk_sha_confirmed"
                return
            time.sleep(.35)
        raise TimeoutError("Expected add-on never mapped into this process")

    def ffxv_05(self):
        save = Path(self.cfg["save_path"])
        graphics = Path(self.cfg["graphics_path"])
        helper = Path(self.cfg["controller_path"])
        for path, digest in ((save, self.cfg["save_sha256"]), (graphics, self.cfg["graphics_sha256"]),
                             (helper, virtual_controller.VERIFIED_SHA256)):
            if runner.sha(path) != digest:
                raise RuntimeError("Qualified FF XV input changed after preflight: " + path.name)
        references = ffxv_scene.load_references(self.cfg["reference_dir"])
        controller = virtual_controller.BoundController(self.window, helper, self.out)
        try:
            # Match the observed runner's 170-second run and 12-second exit reserve
            # for scene entry. An explicitly requested collector has its own budget.
            ffxv_scene.navigate(self.window, self.out, references, controller,
                                self.launch_started + 158, self.event, self.verify_module)
        finally:
            controller.close()
        self.status["save_load"] = "ffxv_slot_05_hammerhead_confirmed"
        runner.dump(self.out / "scene.json", dict(time=runner.stamp(), scene="hammerhead-05",
                    slot=5, saved_file_sha256=self.cfg["save_sha256"], identity=self.window))

    def forest_config_launcher(self):
        # Unity's initial configuration dialog is not the rendering window.
        # Choose only its actual Play button; keep the startup owner and
        # allow the existing same-process HWND retirement to establish the game.
        if self.cfg['game'] != 'the-forest' or self.window.get('title') != 'TheForest Configuration':
            return False
        self.activate(startup_observation=True)
        desktop.capture(self.window, self.out / 'unity-launcher.png', activate=False)
        buttons = desktop.visible_child_buttons(self.window)
        self.event('unity_launcher_buttons', buttons=buttons)
        play = [item for item in buttons if item['title'].replace('&', '').strip().casefold() in ('play', 'play!')]
        if len(play) != 1:
            raise RuntimeError('The Forest launcher Play button not identified')
        desktop.click(self.window, play[0]['x'], play[0]['y'], activate=False)
        return True

    def smoke(self):
        # Steam window-only launches may replace the initial HWND before any
        # input. Rebind only the already verified process, using the existing
        # startup observation and load deadline.
        if self.cfg["steam_scene"] in ("window", "benchmark", "gpu-benchmark", "laser-intro"):
            deadline = time.monotonic() + self.cfg["load_timeout"]
            launcher_hwnd = None
            while time.monotonic() < deadline:
                if self.refresh_startup_window(require_title=True):
                    try:
                        self.activate(startup_observation=True)
                        if launcher_hwnd == self.window['hwnd']:
                            time.sleep(.25)
                            continue
                        if self.forest_config_launcher():
                            launcher_hwnd = self.window['hwnd']
                            continue
                        break
                    except desktop.WindowDestroyed:
                        pass
                time.sleep(min(.25, max(0, deadline - time.monotonic())))
            else:
                raise TimeoutError("The owned Steam game did not retain its startup window")
        # BG3 observes and may rebind its initial Vulkan HWND before any input.
        elif self.cfg["steam_scene"] != "continue-save":
            self.activate()
        if self.cfg["steam_scene"] == "main-title":
            import luto_scene

            review = self.out / runner.output_lifecycle.CAPTURE_REVIEW
            review.mkdir(exist_ok=True)
            receipt = luto_scene.confirm_owned_title(self, time.monotonic() + self.cfg["load_timeout"])
            (self.out / "luto-title-before.png").rename(review / "luto-title-before.png")
            runner.dump(self.out / "scene.json", dict(time=runner.stamp(), **receipt))
            self.verify_module()
            self.capture_hold()
            luto_scene.confirm_owned_title(self, time.monotonic() + 12, phase="after")
            (self.out / "luto-title-after.png").rename(review / "luto-title-after.png")
            self.status["functionality"] = "luto_title_confirmed_at_both_boundaries"
            return
        if self.cfg["steam_scene"] == "continue":
            fsr2 = self.cfg.get("bridge_curse_fsr2", False)
            directory = Path(self.cfg["reference_dir"])
            if fsr2:
                for name, digest in self.cfg["reference_sha256"].items():
                    if runner.sha(directory / name) != digest:
                        raise RuntimeError("Bridge Curse reference changed after preflight: " + name)
            scene = bridge_curse_scene.navigate(
                self.window, self.out, bridge_curse_scene.load_references(directory, fsr2=fsr2),
                time.monotonic() + self.cfg["load_timeout"], self.event, fsr2=fsr2)
            self.status["save_load"] = "bridge_curse_checkpoint_confirmed"
            if fsr2 or self.cfg.get("capture_script"):
                if self.cfg.get("carrier"):
                    self.verify_module()
                    scene["api"] = self.carrier.identity["api"].replace("dx", "d3d")
                else:
                    scene["api"] = bridge_curse_scene.present_api(self.window)
                scene["expected_api"] = "d3d" + self.cfg["steam_args"][0][-2:]
            runner.dump(self.out / "scene.json", dict(time=runner.stamp(), identity=self.window, **scene))
            if fsr2 and scene["api"] != scene["expected_api"]:
                raise RuntimeError("Bridge Curse Present API missing or unexpected: " + str(scene["api"]))
        if self.cfg["steam_scene"] == "continue-save":
            self.bg3_continue()
        if self.cfg["steam_scene"] == "day-00":
            self.forest_day_00()
        if self.cfg["steam_scene"] == "continue-103":
            self.pal7_continue()
        if self.cfg["steam_scene"] == "hammerhead-05":
            self.ffxv_05()
        if self.cfg["steam_scene"] in ("dead-city", stray_scene.SLOT2_SCENE):
            self.stray_save_scene()
        else:
            if not self.cfg.get("carrier") or self.carrier is None:
                self.verify_module()
            if self.cfg["steam_scene"] in ("title-probe", "story-probe", "continue-probe", "checkpoint"):
                if self.cfg["game"] == "re4-dx12":
                    self.re4_title_probe()
                else:
                    self.mhr_title_probe()
            if self.cfg.get("batman"):
                self.batman_scene()
                return
            if self.cfg["steam_scene"] == "benchmark" and self.cfg.get("game") == "just-cause-2":
                # Existing title observations were taken after the startup movies.
                # Elapsed time is only a sampling offset, never evidence for input.
                time.sleep(max(0, self.launch_started + JC2_TITLE_OBSERVATION - time.monotonic()))
                with ExitStack() as scope:
                    if not self.just_cause_menu(scope, after_close=False, benchmark=True):
                        raise RuntimeError("Just Cause 2 benchmark menu was not verified")
                if not self.cfg.get("jc2_benchmark"):
                    self.capture_hold()
                    self.status["functionality"] = "jc2_benchmark_menu_observed"
                return
            if self.cfg["steam_scene"] == "benchmark":
                self.stage_tomb_benchmark()
            if self.cfg.get("game") == "re4-dx12":
                self.re4_window_evidence("before")
            self.capture_hold()
            if self.cfg.get("game") == "re4-dx12" and self.cfg.get("capture_script"):
                self.re4_window_evidence("after")
                self.verify_re4_modules(desktop.modules(self.window), "captured")
            if self.cfg.get("hdr_region") and self.cfg["steam_scene"] != "benchmark":
                self.status["after_capture_region"] = "pending"
                self.observe_carrier_region("after-capture")
                self.status["after_capture_region"] = "verified"
        if self.cfg.get("complete_benchmark"):
            self.wait_benchmark()
        elif self.cfg.get("benchmark_loop"):
            # An active game or a completed collector does not identify the rendered scene.
            self.status["functionality"] = "benchmark_loop_requested_scene_unverified"
        elif self.cfg["steam_scene"] == "laser-intro":
            self.status["functionality"] = "laser_intro_requested_render_window_only"
        elif self.cfg["steam_scene"] in ("benchmark", "gpu-benchmark"):
            self.status["functionality"] = "benchmark_requested_render_window_only"
        elif self.cfg["steam_scene"] not in ("title-probe", "story-probe", "continue-probe", "checkpoint"):
            self.status["functionality"] = "game_entry_only_or_caller_capture"

    def read_client_ocr(self, path):
        proc = subprocess.run([self.cfg["ocr_executable"], str(path), "--prefer-en-US"], cwd=self.out,
                              capture_output=True, check=True, timeout=8)
        return json.loads(proc.stdout.decode("utf-8-sig"))

    def just_cause_region(self, path, size, name):
        """Read only the needed anchors in the same verified full-client image."""
        import guard
        from PIL import Image, ImageChops, ImageFilter, ImageOps

        work = guard._plain_path(self.out / runner.output_lifecycle.CAPTURE_WORK / "jc2")
        work.mkdir(parents=True, exist_ok=True)
        prompt = work / (path.stem + "-" + name + ".png")
        width, height = size
        left, top, right, bottom = {
            "publisher": (.075, .80, .1926, .86),
            "word": (.462, .63, .522, .66),
            "ticker": (0., .886, 1., .925),
            "title-top": (.19, .19, .529, .397),
            "title-bottom": (.275, .388, .773, .563),
            "menu": (.147, .264, .309, .67),
            "benchmark": (.147, .38, .309, .567),
            "benchmark-select": (.163, .575, .205, .61),
            "benchmark-back": (.217, .575, .252, .61),
            "hud": (.010, .912, .112, .974),
            "score": (.194, .019, .465, .985),
            "score-stretched": (.194, .019, .465, .985),
            "score-settings": (.194, .25, .465, .343),
            "choices": (.147, .542, .187, .625),
        }[name]
        alternate = None
        with Image.open(path) as image:
            if image.size != size:
                raise RuntimeError("Just Cause 2 prompt client size differs from its receipt")
            panel = name in ("menu", "choices", "benchmark")
            wide = name in ("word", "publisher") and just_cause_wide_title(image)
            if (panel or name.startswith("benchmark-")) and just_cause_wide_panel(image, name.split("-")[0]):
                # The UI widens from the left safe-area margin, not the client center.
                left, right = (3 / 32 + (x - 3 / 32) * 4 / 3 for x in (left, right))
            stretched_score = name in ("score-stretched", "score-settings")
            if stretched_score:
                # The result page stretches about the center, unlike the menu.
                left, right = (.5 + (x - .5) * 4 / 3 for x in (left, right))
            if wide:
                if name == "publisher":
                    left = right - (right - left) * 4 / 3
                    # The second logo repeats the same two words above LONDON STUDIOS.
                    other = (round(width * .215), round(height * .81), round(width * .358), round(height * .841))
                    alternate = image.crop(other).convert("L"), other
                else:
                    left, right = .452, .527
            box = (round(width * left), round(height * top), round(width * right), round(height * bottom))
            crop = image.crop(box)
            if name in ("title-top", "title-bottom"):
                # Isolate the red JUST and the white CAUSE with its red numeral.
                r, g, b = crop.convert("RGB").split()
                ink = ImageChops.subtract(r, ImageChops.lighter(g, b)).point(lambda v: 255 if v > 75 else 0)
                if name == "title-bottom":
                    white = ImageChops.darker(r, ImageChops.darker(g, b)).point(lambda v: 255 if v > 170 else 0)
                    ink = ImageChops.lighter(ink, white)
                # Smooth the scratches in the oversized red lettering before
                # recognition. Keep the smaller numeral at native resolution.
                if name == "title-top":
                    ink = ink.resize(tuple(round(v * .75) for v in ink.size))
                crop = ImageOps.expand(ink, round(height / (192 if name == "title-top" else 144)))
            # The blue selection bar obscures its own text in the luminance image.
            crop = crop.getchannel("R") if panel else crop.convert("L")
            if wide or stretched_score:
                crop = crop.resize((round(crop.width * .75), crop.height))
            if name == "word":
                # A moving beam crosses the pulsing prompt. Remove the local background
                # before stretching contrast so the beam does not wash out the letters.
                background = crop.filter(ImageFilter.GaussianBlur(max(1, crop.width / 48)))
                crop = ImageOps.autocontrast(ImageChops.subtract(crop, background, offset=128), cutoff=3)
                # The dark outline can touch the crop edges and hide a bright START
                # from OCR. Keep only the bright strokes and give them a clean margin.
                strokes = crop.point(lambda value: 255 if value > 160 else 0)
                ink = strokes.getbbox()
                if ink and ink[2] - ink[0] >= .7 * crop.width and ink[3] - ink[1] >= .5 * crop.height:
                    margin = round(crop.height / 4)
                    alternate = ImageOps.expand(strokes, margin), box
            elif name == "ticker":
                # The white text scrolls over a moving darkened scene. Suppress
                # background strokes without joining words from separate frames.
                crop = crop.point(lambda value: 255 if value > 170 else 0)
            elif name == "choices":
                # The red dialog background varies with the title animation.
                # Normalize the two labels together, excluding the arrow and footer.
                crop = ImageOps.autocontrast(crop)
            elif name in ("benchmark-select", "benchmark-back"):
                # A thin panel edge sometimes joins the white label as a dash.
                # Keep the same word box and re-read only its bright strokes.
                alternate = crop.point(lambda value: 255 if value > 166 else 0), box
            with prompt.open("xb") as output:
                crop.save(output, "PNG")
        word = self.read_client_ocr(prompt)
        if (name == "choices" and not word["fallback"] and word["language"].casefold() == "en-us"
                and len(word["lines"]) == 1 and len(word["lines"][0]["words"]) == 1):
            # The animated selection stripe can hide one label from OCR even
            # though it remains legible in the original image. Isolate only
            # the omitted row on this same frame, not a new observation.
            observed = word["lines"][0]["words"][0]
            label = observed["text"].casefold()
            if label in ("yes", "no") and word["text"].strip().casefold() == word["lines"][0]["text"].casefold() == label:
                index = int(label == "no")
                w, h = crop.size
                if (0 <= observed["x"] < observed["x"] + observed["width"] <= w
                        and index * h / 2 <= observed["y"] < observed["y"] + observed["height"] <= (index + 1) * h / 2):
                    missing = 1 - index
                    # Exclude the horizontal separators at the text row edges.
                    top, bottom = round(h * (missing / 2 + .04)), round(h * ((missing + 1) / 2 - .04))
                    row = ImageOps.autocontrast(crop.crop((0, top, w, bottom)))
                    margin = round(h * .07)
                    isolated = work / (path.stem + "-choices-row.png")
                    with isolated.open("xb") as output:
                        ImageOps.expand(row, margin).save(output, "PNG")
                    retry = self.read_client_ocr(isolated)
                    expected = ("yes", "no")[missing]
                    self.event("jc2_choice_row", source=path.name, observed=label, expected=expected,
                               text=retry["text"][:64])
                    if (not retry["fallback"] and retry["language"].casefold() == "en-us"
                            and retry["text"].strip().casefold() == expected and len(retry["lines"]) == 1
                            and retry["lines"][0]["text"].casefold() == expected
                            and len(retry["lines"][0]["words"]) == 1):
                        recovered = dict(retry["lines"][0]["words"][0])
                        recovered["x"] -= margin
                        recovered["y"] += top - margin
                        if (recovered["text"].casefold() == expected
                                and 0 <= recovered["x"] < recovered["x"] + recovered["width"] <= w
                                and top <= recovered["y"] < recovered["y"] + recovered["height"] <= bottom):
                            rows = [word["lines"][0]]
                            rows.insert(missing, dict(text=recovered["text"], words=[recovered]))
                            word = dict(word, text=" ".join(item["text"] for item in rows), lines=rows)
        # A moving beam can touch the prompt boundary. Never strip punctuation
        # to authorize input: require a fresh, complete reading of the strokes.
        prompt_edge = name == "word" and re.fullmatch(r"start[,.)]", word["text"].casefold())
        if alternate and prompt_edge:
            strokes = crop.point(lambda value: 255 if value > 175 else 0)
            alternate = ImageOps.expand(strokes, margin), box
        if (alternate and not word["fallback"] and word["language"].casefold() == "en-us"
                and ((name == "publisher" and word["text"].strip().casefold() != "square enix")
                     or (name == "word" and (not word["text"].strip() or prompt_edge))
                     or (name in ("benchmark-select", "benchmark-back")
                         and re.fullmatch(name.removeprefix("benchmark-") + r"[-–—]+", word["text"].casefold())))):
            crop, box = alternate
            backup = work / (path.stem + "-" + name + "-alternate.png")
            with backup.open("xb") as output:
                crop.save(output, "PNG")
            retry = self.read_client_ocr(backup)
            self.event("jc2_title_alternate", source=path.name, anchor=name, bounds=box)
            if name == "word":
                # An isolated label or a partial overlay must not become a prompt.
                words = retry["lines"][0]["words"] if len(retry["lines"]) == 1 else []
                w, h = crop.width - 2 * margin, crop.height - 2 * margin
                if (len(words) != 1 or not .7 * w <= words[0]["width"] <= w + 2
                        or not .5 * h <= words[0]["height"] <= h + 2
                        or abs(words[0]["x"] + words[0]["width"] / 2 - crop.width / 2) > .1 * w
                        or abs(words[0]["y"] + words[0]["height"] / 2 - crop.height / 2) > .18 * h):
                    return word, box
            word = retry
        if name == "choices":
            self.event("jc2_choice_words", source=path.name, bounds=box, text=word["text"][:64],
                       language=word["language"], fallback=word["fallback"])
        if name.startswith("benchmark"):
            self.event("jc2_benchmark_region", source=path.name, anchor=name, bounds=box,
                       text=word["text"][:192], language=word["language"], fallback=word["fallback"])
        return word, box

    def just_cause_title_word(self, path, size, *, publisher=False):
        name, expected = ("publisher", "square enix") if publisher else ("word", "start")
        word, box = self.just_cause_region(path, size, name)
        self.event("jc2_title_" + name, source=path.name, bounds=box, text=word["text"][:48],
                   language=word["language"], fallback=word["fallback"])
        return (not word["fallback"] and word["language"].casefold() == "en-us"
                and word["text"].strip().casefold() == expected and len(word["lines"]) == 1
                and [w["text"].casefold() for w in word["lines"][0]["words"]] == expected.split())

    def just_cause_title_logo(self, path, size):
        """Read the complete game name on this title frame when the scrolling numeral is blurred."""
        for region, expected in (("title-top", "just"), ("title-bottom", "cause2")):
            logo, box = self.just_cause_region(path, size, region)
            width, height = box[2] - box[0], box[3] - box[1]
            margin = round(size[1] / (192 if region == "title-top" else 144))
            if region == "title-top":
                width, height = round(width * .75), round(height * .75)
            words = logo["lines"][0]["words"] if len(logo["lines"]) == 1 else []
            self.event("jc2_title_logo", source=path.name, anchor=region, bounds=box,
                       text=logo["text"][:48], language=logo["language"], fallback=logo["fallback"])
            if (logo["fallback"] or logo["language"].casefold() != "en-us" or len(words) != 1
                    or logo["text"].casefold() != expected or logo["lines"][0]["text"].casefold() != expected
                    or words[0]["text"].casefold() != expected
                    or not margin <= words[0]["x"] < words[0]["x"] + words[0]["width"] <= width + margin
                    or not margin <= words[0]["y"] < words[0]["y"] + words[0]["height"] <= height + margin
                    or words[0]["width"] < .85 * width or words[0]["height"] < .70 * height):
                return False
        return True

    def just_cause_ticker(self, path, size):
        ticker, box = self.just_cause_region(path, size, "ticker")
        expected = "welcome to just cause 2, check here for updates!"
        words = ticker["lines"][0]["words"] if len(ticker["lines"]) == 1 else []
        width, height = box[2] - box[0], box[3] - box[1]
        verified = (not ticker["fallback"] and ticker["language"].casefold() == "en-us"
                    and ticker["text"].casefold() == expected and len(ticker["lines"]) == 1
                    and ticker["lines"][0]["text"].casefold() == expected
                    and [w["text"].casefold() for w in words] == expected.split()
                    and .26 * width < words[-1]["x"] + words[-1]["width"] - words[0]["x"] < .45 * width
                    and all(0 <= w["x"] < w["x"] + w["width"] <= width
                            and 0 <= w["y"] < w["y"] + w["height"] <= height
                            and .32 * height < w["height"] < .75 * height
                            and .35 * height < w["y"] + w["height"] / 2 < .65 * height for w in words)
                    and all(0 <= b["x"] - a["x"] - a["width"] < .016 * width for a, b in zip(words, words[1:])))
        self.event("jc2_title_ticker", source=path.name, bounds=box, text=ticker["text"][:128],
                   verified=verified, language=ticker["language"], fallback=ticker["fallback"])
        return verified

    def just_cause_prompt_phase(self, capture, size, attempt):
        """Time the next full-client observation. A small crop never authorizes input."""
        from PIL import Image, ImageChops, ImageFilter
        width, height = size
        # Both aspect ratios share this inner part of START. The moving light
        # beam changes its mean luminance even when the text is transparent.
        x, y = round(width * .469), round(height * .63)
        roi = x, y, round(width * .513) - x, round(height * .66) - y
        # A bright first sample can be the fading edge. The following 4K
        # capture starts roughly 0.2 s later. Observe a dim-to-bright crossing
        # before requesting it, independently of the preceding OCR duration.
        started = due = time.monotonic()
        previous = None
        intervals = (.23, .26, .21, .28, .29, .27)
        if attempt:
            intervals = intervals[::-1]
        for index, interval in enumerate((0, *intervals)):
            due += interval
            delay = due - time.monotonic()
            if delay > 0:
                time.sleep(delay)
            sampled = time.monotonic()
            if sampled - started >= 1.8:
                break
            if sampled - due > .12:
                continue
            path, current, fresh = capture(f"phase-{attempt}-{index}", roi)
            with Image.open(path) as image:
                if current != size or image.size != roi[2:]:
                    raise RuntimeError("Just Cause 2 prompt region changed during observation")
                word = image.convert("L")
            background = word.filter(ImageFilter.GaussianBlur(max(1, word.height / 14)))
            detail = ImageChops.subtract(word, background, offset=128)
            strokes = sum(detail.histogram()[148:]) / (word.width * word.height)
            fresh()
            rising = (previous is not None and previous[1] < .13 <= strokes
                      and sampled - previous[0] <= .4 and time.monotonic() - sampled <= .32)
            self.event("jc2_title_phase", sample=path.name, bright_fraction=strokes,
                       elapsed=sampled - started, rising=rising)
            if rising:
                return True
            previous = sampled, strokes
        return False

    def just_cause_exit(self, *, after_close=False, hold=None):
        """Use one observed title, menu and confirmation at most. Never navigate by key count."""
        with ExitStack() as scope:
            try:
                return self.just_cause_menu(scope, after_close=after_close)
            finally:
                # Only the final, verified A includes a released button and a
                # neutral sample. Avoid unplugging that device during teardown.
                if hold is not None and self.status.get("jc2_exit_button_readback") is True:
                    hold.enter_context(scope.pop_all())

    def just_cause_exit_wait(self, sample):
        """Start the single opt-in wait only after a verified Yes and controller readback."""
        child, owner = self.steam_game_child, self.window
        if child.poll() is not None:
            return
        if (self.cfg["game"] != "just-cause-2" or self.status.get("jc2_exit_button_readback") is not True
                or "jc2_exit_deadline" in self.status or owner.get("termination_authorized") is not True
                or owner != json.loads((self.out / "owned-process.json").read_text(encoding="utf-8"))
                or child.pid != owner["pid"] or not desktop._same_handle(int(child._handle), owner)
                or not runner.capture_complete(self.out, child.pid)
                or not runner.capture_script_complete(self.out, child.pid)):
            raise RuntimeError("Long JC2 exit wait requires the captured direct game handle and a confirmed Yes")
        confirmed = self.status["jc2_exit_readback_monotonic"]
        runner.dump(self.out / "jc2-exit-wait.json", dict(identity=owner, sample=sample, selected="yes",
                    button_readback=True, confirmed_monotonic=confirmed, seconds=runner.JC2_EXIT_SECONDS))
        self.status["jc2_exit_deadline"] = confirmed + runner.JC2_EXIT_SECONDS

    def just_cause_menu(self, scope, *, after_close, benchmark=False):
        window, child = self.window, self.steam_game_child
        pad = None
        watching_result = False

        def client():
            if (self.automation_input_blocked or self.cfg["game"] != "just-cause-2"
                    or (benchmark and (after_close or self.cfg.get("steam_scene") != "benchmark"))
                    or (benchmark and not watching_result
                        and ("capture_hold" in self.status or (self.out / "capture-ready.json").exists()))
                    or ((not benchmark or watching_result) and self.status.get("capture_hold") != "completed_by_signal")
                    or child.pid != window["pid"] or child.poll() is not None
                    or not desktop._same_handle(int(child._handle), window)
                    or Path(window["path"]) != Path(self.cfg["executable"])):
                raise RuntimeError("Just Cause 2 capture or process identity changed")
            if self.carrier is not None:
                self.carrier.require_current()
            desktop.require_foreground(window, "Just Cause 2 menu")
            return desktop.client_screen_rect(window)

        def capture(label, roi=None):
            bounds = client()
            size = (bounds[2] - bounds[0], bounds[3] - bounds[1])
            prefix = "jc2-benchmark-" if benchmark else "jc2-"
            path = self.out / runner.output_lifecycle.CAPTURE_REVIEW / (prefix + label + ".png")
            started = time.monotonic()
            region = roi or (0, 0, *size)
            receipt = self.observe_region(path.stem, roi=region)
            if (client() != bounds or (receipt["width"], receipt["height"]) != region[2:]
                    or (roi and (receipt["x"], receipt["y"], receipt["client_width"], receipt["client_height"])
                        != (*region[:2], *size))
                    or runner.sha(path) != receipt["sha256"]
                    or json.loads(path.with_suffix(".json").read_text(encoding="utf-8")) != receipt):
                raise RuntimeError("Just Cause 2 client or DDA evidence changed before OCR")
            def fresh():
                if (client() != bounds or runner.sha(path) != receipt["sha256"] or time.monotonic() - started > 3):
                    raise RuntimeError("Just Cause 2 exit target is no longer current")

            return path, size, fresh

        def observe(label):
            path, size, fresh = capture(label)
            return path, size, self.read_client_ocr(path), fresh

        def press(button, fresh, *, final=False):
            nonlocal pad
            fresh()
            if pad is None:
                directory = self.out
                if after_close or benchmark:
                    directory = self.out / ("jc2-benchmark-pad" if benchmark else "jc2-after-close-pad")
                    directory.mkdir()
                pad = virtual_controller.BoundController(window, just_cause_controller(self.cfg), directory)
                scope.callback(pad.close)
                pad.attach()
                try:
                    fresh()
                except RuntimeError as error:
                    raise RuntimeError("Just Cause 2 target changed during controller attachment") from error
            try:
                pad.press(button)
            except (OSError, RuntimeError) as error:
                # The window may disappear before the final button release readback.
                if not final:
                    raise
                self.event("jc2_confirm_readback_failed", error=str(error))
                return False
            return True

        allowed = {"confirm"} if after_close else {"start", "start_button", "menu"}
        if not benchmark:
            if self.cfg.get("jc2_benchmark"):
                # Do not re-enter a title screen or replay a benchmark during teardown.
                allowed -= {"start", "start_button"}
            allowed.add("confirm")
        labels = ("after-close",) if after_close else ("screen", "next", "confirm")
        for label in labels:
            replay = (not benchmark and label == "screen" and self.cfg.get("jc2_benchmark")
                      and self.status.get("functionality") == "engine_benchmark_results_observed"
                      and self.status.get("jc2_benchmark_start") == "button_readback"
                      and self.status.get("jc2_result_escape") == "sent")
            if replay:
                # ESC can replay the intro. Do not dismiss it or depend on its
                # variable artwork. Only a new, verified title permits START.
                client()
                delay = max(0, self.jc2_result_escape_at + JC2_TITLE_OBSERVATION - time.monotonic())
                self.event("jc2_benchmark_return_wait", wait=delay)
                if desktop.wait_exit(window, delay):
                    return True
                label = "return-title"
            path, size, screen, fresh = observe(label)
            for attempt in range(3):
                action, point = just_cause_exit_target(screen, size, path=path)
                if action or ("start_button" not in allowed and not replay):
                    break
                if replay and not just_cause_idle_title(path, size, screen):
                    break
                def publisher():
                    return self.just_cause_title_word(path, size, publisher=True)

                title = just_cause_title(screen, publisher)
                idle = not title and (replay or (benchmark and just_cause_idle_title(path, size, screen)))
                if idle and "welcome to just cause 2" not in " ".join(screen["text"].casefold().split()):
                    # During startup and after the results page, the ticker can
                    # be off-screen or blurred by upscaling. The complete static
                    # title is independent evidence on this same verified frame.
                    def game_name():
                        return self.just_cause_ticker(path, size) or self.just_cause_title_logo(path, size)

                    title = just_cause_title(screen, publisher, game_name)
                if title and self.just_cause_title_word(path, size):
                    if replay:
                        allowed.add("start_button")
                    action = "start_button"
                    break
                if attempt == 2:
                    break
                # The ticker can still be entering the frame or entirely off
                # screen. Only the complete title above can authorize START.
                if not title and not idle:
                    break
                # Full-client conversion and OCR can take a whole pulse. A
                # low-contrast client still gets one independent full retry.
                bright = self.just_cause_prompt_phase(capture, size, attempt)
                if title and attempt and not bright:
                    break
                self.event("jc2_title_recheck" if title else "jc2_startup_recheck",
                           sample=label, bright=bright, text=screen["text"][:512])
                label = "startup-recheck" if not title and not attempt else (
                    "title-recheck-2" if label == "title-recheck" else "title-recheck")
                path, size, screen, fresh = observe(label)
            self.event("jc2_benchmark_observed" if benchmark else "jc2_exit_observed",
                       sample=label, language=screen["language"], fallback=screen["fallback"],
                       text=screen["text"][:512], action=action, expected=sorted(allowed))
            if action not in allowed:
                return False
            if action == "start_button":
                press("START", fresh)
                allowed = {"menu"}
            elif action == "start":
                fresh()
                desktop.key(window, "ENTER", seconds=.12, activate=False)
                allowed = {"menu"}
            elif action == "menu":
                target = "benchmark" if benchmark else "exit to windows"
                destination = JC2_MAIN_ROWS.index(target)
                expected = None
                for step in range(len(JC2_MAIN_ROWS)):
                    if step and just_cause_exit_target(screen, size, path=path)[0] != "menu":
                        self.event("jc2_main_rejected", sample=path.name, expected=expected, target=target,
                                   reason="full_screen_not_menu", language=screen["language"],
                                   fallback=screen["fallback"], text=screen["text"][:512])
                        return False
                    menu, box = self.just_cause_region(path, size, "menu")
                    selected = just_cause_main_selection(path, size, menu, box)
                    reason = None
                    if selected is None:
                        reason = "menu_rows_or_highlight_unverified"
                    elif expected is not None and selected != expected:
                        reason = "unexpected_selection"
                    self.event("jc2_main_selection", sample=path.name, selected=selected, expected=expected,
                               target=target, reason=reason, text=menu["text"][:384], bounds=box,
                               full_text=screen["text"][:512])
                    if reason:
                        return False
                    if selected == destination:
                        press("A", fresh)
                        break
                    direction = 1 if selected < destination else -1
                    press("DOWN" if direction > 0 else "UP", fresh)
                    expected = selected + direction
                    path, size, screen, fresh = observe(f"main-{step + 1}")
                else:
                    return False
                if benchmark:
                    if desktop.wait_exit(window, 1):
                        return False
                    path, size, screen, fresh = observe("options")
                    full = just_cause_benchmark_options(screen)
                    selected = None
                    if self.cfg.get("jc2_benchmark") or not full:
                        selected = just_cause_benchmark_selection(path, size, screen, self.just_cause_region)
                    verified = selected is not None or (full and not self.cfg.get("jc2_benchmark"))
                    self.event("jc2_benchmark_options", sample=path.name, text=screen["text"][:512],
                               full=full, verified=verified)
                    if not verified or not self.cfg.get("jc2_benchmark"):
                        return verified
                    target = self.cfg["jc2_benchmark"]["scene"]
                    self.event("jc2_benchmark_selection", sample=path.name, selected=selected, target=target)
                    if (target != JC2_BENCHMARK_ROWS[0] or selected != target
                            or "jc2_benchmark_start" in self.status):
                        return False
                    self.status["jc2_benchmark_start"] = "pending"
                    press("A", fresh)
                    self.status["jc2_benchmark_start"] = "button_readback"
                    self.event("jc2_benchmark_start", sample=path.name, target=target)
                    started = self.just_cause_benchmark_probe(observe)
                    self.capture_hold()
                    watching_result = True
                    self.just_cause_benchmark_result(observe, started)
                    return True
                action = "exit"
                allowed = {"confirm"}
            elif action == "confirm":
                selected = just_cause_selection(path, screen, size, self.just_cause_region)
                self.event("jc2_exit_selection", sample=label, selected=selected)
                if selected == "no":
                    press("UP", fresh)
                    label += "-up"
                    path, size, screen, fresh = observe(label)
                    selected = just_cause_selection(path, screen, size, self.just_cause_region)
                    self.event("jc2_exit_selection", sample=label, selected=selected, text=screen["text"][:512])
                if selected != "yes":
                    return False
                confirmed = press("A", fresh, final=True)
                if confirmed:
                    self.status["jc2_exit_button_readback"] = True
                    self.status["jc2_exit_readback_monotonic"] = time.monotonic()
                    self.event("jc2_exit_requested", sample=label, action=action, selected=selected)
                    if self.cfg.get("jc2_long_exit"):
                        self.just_cause_exit_wait(label)
                if not desktop.wait_exit(window, 1) and child.poll() is None:
                    diagnostic = pending = None
                    try:
                        result, size, diagnostic, current = observe(label + "-result")
                        # Full-frame OCR often drops the highlighted choice. This
                        # observation cannot authorize any further input.
                        if confirmed and just_cause_exit_target(diagnostic, size)[0] == "confirm":
                            choice = just_cause_selection(result, diagnostic, size, self.just_cause_region)
                            current()
                            pending = choice
                    except (OSError, RuntimeError, ValueError, subprocess.SubprocessError) as error:
                        if not confirmed:
                            raise
                        # A hidden window during teardown invalidates only the optional image.
                        self.event("jc2_exit_diagnostic_unavailable", sample=label + "-result", error=str(error))
                    if diagnostic is not None:
                        self.event("jc2_exit_pending", sample=label + "-result", text=diagnostic["text"][:512],
                                   selected=pending, selection_verified=pending in ("yes", "no"))
                return True
            self.event("jc2_benchmark_requested" if benchmark else "jc2_exit_requested",
                       sample=label, action=action, point=point)
            if desktop.wait_exit(window, 1):
                return not benchmark
        return False

    def just_cause_benchmark_probe(self, observe):
        """Observe the transition without sending input or opening capture on an unknown scene."""
        started = time.monotonic()
        previous = None
        self.status["functionality"] = "jc2_benchmark_transition_unverified"
        for offset in (3, 8, 11, 15, 23, 30):
            due = started + offset
            if time.monotonic() > due + 2:
                continue
            if desktop.wait_exit(self.window, max(0, due - time.monotonic())):
                raise RuntimeError("Just Cause 2 exited during the benchmark transition")
            elapsed = time.monotonic() - started
            path, size, screen, fresh = observe(f"scene-{offset}s")
            fresh()
            text = " ".join(screen["text"].casefold().split())
            stage = "unverified"
            hud = just_cause_benchmark_hud(screen, size)
            if not hud:
                counters = just_cause_separate_counters(screen, size)
                if counters:
                    local, box = self.just_cause_region(path, size, "hud")
                    fresh()
                    if just_cause_benchmark_hud(local, size, box) == counters:
                        hud = counters
                    self.event("jc2_benchmark_entry_region", sample=path.name, bounds=box,
                               text=local["text"][:128], language=local["language"], fallback=local["fallback"],
                               full_counters=counters, matched=hud is not None)
            if hud and hud["seconds"] <= elapsed + 1:
                stage = "hud"
                if previous is not None:
                    delta = hud["seconds"] - previous["seconds"]
                    if delta > .5 and abs(delta - (elapsed - previous["elapsed"])) < 1.5:
                        stage = "running"
            elif not screen["fallback"] and screen["language"].casefold() == "en-us":
                if just_cause_benchmark_options(screen):
                    stage = "options"
                elif re.search(r"\b(?:attention|main menu|new game|load game|exit to windows)\b", text):
                    stage = "other_menu"
                elif "benchmark complete" in text and "average framerate" in text:
                    stage = "result_without_verified_capture"
                elif re.search(r"\bloading\b", text):
                    stage = "loading"
            self.event("jc2_benchmark_probe", sample=path.name, elapsed=elapsed, hud=hud,
                       stage=stage, text=screen["text"][:512], language=screen["language"],
                       fallback=screen["fallback"])
            if stage == "running":
                self.status.update(functionality="jc2_benchmark_running", jc2_benchmark_hud=[
                    previous, dict(sample=path.name, elapsed=elapsed, **hud)])
                return started
            previous = dict(sample=path.name, elapsed=elapsed, **hud) if stage == "hud" else None
            if stage in ("other_menu", "result_without_verified_capture") or (stage == "options" and offset >= 8):
                break
        raise RuntimeError("Just Cause 2 benchmark scene not verified before capture")

    def just_cause_benchmark_result(self, observe, started):
        """Read the game after capture. A disappearing HUD is not a result or permission to press a button."""
        if self.automation_input_blocked or self.status.get("capture_hold") != "completed_by_signal":
            raise RuntimeError("Just Cause 2 benchmark collector did not complete")
        self.status["functionality"] = "jc2_benchmark_captured_result_unverified"
        # The active clock starts after loading, and continues during capture.
        # Never renew the overall deadline with a later sample.
        samples = self.status["jc2_benchmark_hud"]
        loading = max(0, samples[0]["elapsed"] - samples[0]["seconds"])
        deadline = started + min(JC2_BENCHMARK_LIMIT, loading + JC2_SCENE_SECONDS)
        previous, previous_at = samples[-1]["seconds"], samples[-1]["elapsed"]
        unknown = False
        index = 0
        while True:
            remaining = deadline - time.monotonic()
            if index and remaining <= 0:
                break
            delay = 0 if not index else min(3 if unknown else 12, remaining)
            if desktop.wait_exit(self.window, delay):
                raise RuntimeError("Just Cause 2 exited without an observed result")
            sampled = time.monotonic() - started
            path, size, screen, fresh = observe(f"result-{index}")
            index += 1
            fresh()
            hud = just_cause_benchmark_hud(screen, size)
            result = None
            text = " ".join(screen["text"].casefold().split())
            if (not hud and not screen["fallback"] and screen["language"].casefold() == "en-us"
                    and sum(item in text for item in ("benchmark", "average framerate", "screen resolution")) >= 2
                    and not re.search(r"\b(?:attention|main menu|load game|new game|save|yes|no|cancel)\b|\?", text)):
                stretched = just_cause_stretched_score(screen, size)
                panel, box = self.just_cause_region(path, size, "score-stretched" if stretched else "score")
                fresh()
                settings = None
                if stretched:
                    # The column OCR can omit the resolution in a stretched panel.
                    settings = self.just_cause_region(path, size, "score-settings")
                    fresh()
                    self.event("jc2_benchmark_display", sample=path.name, bounds=settings[1],
                               text=settings[0]["text"][:128], language=settings[0]["language"],
                               fallback=settings[0]["fallback"])
                result = just_cause_benchmark_score(panel, size, box, self.cfg.get("display_request", {}),
                                                    previous, sampled - previous_at, settings=settings)
                self.event("jc2_benchmark_panel", sample=path.name, bounds=box, text=panel["text"][:768],
                           result=result, language=panel["language"], fallback=panel["fallback"])
            score = result["game_average_fps"] if result else None
            if not hud and not score and not screen["fallback"] and screen["language"].casefold() == "en-us":
                # World signage can join a counter or hide a line in whole-frame
                # OCR. This same-frame crop can only keep the passive wait alive.
                local, box = self.just_cause_region(path, size, "hud")
                fresh()
                hud = just_cause_benchmark_hud(local, size, box)
                self.event("jc2_benchmark_hud_region", sample=path.name, bounds=box,
                           text=local["text"][:128], language=local["language"], fallback=local["fallback"], hud=hud)
            delta = hud["seconds"] - previous if hud else None
            advancing = delta is not None and .5 < delta <= sampled - previous_at + 1.5
            stage = "result" if score else "running" if advancing else "unverified"
            self.event("jc2_benchmark_result", stage=stage, elapsed=time.monotonic() - started,
                       sampled=sampled, engine_delta=delta, deadline=deadline - started,
                       sample=path.name, hud=hud, game_fps=score, text=screen["text"][:768],
                       language=screen["language"], fallback=screen["fallback"])
            if score:
                fresh()
                runner.dump(self.out / "jc2-result.json", dict(identity=self.window, scene=self.cfg["jc2_benchmark"]["scene"],
                            active=samples, last_game_seconds=previous, image=path.name, image_sha256=runner.sha(path),
                            receipt_sha256=runner.sha(path.with_suffix(".json")), panel_bounds=box,
                            display_request=self.cfg.get("display_request", {}), **result))
                self.status.update(functionality="engine_benchmark_results_observed", benchmark_game_fps=score,
                                   jc2_launch_resolution_matched=result["launch_resolution_matched"])
                if (result["escape_prompt"] and self.status.get("jc2_benchmark_start") == "button_readback"
                        and "jc2_result_escape" not in self.status):
                    # Only the verified score panel requests ESC. The next page
                    # is observed afresh by the existing protected shutdown path.
                    fresh()
                    self.status["jc2_result_escape"] = "pending"
                    desktop.key(self.window, "ESC", seconds=.12, activate=False)
                    self.jc2_result_escape_at = time.monotonic()
                    self.status["jc2_result_escape"] = "sent"
                    self.event("jc2_benchmark_escape", sample=path.name)
                    desktop.wait_exit(self.window, 3)
                return
            if advancing:
                previous, previous_at, unknown = hud["seconds"], sampled, False
            elif unknown or just_cause_benchmark_options(screen):
                break
            else:
                unknown = True
        raise RuntimeError("Just Cause 2 benchmark result not verified after capture")

    def batman_hud_ocr(self, path, size, *, allow_activity=False, frame=None):
        """Re-read the same DDA frame with the wide gap between FPS columns removed."""
        import guard
        from PIL import Image, ImageOps

        width, height = size
        if width * 9 != height * 16:
            return None
        with Image.open(path) as image:
            if image.size != size:
                raise RuntimeError("Batman HUD client size differs from its receipt")

            def region(box):
                pixels = image.crop(tuple(round(value * width / 3840) for value in box)).convert("L")
                return pixels.resize((box[2] - box[0], box[3] - box[1]), Image.Resampling.LANCZOS)

            title = region((490, 32, 1365, 118))
            panel = region((515, 128, 1340, 326))
        # Do not shorten a long negative startup value into plausible FPS.
        if (panel.crop((230, 0, 704, 198)).getextrema()[1] >= 160
                or panel.crop((815, 0, 825, 198)).getextrema()[1] >= 160):
            return None
        packed = Image.new("L", (title.width, 284))
        packed.paste(title.point(lambda v: 255 if v >= 150 else 0), (0, 0))
        packed.paste(panel.crop((0, 0, 230, 198)), (25, 86))
        packed.paste(panel.crop((704, 0, 825, 198)), (255, 86))
        packed = ImageOps.expand(packed, 16)
        work = guard._plain_path(self.out / runner.output_lifecycle.CAPTURE_WORK / "batman")
        work.mkdir(parents=True, exist_ok=True)

        def read(image, suffix):
            prompt = work / (path.stem + suffix + ".png")
            with prompt.open("xb") as output:
                image.save(output, "PNG")
            region = self.read_client_ocr(prompt)
            self.event("batman_hud_region", sample=path.name, region=prompt.name, language=region["language"],
                       fallback=region["fallback"], text=region["text"][:256])
            return region

        if allow_activity:
            caption = batman_active_caption(title, panel, read)
            if caption:
                return caption
        first = read(packed, "-hud")
        hud = batman_hud_text(first, packed)
        if hud or first["language"] != "en-US" or first["fallback"]:
            return hud
        complete = batman_completed_rows(first, packed, read, frame, scale=3840 / width) if frame else None
        if complete and batman_benchmark_screen(complete)[1]:
            return complete
        # Windows OCR sometimes drops one isolated integer in column mode.
        # Lift the black point once, preserving the bright strokes' grayscale.
        # Require a complete second reading, checked against the original pixels.
        if not re.fullmatch(r"benchmark (?:active|complete - press esc) minimum maximum average"
                            r"(?: [1-9][0-9]{0,3}){2}", " ".join(first["text"].casefold().split())):
            return batman_hud_column(first, packed, read, frame=frame, scale=3840 / width) or complete
        second = read(packed.point(lambda v: max(0, round((v - 128) * 255 / 127))), "-hud-contrast")
        hud = batman_hud_text(second, packed)
        if not hud:
            return batman_hud_column(first, packed, read, second) or complete
        # Keep the heading and both existing values in their original rows.
        # No text or digit from the first pass is spliced into the result.
        before = [w for line in first["lines"] for w in line["words"]]
        after = [w for line in second["lines"] for w in line["words"]]
        if first["text"].split() != [w["text"] for w in before]:
            return complete
        for word in before:
            match = next((w for w in after if w["text"].casefold() == word["text"].casefold()
                          and abs(w["x"] - word["x"]) <= 10 and abs(w["y"] - word["y"]) <= 12), None)
            if match is None:
                return complete
            after.remove(match)
        if len(after) == 1 and after[0]["text"].isdigit():
            return hud
        return complete

    def batman_title_region(self, screen, path, size):
        """Resolve a displaced CITY word against the entire title and prompt in this DDA frame."""
        import guard
        from PIL import Image

        if screen.get("language") != "en-US" or screen.get("fallback") is not False or size[0] * 9 != size[1] * 16:
            return False
        words = [word for line in screen.get("lines", []) for word in line["words"]]
        if (len(words) != 5 or [w["text"] for w in words] != screen["text"].split()
                or screen["text"].casefold().split() == ["arkham", "city", "click", "to", "start"]):
            return False
        scale = size[0] / 3840
        logo = sorted((w for w in words if w["y"] < 1000 * scale), key=lambda w: w["x"])
        prompt = [w for w in words if w["y"] >= 1000 * scale]
        if (len(logo) != 2 or logo[0]["text"].casefold() != "arkham"
                or not re.fullmatch(r"city[^\w\s]?", logo[1]["text"].casefold())
                or [w["text"].casefold() for w in prompt] != ["click", "to", "start"]):
            return False
        # Bright diagonal scenery beside the Y may attach punctuation and
        # move the second wordmark to the end of Windows OCR's reading order.
        with Image.open(path) as image:
            if image.size != size:
                raise RuntimeError("Batman title image differs from its verified client")
            panel = image.crop(tuple(round(v * scale) for v in (820, 640, 2010, 1770))).convert("L")
            panel = panel.resize((1190, 1130), Image.Resampling.LANCZOS)
        work = guard._plain_path(self.out / runner.output_lifecycle.CAPTURE_WORK / "batman")
        work.mkdir(parents=True, exist_ok=True)
        exact = ["arkham", "city", "click", "to", "start"]
        for threshold, suffix in ((210, "-title.png"), (222, "-title-contrast.png")):
            crop = work / (path.stem + suffix)
            with crop.open("xb") as output:
                panel.point(lambda v: 255 if v >= threshold else 0).save(output, "PNG")
            result = self.read_client_ocr(crop)
            local = [w for line in result["lines"] for w in line["words"]]
            tokens = [w["text"].casefold() for w in local]
            if (result["language"] != "en-US" or result["fallback"] is not False
                    or result["text"].casefold().split() != tokens or len(tokens) != 5):
                return False
            for i, (full, word) in enumerate(zip(logo + prompt, local)):
                top, bottom = (120, 275) if i < 2 else (1000, 1100)
                if (not top <= word["y"] < word["y"] + word["height"] <= bottom
                        or not 0 <= word["x"] < word["x"] + word["width"] <= 1190
                        or abs(full["x"] / scale - 820 - word["x"]) > 12
                        or abs(full["y"] / scale - 640 - word["y"]) > 12):
                    return False
            if tokens == exact:
                screen["title_region_threshold"] = threshold
                return True
            # Only an aligned CITY with one attached mark warrants suppressing
            # more of the scenery. Neither reading may omit the start prompt.
            if tokens[0] != exact[0] or tokens[2:] != exact[2:] or not re.fullmatch(r"city[^\w\s]", tokens[1]):
                return False
        return False

    def batman_confirm_buttons(self, screen, path, size):
        """Read the selector separately from both button labels on the same exit dialog."""
        import guard
        from PIL import Image

        if screen.get("language") != "en-US" or screen.get("fallback") is not False:
            return None
        words = [w for line in screen.get("lines", []) for w in line["words"]]
        tokens = [w["text"].casefold() for w in words]
        width, height = size
        question = "are you sure you wish to exit to desktop?".split()
        if (width * 9 != height * 16 or tokens != screen["text"].casefold().split()
                or tokens[:3] != ["confirm", *question[:2]] or tokens[4:10] != question[3:]
                or tokens[-5:] != "click to start select enter".split()
                or tokens[10:-5] not in (["yes"], ["no"], ["yes", "no"])):
            return None
        reread = tokens[1:10] != question
        if reread and tokens[3].isalpha():
            return None  # A competing word is not a broken glyph.
        scale = width / 3840
        if not all(top <= w["y"] / scale < (w["y"] + w["height"]) / scale <= bottom
                   and left <= w["x"] / scale < (w["x"] + w["width"]) / scale <= right
                   for group, left, top, right, bottom in (
                       (words[:1], 1090, 600, 1580, 720), (words[1:10], 1090, 735, 2100, 830),
                       (words[-5:-2], 1240, 1650, 1590, 1730), (words[-2:], 700, 1910, 1010, 1990))
                   for w in group):
            return None
        with Image.open(path) as image:
            if image.size != size:
                raise RuntimeError("Batman exit image differs from its verified client")
            panel = image.crop(tuple(round(v * scale) for v in (1100, 1060, 1330, 1240))).convert("L")
            panel = panel.resize((230, 180), Image.Resampling.LANCZOS)
            if reread:
                sentence = image.crop(tuple(round(v * scale) for v in (1090, 735, 2100, 830))).convert("L")
                sentence = sentence.resize((1515, 142), Image.Resampling.LANCZOS)
        selected = batman_exit_selector(panel)
        if not selected:
            return None
        # The arrow can merge with the selected word in the full image.
        # Require the other word independently and re-read both without the arrow.
        if ("no" if selected == "yes" else "yes") not in tokens[10:-5]:
            return None
        top = 0 if selected == "yes" else 90
        panel.paste(0, (0, top, 54, top + 90))
        work = guard._plain_path(self.out / runner.output_lifecycle.CAPTURE_WORK / "batman")
        work.mkdir(parents=True, exist_ok=True)
        if reread:
            # A dark stroke can merge into the background in the full frame.
            # Require the entire sentence from the original pixels, never a guessed character.
            region = work / (path.stem + "-question.png")
            with region.open("xb") as output:
                sentence.save(output, "PNG")
            result = self.read_client_ocr(region)
            local = [w for line in result["lines"] for w in line["words"]]
            if (result["language"] != "en-US" or result["fallback"] is not False
                    or result["text"].casefold().split() != question
                    or [w["text"].casefold() for w in local] != question):
                return None
            for full, word in zip(words[1:10], local):
                if (not 0 <= word["x"] < word["x"] + word["width"] <= sentence.width
                        or not 0 <= word["y"] < word["y"] + word["height"] <= sentence.height
                        or not all(abs(full[k] / scale - origin - word[k] * ratio) <= 8
                                   for k, origin, ratio in (("x", 1090, 1010 / sentence.width),
                                                            ("y", 735, 95 / sentence.height),
                                                            ("width", 0, 1010 / sentence.width),
                                                            ("height", 0, 95 / sentence.height)))):
                    return None
        prompt = work / (path.stem + "-buttons.png")
        with prompt.open("xb") as output:
            panel.save(output, "PNG")
        crop = self.read_client_ocr(prompt)
        buttons = [w for line in crop["lines"] for w in line["words"]]
        if (crop["language"] != "en-US" or crop["fallback"] or crop["text"].casefold().split() != ["yes", "no"]
                or [w["text"].casefold() for w in buttons] != ["yes", "no"]):
            return None
        for label, word, top, minimum in (("yes", buttons[0], 0, 70), ("no", buttons[1], 90, 48)):
            left, right = (56, 75) if selected == label else (28, 47)
            if not (left <= word["x"] <= right and word["x"] + word["width"] <= 170
                    and word["width"] >= minimum and word["height"] >= 28
                    and top + 12 <= word["y"] < word["y"] + word["height"] <= top + 83):
                return None
            if label in tokens[10:-5]:
                target = words[tokens.index(label)]
                if not all(abs(target[k] / scale - word[k] - origin) <= 8
                           for k, origin in (("x", 1100), ("y", 1060), ("width", 0), ("height", 0))):
                    return None
        if reread:
            screen["exit_question_region"] = result["text"]
        return selected

    def batman_startup_output(self, bounds):
        """Wait only for initial visibility of the original Carrier, before any DDA request."""
        import carrier_guard
        import hdr_region

        child, source = self.steam_game_child, dict(self.window)
        output = dict(self.carrier.identity)
        if output["source_pid"] != source["pid"] or output["source_hwnd"] != source["hwnd"]:
            raise RuntimeError("Batman source does not own the bound Carrier")
        hwnd = hdr_region._output_window(output)
        expected = dict(output_pid=output["pid"], output_created=output["created"], output_hwnd=hwnd,
                        generation=output["generation"])
        start = time.monotonic()
        visible_since = None
        hidden = resets = 0
        while True:
            self.carrier.require_current()
            if (self.automation_input_blocked or child.pid != source["pid"] or child.poll() is not None
                    or not desktop._same_handle(int(child._handle), source) or self.window != source
                    or not self.verified_batman_window() or desktop.client_screen_rect(source) != bounds
                    or self.carrier.identity != output or hdr_region._output_window(output) != hwnd
                    or carrier_guard.source_marker(self.carrier.policy, source) != (output["pid"], output["generation"])):
                raise RuntimeError("Batman startup source or bound output changed")
            desktop.require_foreground(source, "Batman startup output")
            if desktop.u.IsIconic(source["hwnd"]) or desktop.u.IsIconic(hwnd):
                raise RuntimeError("Batman startup window minimized")
            now = time.monotonic()
            if now - start >= 6:
                raise TimeoutError("Batman startup output did not become stably visible")
            if desktop.u.IsWindowVisible(hwnd):
                if desktop.client_screen_rect(dict(output, hwnd=hwnd)) != bounds:
                    raise RuntimeError("Batman startup output client differs from the source")
                if visible_since is None:
                    visible_since = now
                # During cold startup a visible frame can briefly precede
                # an in-place rebuild. Never retry a failed capture itself.
                if not hidden or now - visible_since >= .25:
                    self.event("batman_output_ready", **expected, elapsed_ms=round((now-start)*1000),
                               hidden_samples=hidden, interrupted_visibility=resets)
                    return expected
            else:
                if not hidden:
                    self.event("batman_output_hidden", **expected)
                hidden += 1
                resets += int(visible_since is not None)
                visible_since = None
            time.sleep(.05)

    def batman_screen(self, label):
        """Keep the exact client's evidence without moving the mouse or acting on a launcher."""
        original = getattr(self, "_batman_pending", None)
        settled = None
        if not self.verified_batman_window():
            if label == "first":
                settled = self.batman_startup_resize(original)
            if settled is None:
                raise RuntimeError("Batman client identity or geometry changed before observation")
        if label not in ("exit-choice", "exit-choice-retry"):
            self.activate()
        child, window = self.steam_game_child, self.window
        if child.pid != window["pid"] or not desktop._same_handle(int(child._handle), window):
            raise RuntimeError("Batman benchmark lost its original game handle")
        if self.carrier is not None:
            self.carrier.require_current()
        desktop.require_foreground(window, "Batman observation")
        bounds = desktop.client_screen_rect(window)
        if settled is not None and bounds != settled:
            raise RuntimeError("Batman startup geometry changed during activation")
        directory = self.out / runner.output_lifecycle.CAPTURE_REVIEW
        directory.mkdir(exist_ok=True)
        path = directory / ("batman-" + label + ".png")
        size = (bounds[2] - bounds[0], bounds[3] - bounds[1])
        if self.cfg.get("hdr_region"):
            expected = self.batman_startup_output(bounds) if label == "first" and self.carrier is not None else None
            receipt = self.observe_region(path.stem, roi=(0, 0, *size))
            if (bounds != desktop.client_screen_rect(window) or not self.verified_batman_window()
                    or (expected and any(receipt[key] != value for key, value in expected.items()))
                    or (receipt["width"], receipt["height"]) != size or runner.sha(path) != receipt["sha256"]
                    or json.loads(path.with_suffix(".json").read_text(encoding="utf-8")) != receipt):
                raise RuntimeError("Batman DDA observation or client changed before OCR")
        else:
            with desktop.ImageGrab.grab(window=window["hwnd"]) as image:
                desktop.require_foreground(window, "Batman observation")
                if bounds != desktop.client_screen_rect(window) or image.size != size:
                    raise RuntimeError("Batman client size changed during observation")
                image.save(path)
        screen = self.read_client_ocr(path)
        desktop.require_foreground(window, "Batman observation")
        self.event("batman_ocr", sample=label, language=screen["language"], fallback=screen["fallback"],
                   text=screen["text"][:384])
        if (self.cfg.get("hdr_region") and label.startswith("probe-") and self.cfg["steam_scene"] == "benchmark"
                and screen["language"] == "en-US" and not screen["fallback"] and screen["text"]
                and not re.search(r"[-−–]\s*\d|\b(?:exit|quit|yes|no|save|cancel)\b", screen["text"], re.I)):
            state, rows = batman_benchmark_screen(screen["text"])
            if not rows and not batman_running_hud(screen["text"]):
                allow_activity = (self.carrier is not None and self.cfg["batman"]["complete"]
                                  and self.cfg.get("capture_hold_seconds") and state != "complete"
                                  and batman_activity_candidate(label, screen["text"]))
                hud = self.batman_hud_ocr(path, size, allow_activity=allow_activity, frame=screen)
                desktop.require_foreground(window, "Batman HUD observation")
                if (runner.sha(path) != receipt["sha256"] or bounds != desktop.client_screen_rect(window)
                        or not self.verified_batman_window() or not desktop._same_handle(int(child._handle), window)):
                    raise RuntimeError("Batman DDA image or client changed during HUD OCR")
                if self.carrier is not None:
                    self.carrier.require_current()
                if hud and state in ("unverified", batman_benchmark_screen(hud)[0]):
                    screen["benchmark_hud"] = hud
                    if allow_activity and hud.casefold().split() == BATMAN_ACTIVE_CAPTION:
                        screen["benchmark_activity"] = True
                if "benchmark_glyphs" in screen:
                    self.event("batman_hud_glyphs", sample=label, sha256=receipt["sha256"], **screen["benchmark_glyphs"])
                self.event("batman_hud_ocr", sample=label, accepted="benchmark_hud" in screen, text=hud,
                           activity_only=bool(screen.get("benchmark_activity")))
        if self.cfg.get("hdr_region") and label in ("close", "title-escape", "system-close", "exit-choice", "exit-choice-retry"):
            selected = self.batman_confirm_buttons(screen, path, size)
            title = not selected and label == "close" and self.batman_title_region(screen, path, size)
            if selected or title:
                stage = "button" if selected else "title"
                desktop.require_foreground(window, "Batman exit observation")
                if (runner.sha(path) != receipt["sha256"] or bounds != desktop.client_screen_rect(window)
                        or json.loads(path.with_suffix(".json").read_text(encoding="utf-8")) != receipt
                        or not self.verified_batman_window() or not desktop._same_handle(int(child._handle), window)
                        or any(receipt[k] != window[k] for k in ("pid", "created", "hwnd"))):
                    raise RuntimeError(f"Batman DDA exit image or client changed during {stage} OCR")
                if self.carrier is not None:
                    import hdr_region
                    self.carrier.require_current()
                    if (receipt["generation"] != self.carrier.identity["generation"]
                            or any(receipt["output_" + k] != self.carrier.identity[k] for k in ("pid", "created"))
                            or receipt["output_hwnd"] != hdr_region._output_window(self.carrier.identity)):
                        raise RuntimeError(f"Batman Carrier changed during {stage} OCR")
            if selected:
                screen["exit_selection"] = selected
                screen["exit_receipt"] = receipt
                screen["exit_bounds"] = bounds
                self.event("batman_exit_buttons_verified", sample=label, selected=selected, sha256=receipt["sha256"],
                           question_region=screen.get("exit_question_region"))
            elif title:
                screen["verified_title"] = True
                self.event("batman_title_verified", sample=label, sha256=receipt["sha256"],
                           threshold=screen["title_region_threshold"])
        return screen, path

    def batman_close_prompt(self, returned):
        """Handle only a verified desktop exit question or the benchmark's own title screen."""
        window = self.window

        def require_input(started, dialog):
            if self.carrier is not None:
                self.carrier.require_current()
            if (self.automation_input_blocked or self.steam_game_child.poll() is not None
                    or (self.cfg.get("capture_hold_seconds") and self.status.get("capture_hold") != "completed_by_signal")
                    or not self.verified_batman_window() or time.monotonic() - started > 3):
                raise RuntimeError("Batman close observation or renderer is no longer current")
            if dialog and (self.steam_game_child.pid != window["pid"]
                           or not desktop._same_handle(int(self.steam_game_child._handle), window)
                           or desktop.client_screen_rect(window) != dialog["exit_bounds"]):
                raise RuntimeError("Batman exit process or client changed before input")
            desktop.require_foreground(window, "Batman close input")

        for sample in ("close", "title-escape", "system-close"):
            if self.automation_input_blocked or (self.cfg.get("capture_hold_seconds")
                    and self.status.get("capture_hold") != "completed_by_signal"):
                return
            desktop.require_foreground(window, "Batman close observation")
            started = time.monotonic()
            screen, path = self.batman_screen(sample)
            if screen.get("exit_selection") in ("yes", "no") and returned and self.cfg.get("hdr_region"):
                require_input(started, screen)
                if screen["exit_selection"] == "no":
                    desktop.key(window, "UP", seconds=.12, activate=False)
                    self.event("batman_exit_up_requested", sample=sample)
                    if desktop.wait_exit(window, .35) or not desktop.window_alive(window):
                        return
                # Do not confirm a default choice, a stale frame or a replaced output.
                desktop.require_foreground(window, "Batman exit selection")
                started = time.monotonic()
                final_sample = "exit-choice"
                fresh, _ = self.batman_screen(final_sample)
                # A transient distorted frame can lose only "sure" in OCR
                # while the already verified exit dialog remains visible.
                # Observe once more, without changing the selection or
                # accepting the incomplete question as a confirmation.
                if (fresh.get("exit_selection") is None and fresh.get("language") == "en-US"
                        and fresh.get("fallback") is False
                        and " ".join(fresh["text"].casefold().split()) ==
                        "confirm are you you wish to exit to desktop? yes no click to start select enter"):
                    self.event("batman_exit_selection_retry", sample=final_sample, reason="missing_question_word")
                    desktop.require_foreground(window, "Batman exit selection retry")
                    started = time.monotonic()
                    final_sample = "exit-choice-retry"
                    fresh, _ = self.batman_screen(final_sample)
                if fresh.get("exit_selection") != "yes":
                    self.event("batman_exit_selection_unverified", selected=fresh.get("exit_selection"))
                    return
                before, after = screen["exit_receipt"], fresh["exit_receipt"]
                if (any(before[key] != after[key] for key in ("pid", "created", "hwnd", "output_pid",
                        "output_created", "output_hwnd", "generation", "frequency", "client_width", "client_height"))
                        or before["acquired_qpc"] >= after["desktop_qpc"]
                        or screen["exit_bounds"] != fresh["exit_bounds"]):
                    raise RuntimeError("Batman exit display identity, geometry or timing changed")
                require_input(started, fresh)
                desktop.key(window, "ENTER", seconds=.12, activate=False)
                self.event("batman_exit_requested", sample=final_sample, selected="yes", sha256=after["sha256"])
                return
            # Widely spaced letters in the logo can become separate words.
            # Require the entire prompt and at least the ARKHAM wordmark.
            logo, separator, suffix = " ".join(screen["text"].casefold().split()).partition(" click to start")
            title = bool(separator and not suffix and logo.replace(" ", "") in {
                "arkham", "arkhamcity", "batmanarkham", "batmanarkhamcity"})
            if sample == "close" and screen.get("verified_title"):
                title = True
            if not (title and returned and self.cfg.get("hdr_region") and sample != "system-close"):
                return
            require_input(started, None)
            if sample == "close":
                # One Back request on the title screen. Never enter a profile
                # or act on a save slot if the engine changes pages.
                desktop.key(window, "ESC", seconds=.12, activate=False)
                self.event("batman_title_escape_requested")
            else:
                # Direct the system-menu close command only to this HWND.
                # A global Alt+F4 chord could reach another application.
                if not desktop.u.PostMessageW(window["hwnd"], 0x0112, 0xF060, 0):
                    raise ctypes.WinError(ctypes.get_last_error())
                self.event("batman_system_close_requested", hwnd=window["hwnd"])
            if desktop.wait_exit(window, 2) or not desktop.window_alive(window):
                return
            self.batman_sample_path(path, None)

    def batman_sample_path(self, path, role):
        if not self.cfg.get("hdr_region"):
            return path.replace(path.with_name("batman-" + role + ".png")) if role else path
        if path.name == "batman-first.png":
            return path
        if role:
            target = path.with_name("batman-" + role + ".png")
        else:
            # Only this run's transient DDA pairs enter capture-work. The
            # controller releases them after process exit and verified restore.
            import guard
            work = guard._plain_path(self.out / runner.output_lifecycle.CAPTURE_WORK / "batman")
            work.mkdir(parents=True, exist_ok=True)
            target = work / path.name
        if target.exists() or target.with_suffix(".json").exists():
            raise FileExistsError("Batman observation destination already used")
        path.with_suffix(".json").rename(target.with_suffix(".json"))
        return path.rename(target)

    def batman_scene(self):
        plan = self.cfg["batman"]
        benchmark = self.cfg["steam_scene"] == "benchmark"
        deadline = self.launch_started + (145 if plan["complete"] else 75 if benchmark else 40)
        # A startup splash can precede the actual benchmark by several seconds.
        time.sleep(max(0, self.launch_started + 8 - time.monotonic()))
        active = captured = unreadable = steady_diagnostic = False
        diagnostic = None
        label = "first"
        # Full-client DDA reads involve a 4K transfer and OCR. Do not sample
        # while capture_hold runs or try to catch up on missed observations.
        # On the first fly-through the HUD can report INT_MIN before two
        # scene loads, with no source Presents for over a second. Keep the
        # complete DDA comparison in the same later scene on both renderers.
        steady = bool(benchmark and plan["complete"] and self.cfg.get("capture_hold_seconds")
                      and self.cfg.get("hdr_region") and self.carrier is not None)
        comparison_start = 62 if steady else 55
        schedule = iter((15, 25, 37, comparison_start, 75, 95, 115, 135, 143))
        while time.monotonic() < deadline:
            sampled = time.monotonic() - self.launch_started
            screen, path = self.batman_screen(label)
            actual = batman_api(self.cfg, self.window, self.carrier)
            runner.dump(self.out / "batman-api.json", actual)
            if actual["observed_api"] and actual["observed_api"] != plan["api"]:
                raise RuntimeError("Batman renderer disagrees with the requested API")
            hud_text = screen.get("benchmark_hud", screen["text"])
            state, rows = batman_benchmark_screen(hud_text)
            if (steady and not active and state == "active"
                    and (sampled < comparison_start or unreadable or not batman_activity_candidate(label, screen["text"])
                         or not (batman_running_hud(hud_text) or screen.get("benchmark_activity")))):
                state = "warming"
            role = None
            if state == "active" and not active:
                role = "active"
                if diagnostic:
                    self.batman_sample_path(diagnostic, None)
            elif state == "complete":
                if rows:
                    role = "result"
                else:
                    role = "unreadable-result-retry" if unreadable else "unreadable-result"
                unreadable |= not rows
            elif (steady and not active and not steady_diagnostic and sampled >= comparison_start
                  and (state == "warming" or (state == "unverified" and batman_activity_candidate(label, hud_text)
                       and re.search(r"\bminimum\s+maximum\s+average\b", hud_text, re.I)))
                  and not re.search(r"[-−–]\s*\d", hud_text)):
                # Keep the first missed comparison HUD, not an earlier warmup
                # or a blank loading frame. Release both pairs on success.
                if diagnostic:
                    self.batman_sample_path(diagnostic, None)
                role = "steady-hud-diagnostic"
                steady_diagnostic = True
            elif (label == "probe-37s" and not active) or (label == "probe-115s" and not unreadable):
                role = "hud-diagnostic" if label == "probe-37s" else "end-diagnostic"
            path = self.batman_sample_path(path, role)
            if role in ("hud-diagnostic", "steady-hud-diagnostic"):
                diagnostic = path
            self.event("batman_observation", scene=state, observed_api=actual["observed_api"], sample=path.name)
            if not benchmark:
                self.capture_hold()
                self.status["functionality"] = "game_entry_only_or_caller_capture"
                return
            if state == "active" and not active:
                active = True
                self.capture_hold()
                captured = True
                if not plan["complete"]:
                    self.status["functionality"] = "benchmark_active_observed"
                    return
            if state == "complete":
                score_status = "verified" if rows else "unreadable"
                runner.dump(self.out / "batman-result.json", dict(identity=self.window, active_observed=active,
                            completion_observed=True, capture_completed=captured if self.cfg.get("capture_hold_seconds") else None,
                            score_status=score_status, score_method=screen.get("benchmark_score_method"),
                            units="game_reported_fps", runs=rows, image=path.name, image_sha256=runner.sha(path),
                            renderer=actual))
                self.status.update(benchmark_completion="observed", benchmark_score_status=score_status,
                                   benchmark_game_fps=rows if rows else None,
                                   functionality=("engine_benchmark_results_observed" if rows
                                                  else "engine_benchmark_completion_observed"))
                if self.cfg.get("capture_hold_seconds") and not captured:
                    raise RuntimeError("Benchmark ended before the requested capture")
                if self.cfg.get("hdr_region"):
                    self.batman_completed_at = time.monotonic()
                if rows:
                    return
                # One immediate read of the same result page is sufficient.
                # Keep the capture and completion independently of score OCR;
                # the completion prompt still authorizes the normal ESC route.
                if label != "probe-result-retry":
                    label = "probe-result-retry"
                    time.sleep(.25)
                    continue
                raise RuntimeError("Batman completed but its FPS values could not be verified")
            if unreadable:
                raise RuntimeError("Batman completed but its FPS values could not be verified")
            if self.cfg.get("hdr_region"):
                elapsed = time.monotonic() - self.launch_started
                offset = next((value for value in schedule if value > elapsed), None)
                if offset is None or self.launch_started + offset >= deadline:
                    break
                label = f"probe-{offset}s"
                time.sleep(offset - elapsed)
            else:
                label = "latest"
                time.sleep(2 if not active else 4)
        if unreadable:
            raise RuntimeError("Batman completed but its FPS values could not be verified")
        raise TimeoutError("Batman benchmark HUD or final results not confirmed")

    def stage_tomb_benchmark(self):
        # Early probes only showed the loading screen. Do not spend the
        # caller's collection budget before the fixed observation boundary.
        child = self.steam_game_child
        if child.pid != self.window["pid"]:
            raise RuntimeError("Benchmark did not retain its original launch handle")
        now = time.monotonic()
        if self.cfg.get("complete_benchmark"):
            self.tomb_deadline = now + self.cfg["complete_benchmark"]["timeout_seconds"]
        delay = max(0, self.launch_started + TOMB_PROBE_SECONDS - now)
        self.event("benchmark_probe_wait", seconds=delay, loop=bool(self.cfg.get("benchmark_loop")))
        try:
            code = child.wait(timeout=delay)
        except subprocess.TimeoutExpired:
            if self.carrier is not None:
                self.carrier.require_current()
            self.observe_tomb_benchmark()
            return
        if self.cfg.get("benchmark_loop"):
            raise RuntimeError(f"Tomb Raider exited before loop capture (code {code})")
        if self.cfg.get("capture_hold_seconds"):
            raise RuntimeError(f"Tomb Raider ended before requested capture (code {code})")

    def observe_carrier_region(self, label, *, roi=None, bounds=None):
        """Resample only a transient output-order failure, never replay any input."""
        import hdr_region

        if self.carrier is None or self.status.get("capture_hold") != "completed_by_signal":
            return self.observe_region(label, roi=roi)
        child, window = self.steam_game_child, self.window
        self.carrier.require_current()
        output = dict(self.carrier.identity)
        if bounds is None:
            bounds = desktop.client_screen_rect(window)
        output_hwnd = hdr_region._output_window(output)
        delays = (0, .12, .28, .45)
        for attempt, delay in enumerate(delays, start=1):
            if delay:
                time.sleep(delay)
            if (self.automation_input_blocked or self.status.get("capture_hold") != "completed_by_signal"
                    or child.pid != window["pid"] or child.poll() is not None
                    or not desktop._same_handle(int(child._handle), window)
                    or self.carrier.identity != output or desktop.client_screen_rect(window) != bounds
                    or (attempt > 1 and hdr_region._output_window(output) != output_hwnd)):
                raise RuntimeError("Protected display changed before DDA observation")
            desktop.require_foreground(window, "Carrier region observation")
            try:
                receipt = self.observe_region(label, roi=roi)
            except RuntimeError as error:
                # Native DDA rejects these before publishing any pixels. Never
                # retry obscuration, focus loss or a change of identity.
                order_error = str(error) == "output z-order changed"
                overlap = re.match(r"capture region obscured owner=(source|carrier|other)\b", str(error))
                if (attempt == 1 and order_error) or overlap:
                    self.event("carrier_region_rejected", label=label,
                               cause="output_order" if order_error else "occluded",
                               owner=overlap[1] if overlap else None,
                               observed_order=carrier_output_order(window["hwnd"], output_hwnd))
                if not order_error or attempt == len(delays):
                    raise
                continue
            if receipt["output_hwnd"] != output_hwnd or desktop.client_screen_rect(window) != bounds:
                raise RuntimeError("Protected display changed during DDA observation")
            if attempt > 1:
                self.event("carrier_region_resampled", label=label, attempts=attempt)
            return receipt

    def observe_region(self, label, *, roi=None):
        import hdr_region
        child, window = self.steam_game_child, self.window
        if (not child or child.pid != window["pid"] or child.poll() is not None
                or not desktop._same_handle(int(child._handle), window)):
            raise RuntimeError("Region observation lost its original game handle")
        if self.carrier is not None:
            self.carrier.require_current()
        receipt = hdr_region.capture(self.out, window, self.cfg["hdr_region"], label=label, roi=roi,
                                     carrier=self.carrier.identity if self.carrier is not None else None)
        self.event("display_region_observed", label=label, width=receipt["width"], height=receipt["height"],
                   pid=receipt["output_pid"], hwnd=receipt["output_hwnd"], sha256=receipt["sha256"])
        return receipt

    def observe_tomb_benchmark(self):
        """One diagnostic of the original, foreground client only. Never grab the desktop."""
        child, window = self.steam_game_child, self.window

        def check_client():
            if (not window.get("hwnd") or child.pid != window["pid"] or child.poll() is not None
                    or not desktop._same_handle(int(child._handle), window)):
                raise RuntimeError("Benchmark launch handle no longer matches")
            desktop.require_foreground(window, "benchmark observation")
            if desktop.u.IsIconic(window["hwnd"]):
                raise RuntimeError("Benchmark window minimized")
            return desktop.client_screen_rect(window)

        if self.cfg.get("hdr_region"):
            rect = check_client()
            self.observe_region(f"tomb-benchmark-{TOMB_PROBE_SECONDS}s")
            if check_client() != rect:
                raise RuntimeError("Benchmark client changed during region capture")
            return
        try:
            rect = check_client()
            # Pillow's Win32 window mode reads the HWND client DC. Older builds
            # without that mode must skip the probe rather than read a screen region.
            with desktop.ImageGrab.grab(window=window["hwnd"]) as image:
                if check_client() != rect or image.size != (rect[2] - rect[0], rect[3] - rect[1]):
                    raise RuntimeError("Benchmark client bounds changed during observation")
                review = self.out / runner.output_lifecycle.CAPTURE_REVIEW
                review.mkdir(exist_ok=True)
                path = review / f"tomb-benchmark-{TOMB_PROBE_SECONDS}s.png"
                with path.open("xb") as output:
                    image.save(output, "PNG")
                self.event("benchmark_client_observed", pid=window["pid"], hwnd=window["hwnd"],
                           width=image.width, height=image.height, sha256=runner.sha(path))
        except (OSError, RuntimeError, TypeError, ValueError) as error:
            self.event("benchmark_client_unobserved", error=str(error))

    def wait_benchmark(self):
        plan = self.cfg["complete_benchmark"]
        child = self.steam_game_child
        if child.pid != self.window["pid"]:
            raise RuntimeError("Benchmark did not retain its original launch handle")
        self.event("benchmark_wait", kind_name=plan["kind"])
        timeout = plan["timeout_seconds"]
        if plan["kind"] == "tomb-raider" and hasattr(self, "tomb_deadline"):
            timeout = max(0, self.tomb_deadline - time.monotonic())
        code = child.wait(timeout=timeout)
        self.status["benchmark_exit_code"] = code
        if code or desktop.same_process(self.window):
            raise RuntimeError(f"Benchmark did not exit cleanly (code {code})")
        created, exited, _, _ = desktop._process_times(int(child._handle))
        if created != self.window["created"] or not exited:
            raise RuntimeError("Benchmark process lifetime did not match the held handle")
        self.verify_native_exit(exited)
        self.status["benchmark_game_fps"] = collect_benchmark(self.cfg, self.out, self.window, exited=exited)
        self.status["functionality"] = "engine_benchmark_finished_and_report_verified"

    def stray_save_scene(self):
        scene = self.cfg["steam_scene"]
        slot2 = scene == stray_scene.SLOT2_SCENE
        slot = 2 if slot2 else 1
        if runner.sha(Path(self.cfg["save_path"])) != self.cfg["save_sha256"]:
            raise RuntimeError(f"Stray Slot {slot} changed after preflight")
        load_references = stray_scene.load_slot2_references if slot2 else stray_scene.load_references
        references = load_references(self.cfg["reference_dir"])
        scratch = self.out / "latest.png"
        images = self.out
        if slot2:
            images = self.out / runner.output_lifecycle.CAPTURE_REVIEW
            images.mkdir(exist_ok=True)

        def observe():
            desktop.require_foreground(self.window, "Stray menu observation")
            desktop.capture(self.window, scratch, activate=False)
            return stray_scene.image(scratch)

        def confirm():
            desktop.key(self.window, "ENTER", seconds=.12, activate=False)

        def record(stage, frame, result):
            frame.save(images / ("navigation-" + stage + ".png"))
            self.event("stray_navigation", state=stage, scores=result)

        with ExitStack() as input_lifetime:
            controller = None
            if self.cfg["navigation_input"] == "controller":
                controller = self.prepared_controller
                if controller is None:
                    path = Path(self.cfg["controller_path"])
                    if runner.sha(path) != virtual_controller.VERIFIED_SHA256:
                        raise RuntimeError("Qualified controller helper changed after preflight")
                    controller = virtual_controller.BoundController(self.window, path, self.out)
                    input_lifetime.callback(controller.close)
                else:
                    controller.owner = self.window
                controller.attach()
            self.event("stray_navigation_input", backend=self.cfg["navigation_input"])
            if slot2:
                stray_scene.navigate_slot2(references, observe, controller.press, record, self.cfg["load_timeout"])
                self.status["save_load"] = "stray_inside_wall_slot_2_visual_match"
            else:
                action = (lambda: controller.press("A")) if controller else confirm
                stray_scene.navigate(references, observe, action, record, self.cfg["load_timeout"])
                input_lifetime.close()
                self.status["save_load"] = "stray_dead_city_slot_1_visual_match"

            runner.dump(self.out / "scene.json", dict(time=runner.stamp(), scene=scene,
                slot=slot, saved_file_sha256=self.cfg["save_sha256"], identity=self.window))
            self.verify_module()
            # Keep Slot 2's controller attached through capture, as in the
            # confirmed run. Detaching can pause Stray after the world check.
            self.capture_hold()

    def verify_native_exit(self, exited):
        if self.cfg.get("tomb_native") and not self.status.get("tomb_native_checked"):
            crashed = tomb_native_diagnostics(self.cfg, self.out, self.window, exited)
            self.status["tomb_native_checked"] = True
            if crashed:
                self.status["safe_exit"] = "game_reported_crash"
                raise RuntimeError("Tomb Raider reported a fatal startup error or generated a new crash dump")

    def direct_exit_code(self):
        """A signaled window is insufficient evidence of a successful child exit."""
        child = getattr(self, "steam_game_child", None)
        if not child or child.pid != self.window["pid"] or child.poll() is None:
            return None
        created, exited, _, _ = desktop._process_times(int(child._handle))
        if created != self.window["created"] or not exited or Path(self.window["path"]) != Path(self.cfg["executable"]):
            return None
        code = child.returncode
        self.status.update(game_exit_code=code, game_exit_code_hex=f"0x{code & 0xffffffff:08X}")
        if self.cfg.get("bridge_root"):
            receipt = dict(identity=self.window, exit_code=code, exited=exited)
            runner.dump(self.out / "steam-direct-exit.json", receipt)
            fallback = self.cfg.get("batman", {}).get("launcher")
            if fallback and close_batman_launcher(fallback, receipt, self.out):
                self.status["safe_exit"] = "batman_launcher_closed_without_game"
                raise RuntimeError("Batman redirected to the settings launcher instead of running the game")
        self.verify_native_exit(exited)
        return code

    def shutdown(self):
        try:
            self.shutdown_game()
            if self.carrier is not None and not self.automation_input_blocked:
                self.carrier.confirm_exit()
        finally:
            if self.carrier is not None:
                self.carrier.close()
            if self.prepared_controller is not None:
                self.prepared_controller.close()
            try:
                if (self.cfg.get("direct_steam_environment") and getattr(self, "window", None)
                        and "game_exit_code" not in self.status):
                    self.direct_exit_code()
            finally:
                child = getattr(self, "steam_game_child", None)
                if isinstance(child, CrysisProcess):
                    child.close()
                stub = getattr(self, "crysis_stub", None)
                if stub is not None:
                    code = stub.wait(timeout=5)
                    self.status["crysis_launcher_exit_code"] = code
                    self.status["crysis_launcher_handoff"] = "verified" if isinstance(child, CrysisProcess) else "unverified"

    def observe_portal_pause(self):
        """Return from the protected laser-intro test to the menu through verified game dialogs."""
        child, window = self.steam_game_child, self.window

        def client():
            if (self.automation_input_blocked or self.status.get("capture_hold") != "completed_by_signal"
                    or child.pid != window["pid"] or child.poll() is not None
                    or not desktop._same_handle(int(child._handle), window)
                    or Path(window["path"]) != Path(self.cfg["executable"])
                    or bool(self.cfg.get("carrier")) != (self.carrier is not None)):
                raise RuntimeError("Portal 2 capture or launch identity changed")
            if self.carrier is not None:
                self.carrier.require_current()
            desktop.require_foreground(window, "Portal 2 pause observation")
            return desktop.client_screen_rect(window)

        verify_portal_configs(self.cfg, self.out, for_pause=True)
        bounds = client()
        desktop.key(window, "ESC", seconds=.12, activate=False)
        self.event("portal_pause_requested", pid=window["pid"], hwnd=window["hwnd"], key="ESC")
        if desktop.wait_exit(window, 1):
            return
        left, top, right, bottom = bounds
        size = right - left, bottom - top

        def read(path):
            # Portal's Chinese retail menu needs the default zh-Hans reader.
            proc = subprocess.run([self.cfg["ocr_executable"], str(path)], cwd=self.out,
                                  capture_output=True, check=True, timeout=8)
            return json.loads(proc.stdout.decode("utf-8-sig"))

        def observe(label, main_layout=None):
            if client() != bounds:
                raise RuntimeError("Portal 2 client moved before pause observation")
            started = time.monotonic()
            receipt = self.observe_carrier_region(label, roi=(0, 0, *size), bounds=bounds)
            if not self.cfg.get("ocr_executable"):
                return None
            path = self.out / runner.output_lifecycle.CAPTURE_REVIEW / (label + ".png")
            if ((receipt["width"], receipt["height"]) != size or runner.sha(path) != receipt["sha256"]
                    or json.loads(path.with_suffix(".json").read_text(encoding="utf-8")) != receipt):
                raise RuntimeError("Portal 2 pause evidence changed before OCR")

            def fresh():
                if runner.sha(path) != receipt["sha256"] or client() != bounds or time.monotonic() - started > 3:
                    raise RuntimeError("Portal 2 pause evidence is no longer current")

            if label in ("portal-return", "portal-exit"):
                screen = read(path)
                if label == "portal-return":
                    target = portal_leave_target(path, screen, size, self.out, read)
                    self.event("portal_return_observed", verified=target is not None)
                else:
                    target = portal_exit_target(path, screen, size, self.out, read)
                    self.event("portal_exit_observed", verified=target is not None)
                if target:
                    verify_portal_leave_scope(self.cfg, self.out)
                    fresh()
                    desktop.park_cursor(window, activate=False, client_point=target)
            else:
                main = label in ("portal-main", "portal-main-hover")
                if label == "portal-main-hover":
                    target = portal_main_hover_target(path, size, self.out, read, main_layout)
                else:
                    target = portal_menu_target(path, read(path), size, self.out, read,
                                                main=main, main_layout=main_layout)
                self.event("portal_main_observed" if main else "portal_pause_observed",
                           label=label, selected=target[0] if target else None)
            fresh()
            return target

        def select_last(label, expected):
            main_layout = {} if label == "portal-main" else None
            initial = observe(label, main_layout)
            if not initial:
                return False
            _, point, step = initial
            desktop.park_cursor(window, activate=False, client_point=point)
            hovered = observe(label + "-hover", main_layout)
            if (not hovered or hovered[0] != expected or abs(hovered[2] - step) > step * .1
                    or any(abs(a - b) > step * .2 for a, b in zip(point, hovered[1]))):
                return False
            desktop.click(window, *point, activate=False)
            return True

        if not select_last("portal-pause", PORTAL_PAUSE_ROWS[-1]):
            return
        self.event("portal_return_requested", pid=window["pid"], hwnd=window["hwnd"])
        if desktop.wait_exit(window, 1):
            return
        leave = observe("portal-return")
        if not leave:
            return
        desktop.click(window, *leave, activate=False)
        self.event("portal_leave_requested", pid=window["pid"], hwnd=window["hwnd"])
        if desktop.wait_exit(window, 5) or not select_last("portal-main", PORTAL_MAIN_ROWS[-1]):
            return
        self.event("portal_exit_requested", pid=window["pid"], hwnd=window["hwnd"])
        if desktop.wait_exit(window, 1):
            return
        confirm = observe("portal-exit")
        if not confirm:
            return
        desktop.click(window, *confirm, activate=False)
        self.event("portal_exit_confirmation_requested", pid=window["pid"], hwnd=window["hwnd"])
        desktop.wait_exit(window, 5)

    def shutdown_game(self):
        if not self.window:
            self.status["safe_exit"] = "no_owned_window"
            return
        if self.status.get("safe_exit") == "game_reported_crash":
            return
        if self.cfg.get("complete_benchmark") and self.status.get("benchmark_exit_code") == 0:
            if self.steam_game_child.poll() != 0 or desktop.same_process(self.window):
                raise RuntimeError("Benchmark exit handle changed")
            self.status["safe_exit"] = "benchmark_self_exit_confirmed"
            self.event("steam_exit", method=self.status["safe_exit"])
            return
        if not desktop.same_process(self.window):
            if (self.cfg.get("jc2_benchmark") and self.status.get("jc2_result_escape") == "sent"
                    and self.steam_game_child.pid == self.window["pid"] and self.steam_game_child.poll() == 0):
                self.status["safe_exit"] = "normal_exit_confirmed"
                self.event("steam_exit", method=self.status["safe_exit"])
                return
            self.status["safe_exit"] = "unexpected_exit"
            raise RuntimeError("Owned game disappeared before an exit request")
        if self.automation_input_blocked:
            self.status["safe_exit"] = "protected_recovery_required_no_game_input"
            return
        window = self.window if self.window.get('hwnd') else None
        if window and self.cfg.get("batman") and not self.verified_batman_window():
            self.event("batman_close_skipped", reason="renderer_not_verified")
            window = None
        # PAL7 can still be freeing D3D12 resources after its window and
        # add-ons have shut down. Keep ownership and file locks until exit.
        grace = 45 if self.cfg.get("pal7_engine_log") else 15
        method = None
        if (window and self.cfg.get("game") == "just-cause-2" and self.cfg.get("hdr_region")
                and self.cfg.get("ocr_executable") and self.status.get("capture_hold") == "completed_by_signal"
                and self.steam_game_child.pid == window["pid"] and self.steam_game_child.poll() is None):
            close_sent = False
            hold = ExitStack()
            try:
                try:
                    if not self.just_cause_exit(hold=hold) and self.steam_game_child.poll() is None:
                        # A one-shot close can reveal an explicit confirmation.
                        desktop.close(window)
                        close_sent = True
                        if not desktop.wait_exit(window, 1):
                            self.just_cause_exit(after_close=True, hold=hold)
                except (OSError, RuntimeError, ValueError, subprocess.SubprocessError) as error:
                    self.event("jc2_exit_unverified", error=str(error))
                    if close_sent or self.status.get("jc2_exit_button_readback") is True:
                        window = None
                else:
                    if self.steam_game_child.poll() is None:
                        window = None
                        if self.status.get("jc2_exit_button_readback") is not True:
                            grace -= 1
                    else:
                        method = "normal_exit_confirmed" if self.steam_game_child.returncode == 0 else "game_exit_nonzero"
                if self.status.get("jc2_exit_button_readback") is True and not method:
                    # Count the post-A observation against the one existing wait.
                    if "jc2_exit_deadline" in self.status:
                        grace = max(0, self.status["jc2_exit_deadline"] - time.monotonic())
                    else:
                        elapsed = time.monotonic() - self.status["jc2_exit_readback_monotonic"]
                        grace = max(0, grace - max(1, elapsed))
                    self.event("jc2_exit_wait", remaining_seconds=grace, controller="retained_after_neutral")
                    method = desktop.close_owned_or_terminate(self.window, window=None, timeout=grace)
            finally:
                try:
                    hold.close()
                except (OSError, RuntimeError, ValueError, subprocess.SubprocessError) as error:
                    self.status["jc2_exit_controller"] = "cleanup_unverified"
                    self.event("jc2_exit_unverified", error=str(error))
                else:
                    if self.status.get("jc2_exit_button_readback") is True:
                        self.status["jc2_exit_controller"] = "removed"
                        self.event("jc2_exit_controller_removed", method=method)
        if (window and self.cfg.get("batman") and self.status.get("mod_load") not in (None, "not_tested")
                and self.steam_game_child.pid == window["pid"] and self.steam_game_child.poll() is None):
            completed = getattr(self, "batman_completed_at", None)
            returned = completed is not None and 0 <= time.monotonic() - completed <= 3
            if returned:
                # The game's explicit completion prompt says to press ESC.
                # Never infer a menu choice or blindly send Enter afterwards.
                if self.carrier is not None:
                    self.carrier.require_current()
                desktop.require_foreground(window, "Batman benchmark return")
                desktop.key(window, "ESC", seconds=.12, activate=False)
                self.event("batman_benchmark_return_requested")
                desktop.wait_exit(window, 4)
            if self.steam_game_child.poll() is None and self.verified_batman_window():
                desktop.close(window)
            if not desktop.wait_exit(window, 1) and desktop.window_alive(window):
                try:
                    self.batman_close_prompt(returned)
                except (OSError, RuntimeError, ValueError, subprocess.SubprocessError) as error:
                    self.event("batman_exit_prompt_unverified", error=str(error))
            if self.steam_game_child.poll() is not None:
                method = "normal_exit_confirmed" if self.steam_game_child.returncode == 0 else "game_exit_nonzero"
            else:
                method = desktop.close_owned_or_terminate(self.window, window=None, timeout=grace-1)
        if (window and self.cfg.get("game") in ("portal2", "portal2-vulkan")
                and self.cfg.get("portal_map") and self.cfg.get("portal_configs") and self.cfg.get("hdr_region")
                and self.status.get("after_capture_region") == "verified"
                and self.status.get("capture_hold") == "completed_by_signal"
                and self.status.get("mod_load") not in (None, "not_tested")
                and self.steam_game_child.pid == window["pid"] and self.steam_game_child.poll() is None):
            try:
                self.observe_portal_pause()
            except (OSError, RuntimeError, ValueError, subprocess.SubprocessError) as error:
                self.event("portal_pause_unverified", reason=str(error))
            if self.steam_game_child.poll() is not None:
                method = "normal_exit_confirmed" if self.steam_game_child.returncode == 0 else "game_exit_nonzero"
        if not method:
            method = desktop.close_owned_or_terminate(self.window, window=window, timeout=grace)
        if self.cfg.get("direct_steam_environment") and method == "normal_exit_confirmed":
            code = self.direct_exit_code()
            if code is None:
                method = "direct_exit_unverified"
            elif code:
                method = "game_exit_nonzero"
        self.status["safe_exit"] = method
        self.event("steam_exit", method=method)
        if method != "normal_exit_confirmed":
            raise RuntimeError("No normal game exit: " + method)
        if self.status.get("jc2_exit_controller") == "cleanup_unverified":
            raise RuntimeError("JC2 controller removal was not verified")


def input_profile(args):
    local = runner.ROOT / ".local/game-test"
    helper = args.controller_path or local / "xinput-readback.exe"
    controller_refs = args.reference_dir or local / "stray-reference-pad"
    keyboard_refs = args.reference_dir or local / "stray-reference"
    choose_pad = args.input_mode == "controller" or (
        args.input_mode == "auto" and (args.controller_path or (helper.is_file() and controller_refs.is_dir())))
    if not choose_pad:
        return dict(navigation_input="keyboard", reference_dir=str(keyboard_refs.resolve(strict=True)),
                    navigation_input_reason=("explicit_keyboard" if args.input_mode == "keyboard"
                                             else "verified_controller_inputs_not_configured"))
    helper = helper.resolve(strict=True)
    helper_sha = runner.sha(helper)
    if (helper.drive.upper() != "D:" or helper_sha not in
            (virtual_controller.VERIFIED_SHA256, virtual_controller.VERIFIED_PREPARE_SHA256)):
        raise ValueError("Use the qualified local D: XInput helper")
    return dict(navigation_input="controller", controller_path=str(helper),
                controller_prepare=helper_sha == virtual_controller.VERIFIED_PREPARE_SHA256,
                navigation_input_reason="qualified_local_helper_and_references_selected",
                reference_dir=str(controller_refs.resolve(strict=True)))


def configure_ffxv(cfg, args):
    if args.launch_arg:
        raise ValueError("The verified FF XV direct launch uses its installed EXE without extra arguments")
    cfg.update(direct_steam_environment=True, startup_timeout=54,
               run_timeout=170 + args.capture_seconds)
    if args.scene != "hammerhead-05":
        return
    if args.input_mode == "keyboard":
        raise ValueError("The verified FF XV Slot 05 route uses the qualified virtual controller")
    local = runner.ROOT / ".local/game-test"
    reference_dir = (args.reference_dir or local / "ffxv-reference").resolve(strict=True)
    helper = (args.controller_path or local / "xinput-readback.exe").resolve(strict=True)
    if helper.drive.upper() != "D:" or runner.sha(helper) != virtual_controller.VERIFIED_SHA256:
        raise ValueError("Use the qualified local D: XInput helper")
    ffxv_scene.load_references(reference_dir)
    docs = Path(os.environ["USERPROFILE"]) / "Documents/My Games/FINAL FANTASY XV/Steam"
    save, graphics = ffxv_scene.resolve_05(reference_dir, docs, runner.sha)
    cfg.update(reference_dir=str(reference_dir), controller_path=str(helper),
               navigation_input="controller", save_path=str(save), save_sha256=runner.sha(save),
               graphics_path=str(graphics), graphics_sha256=runner.sha(graphics))
    cfg["lock_files"].extend(str(path) for path in (save, graphics, helper))


def locate_install(args):
    with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Valve\Steam") as key:
        steam = Path(winreg.QueryValueEx(key, "SteamPath")[0]).resolve(strict=True)
    if not (steam / "steam.exe").is_file():
        raise FileNotFoundError("Registered Steam executable missing")
    return steam, *discover_install(steam, PROFILES[args.game])


def display_request(args):
    modes = [item for item in ("windowed", "fullscreen", "borderless") if getattr(args, item, False)]
    if len(modes) > 1:
        raise ValueError("Choose only one of -Windowed, -Fullscreen, -Borderless")
    mode = modes[0] if modes else None
    width, height = getattr(args, "width", 0), getattr(args, "height", 0)
    if (width or height) and not (320 <= width <= 16384 and 200 <= height <= 16384):
        raise ValueError("Specify both -Width (320..16384) and -Height (200..16384)")
    app = PROFILES[args.game]["app_id"]
    syntax = getattr(args, "jc2_size_syntax", None)
    if syntax is not None and (app != "8190" or syntax not in JC2_SIZE_SYNTAX
                               or getattr(args, "recover_bridge", False) or not mode or not width):
        raise ValueError("--jc2-size-syntax requires a new JC2 launch with a display mode, --width and --height")
    if mode == "borderless" and app not in ("620", "8190"):
        raise ValueError("Borderless launch is supported only for Portal 2 and Just Cause 2")
    if (width or mode == "fullscreen") and app not in ("620", "8190", "200260", "17300"):
        raise ValueError("Unsupported game for explicit launch resolution or fullscreen mode")
    if mode == "windowed" and app not in ("620", "8190", "200260", "17300") and not (
            app == "203160" and args.scene == "benchmark"):
        raise ValueError("Windowed launch requires a supported legacy game or the Tomb Raider benchmark")
    if app == "8190" and width and not mode:
        raise ValueError("Just Cause 2 resolution requires -Fullscreen, -Windowed or -Borderless")
    return mode, width, height


def display_arguments(cfg, profile, args):
    mode, width, height = display_request(args)
    if not mode and not width:
        return []
    app = profile["app_id"]
    if app in ("620", "200260", "17300") and mode in ("windowed", "borderless") and not width:
        width, height = 1280, 720
    cfg["display_request"] = dict(mode=mode, width=width, height=height)
    if app == "620":
        flags = ["-windowed", "-noborder"] if mode == "borderless" else (["-" + mode] if mode else [])
        return flags + (["-w", str(width), "-h", str(height)] if width else [])
    if app == "200260":
        return (["-" + mode] if mode else []) + ([f"-ResX={width}", f"-ResY={height}"] if width else [])
    if app == "8190":
        if (mode != "windowed" or width) and str(cfg["steam_build_id"]) != "251893":
            raise ValueError("Just Cause 2 display options require verified Steam build 251893")
        suffix = "fs" if mode == "fullscreen" else "w"
        flags = ["/windowed", "/borderless"] if mode == "borderless" else ["/" + mode]
        syntax = getattr(args, "jc2_size_syntax", None)
        if syntax is not None:
            cfg["jc2_size_syntax"] = syntax
            if syntax == "mixed":
                return flags + [f"/Width{suffix.upper()}={width}", f"/Height{suffix.upper()}={height}"]
            suffix = ""
        return flags + ([f"/width{suffix}={width}", f"/height{suffix}={height}"] if width else [])
    if app == "17300":
        flags = ["+r_fullscreen", "1" if mode == "fullscreen" else "0"] if mode else []
        return flags + (["+r_width", str(width), "+r_height", str(height)] if width else [])
    return []  # Tomb Raider uses a separate benchmark mode.


def validate_target(args):
    script = getattr(args, "capture_script", None)
    if (script and Path(script).resolve() == Path(__file__).with_name("carrier_capture.py").resolve()
            and args.capture_seconds < CARRIER_CAPTURE_MIN_HOLD):
        raise ValueError(f"carrier_capture.py requires at least {CARRIER_CAPTURE_MIN_HOLD} seconds "
                         f"of protected hold ({CARRIER_CAPTURE_MIN_REMAINING} seconds remaining plus startup time)")
    if getattr(args, "portal_no_msaa", False) and (
            args.game != "portal2" or getattr(args, "recover_bridge", False)):
        raise ValueError("--portal-no-msaa requires a new Portal 2 Direct3D launch")
    profile = PROFILES[args.game]
    if getattr(args, "crysis_compatibility", None) is not None:
        if (args.game not in CRYSIS_GAMES or getattr(args, "recover_bridge", False)
                or args.crysis_compatibility not in CRYSIS_COMPATIBILITY):
            raise ValueError("--crysis-compatibility requires a new Crysis launch")
        if os.environ.get("__COMPAT_LAYER"):
            raise ValueError("Cannot replace an existing __COMPAT_LAYER")
    if getattr(args, "jc2_long_exit", False) and (
            args.game != "just-cause-2" or getattr(args, "recover_bridge", False)
            or not (getattr(args, "hdr_region_dll", None) and args.capture_script and args.capture_seconds)):
        raise ValueError("--jc2-long-exit requires new JC2 gameplay with protected capture and --hdr-region-dll")
    if getattr(args, "test_affinity_mask", None) is not None and (
            args.game not in AFFINITY_GAMES or getattr(args, "recover_bridge", False)):
        raise ValueError("--test-affinity-mask is only for new JC2 or Crysis launches")
    if args.scene not in profile["scenes"]:
        raise ValueError("Unsupported scene for " + args.game)
    fsr2 = getattr(args, "bridge_curse_fsr2", False)
    if fsr2 and (args.scene != "continue" or not args.game.startswith("bridge-curse-")):
        raise ValueError("--bridge-curse-fsr2 requires the Bridge Curse continue scene")
    legacy = "legacy_args" in profile
    bridge_root = getattr(args, "bridge_root", None)
    if legacy and (not getattr(args, "carrier", False) or not bridge_root or args.launch_arg):
        raise ValueError("Legacy profiles require --carrier --bridge-root and fixed launch arguments")
    if bridge_root:
        from guard import _plain_path
        if (not legacy or not bridge_root.is_absolute() or bridge_root.drive.upper() != "D:"
                or runner.ROOT / "tmp" not in _plain_path(bridge_root).parents or not bridge_root.is_dir()
                or getattr(args, "native_game_control", False) or getattr(args, "native_capture_encoding", None)
                or getattr(args, "external_addon_path", None)):
            raise ValueError("Expected a standalone legacy carrier fixture under project tmp")
    display_request(args)
    if getattr(args, "complete_benchmark", False) and args.scene not in ("benchmark", "gpu-benchmark"):
        raise ValueError("--complete-benchmark requires a supported built-in benchmark scene")
    if args.game == "just-cause-2" and args.scene == "benchmark":
        if not (getattr(args, "hdr_region_dll", None) and args.capture_script and args.capture_seconds):
            raise ValueError("Just Cause 2 benchmark requires --hdr-region-dll and a protected capture script")
    if getattr(args, "crysis_float_exceptions_off", False) and not args.game.startswith(("crysis-", "crysis64-")):
        raise ValueError("--crysis-float-exceptions-off is only available for Crysis")


BATMAN_ROUTE = ("batentry?Area=benchmark_01,Steel,Steel_A1,Museum,Court,OW?DisableFrameSmoothing"
                "?Benchmark?NoFadeIn?Causeevent=PlayCam?Flags=Challenge")


BATMAN_RENDER_TITLE = re.compile(r"Batman: Arkham City \(32-bit,\s*DX(9|11)\)", re.I)


def batman_window_details(window):
    user, W = desktop.u, desktop.W
    user.GetClassNameW.argtypes = [W.HWND, W.LPWSTR, ctypes.c_int]
    name = ctypes.create_unicode_buffer(128)
    if not user.GetClassNameW(window["hwnd"], name, len(name)):
        raise ctypes.WinError(ctypes.get_last_error())
    rect = W.RECT()
    if not user.GetClientRect(window["hwnd"], ctypes.byref(rect)):
        raise ctypes.WinError(ctypes.get_last_error())
    return dict(window_class=name.value, visible=bool(user.IsWindowVisible(window["hwnd"])),
                width=rect.right - rect.left, height=rect.bottom - rect.top)


def batman_api(cfg, window, carrier):
    plan = cfg["batman"]
    report = dict(requested_api=plan["api"], identity=window, observed_api=None, evidence="unverified",
                  vsync_requested=plan["vsync_requested"], vsync_observed=None)
    title = BATMAN_RENDER_TITLE.fullmatch(window.get("title", ""))
    if title:
        report.update(observed_api="dx" + title[1], evidence="engine_window_title")
    if carrier is not None:
        carrier.require_current()
        if title and report["observed_api"] != carrier.identity["api"]:
            raise RuntimeError("Batman renderer title and bridge API disagree")
        report.update(observed_api=carrier.identity["api"], evidence="bound_bridge_marker")
        return report
    log = Path(plan["log"])
    if log.is_file() and log.stat().st_mtime_ns // 100 + FILETIME_EPOCH >= window["created"]:
        with log.open("rb") as stream:
            text = stream.read(4 * 1024 * 1024).decode("utf-8-sig", errors="replace")
        renderers = set(re.findall(r"(?im)\b(?:using|initialized|created)\s+(?:the\s+)?"
                                   r"(?:direct3d|d3d)\s*(9|11)\s+(?:renderer|device|rhi)\b", text))
        if len(renderers) == 1:
            api = "dx" + next(iter(renderers))
            if title and report["observed_api"] != api:
                raise RuntimeError("Batman renderer title and engine log disagree")
            report.update(observed_api=api, evidence="engine_renderer_log")
    return report


BATMAN_ACTIVE_CAPTION = "benchmark active minimum maximum average".split()


def batman_activity_candidate(label, text):
    if label not in ("probe-62s", "probe-75s", "probe-95s") or not text.strip():
        return False
    if re.search(r"[-−–]\s*\d|\b(?:complete|press|esc|paused?|loading|options|menu|settings|select|inactive|"
                 r"warming|exit|quit|yes|no|save|cancel|0)\b", text, re.I):
        return False
    # A complete, contradictory set of values cannot qualify as missing data.
    values = re.search(r"\baverage\s+(\d{1,5})\s+(\d{1,5})\s+(\d{1,5})$", text.strip(), re.I)
    if values:
        minimum, maximum, average = map(int, values.groups())
        return 0 < minimum <= average <= maximum
    return True


def batman_active_caption(title, panel, read):
    """Confirm a running scene without treating unreadable FPS glyphs as measurements."""
    from PIL import Image

    # The active HUD has three compact, right-aligned rows. Reject a blank,
    # the initial long negative sentinel, a clipped sign, or text between rows.
    peak = panel.crop((0, 0, 230, 198)).getextrema()[1]
    if peak < 80:
        return None
    ink = panel.point(lambda v: 255 if v >= round(peak * .70) else 0)
    if ink.crop((230, 0, 704, 198)).getbbox():
        return None
    column = ink.crop((704, 0, 825, 198))
    for y in (34, 98, 163):
        row = column.crop((0, y - 25, 121, y + 25))
        box = row.getbbox()
        if not box:
            return None
        left, top, right, bottom = box
        if not (5 <= left and 96 <= right <= 110 and right - left >= 30
                and 2 <= top <= 14 and 36 <= bottom <= 48):
            return None
        lead = row.crop((left, 0, left + 10, 50)).getbbox()
        if lead[3] - lead[1] < 18:
            return None
        column.paste(0, (0, y - 25, 121, y + 25))
    if column.getbbox():
        return None

    # Keep the entire status line (including the area occupied by "complete
    # - press ESC") and the three labels at their original vertical positions.
    caption = Image.new("L", (875, 294))
    caption.paste(title)
    caption.paste(panel.crop((0, 0, 230, 198)), (25, 96))
    confirmations = 0
    for index, fraction in enumerate((None, .625, .75, .69)):
        image = caption if fraction is None else caption.point(lambda v: 255 if v >= round(peak * fraction) else 0)
        if index == 3:
            image = image.resize((656, 220), Image.Resampling.LANCZOS)
        result = read(image, f"-hud-activity-{index}")
        words = [word for line in result["lines"] for word in line["words"]]
        if (result["language"] != "en-US" or result["fallback"]
                or result["text"].split() != [w["text"] for w in words]
                or re.search(r"\b(?:complete|press|esc|inactive|loading|menu|options)\b", result["text"], re.I)):
            return None
        if result["text"].casefold().split() != BATMAN_ACTIVE_CAPTION:
            continue
        sx, sy = caption.width / image.width, caption.height / image.height
        if not all(abs(word["x"] * sx - x) <= 16 and abs(word["width"] * sx - width) <= 24
                   and abs((word["y"] + word["height"] / 2) * sy - y) <= 16 and 24 <= word["height"] * sy <= 58
                   for word, (x, y, width) in zip(words, ((43, 46, 230), (287, 46, 121), (43, 130, 187),
                                                          (43, 194, 196), (43, 260, 168)))):
            return None
        confirmations += 1
        if confirmations == 2:
            return " ".join(result["text"].split())


def batman_average_glyphs(column):
    """Find every average glyph unambiguously among this frame's minimum and maximum."""
    from PIL import Image, ImageChops, ImageDraw, ImageFilter, ImageOps

    if column.size != (121, 198):
        return None
    ink = column.point(lambda v: 255 if v >= 160 else 0)
    shapes, spans = [], []
    for y in (34, 98, 163):
        row = ink.crop((0, y - 25, 121, y + 25))
        box = row.getbbox()
        if not box or not (8 <= box[0] and 96 <= box[2] <= 110):
            return None
        # A blank column must separate every pair of digits. Never split
        # touching glyphs, trim a sign or discard an unknown component.
        glyphs = []
        for run in re.finditer(b"\x01+", bytes(row.getprojection()[0])):
            glyph = row.crop((run.start(), 0, run.end(), 50))
            _, top, _, bottom = glyph.getbbox()
            if not (15 <= glyph.width <= 26 and 29 <= bottom - top <= 38 and abs(top + bottom - 50) <= 8):
                return None
            glyph = glyph.crop(glyph.getbbox()).resize((22, 34), Image.Resampling.NEAREST)
            # Check both the strokes and the enclosed spaces. In particular,
            # a 3, 6 or 8 cannot supply a closed upper loop and open lower loop.
            filled = ImageOps.expand(glyph, 1)
            ImageDraw.floodfill(filled, (0, 0), 128)
            holes = filled.point(lambda v: 255 if v == 0 else 0)
            glyphs.append([(mask, mask.filter(ImageFilter.MaxFilter(5))) for mask in (glyph, holes)])
        if not 1 <= len(glyphs) <= 4:
            return None
        shapes.append(glyphs)
        spans.append((box[0], box[2], len(glyphs), 102 + y - 25 + box[1], box[3] - box[1]))
        ink.paste(0, (0, y - 25, 121, y + 25))
    if ink.getbbox():
        return None

    def same(left, right):
        # Every pixel must have a peer within two normalized pixels, both ways.
        return all(not ImageChops.subtract(a, wide_b).getbbox() and not ImageChops.subtract(b, wide_a).getbbox()
                   for (a, wide_a), (b, wide_b) in zip(left, right))

    anchors = shapes[0] + shapes[1]
    indexes = []
    for shape in shapes[2]:
        matches = [i for i, other in enumerate(anchors) if same(shape, other)]
        if len(matches) != 1:
            return None
        indexes.append(matches[0])
    return spans, indexes


def batman_completed_rows(screen, packed, read, frame, *, scale=1):
    """Read the completed HUD's distinct rows without relying on whole-column OCR."""
    from PIL import Image, ImageFilter, ImageOps

    def words(result):
        if result.get("language") != "en-US" or result.get("fallback"):
            return []
        tokens = [w for line in result.get("lines", []) for w in line["words"]]
        return tokens if result["text"].split() == [w["text"] for w in tokens] else []

    caption = "Benchmark complete - press ESC Minimum Maximum Average"
    centers = (136, 200, 265)
    initial = words(screen)
    title = [w for w in initial if w["y"] < 102]
    labels = [w for w in initial if w["y"] >= 102 and w["x"] < 271]
    if ([w["text"].casefold() for w in title + labels] != caption.casefold().split()
            or not all(16 <= w["y"] < w["y"] + w["height"] <= 102 for w in title)
            or any(not 50 <= w["x"] < w["x"] + w["width"] <= 268
                   or abs(w["y"] + w["height"] / 2 - y) > 12 for w, y in zip(labels, centers))):
        return None

    # Validate the entire original number column before cropping a row. Missing
    # digits are not evidence of a different number. A sign, touching glyphs
    # or stray bright component falls back to the existing full-HUD reader.
    column = packed.crop((271, 102, 392, 300))
    ink = column.point(lambda v: 255 if v >= 160 else 0)
    rows, counts, canonical_bounds = [], [], []
    for y in (34, 98, 163):
        row = ink.crop((0, y - 25, 121, y + 25))
        box = row.getbbox()
        runs = list(re.finditer(b"\x01+", bytes(row.getprojection()[0])))
        if (not box or not (8 <= box[0] < box[2] and 96 <= box[2] <= 110)
                or not 1 <= len(runs) <= 4):
            return caption
        for run in runs:
            _, top, _, bottom = row.crop((run.start(), 0, run.end(), 50)).getbbox()
            if not (15 <= run.end() - run.start() <= 26 and 29 <= bottom - top <= 38
                    and abs(top + bottom - 50) <= 8):
                return caption
        rows.append(column.crop((0, y - 25, 121, y + 25)))
        counts.append(len(runs))
        canonical_bounds.append(box)
        ink.paste(0, (0, y - 25, 121, y + 25))
    if ink.getbbox():
        return caption

    # Existing full/packed OCR can supply corroborating individual digits,
    # even if it missed another number. Never contradict an intact token.
    known = {}
    raw = [dict(w, x=w["x"] * scale - 948, y=w["y"] * scale - 26,
                width=w["width"] * scale, height=w["height"] * scale) for w in words(frame)]
    for word in initial + raw:
        if not (271 <= word["x"] < word["x"] + word["width"] <= 395):
            continue
        center = word["y"] + word["height"] / 2
        index = next((i for i, y in enumerate(centers) if abs(center - y) <= 12), None)
        if index is None:
            continue
        value = word["text"]
        if not re.fullmatch(r"[0-9A-Za-z]{1,4}", value) or len(value) != counts[index]:
            # Geometry can expose an incomplete OCR token; it cannot establish
            # which of the original digits was omitted.
            if re.search(r"[-−–]", value):
                return caption
            continue
        for pos, digit in enumerate(value):
            if digit.isdigit() and known.setdefault((index, pos), digit) != digit:
                return caption

    def compatible(value, index):
        return (re.fullmatch(r"[1-9][0-9]{0,3}", value) and len(value) == counts[index]
                and all(known.get((index, pos), digit) == digit for pos, digit in enumerate(value)))

    def recognize(index):
        # Opposite polarity, aspect ratios and two thresholds preserve weak
        # strokes while removing the unrelated scene/background. Require both
        # scans to cover the whole glyph span and agree.
        previous = None
        for attempt, (threshold, sx, sy, invert, soften) in enumerate(
                ((160, 1.25, 1.5, True, True), (155, .7, 1, False, True), (175, 1.5, 1.8, True, False))):
            image = rows[index].point(lambda v: 255 if v >= threshold else 0)
            bounds = image.getbbox()
            if not bounds or any(abs(a - b) > 3 for a, b in zip(bounds, canonical_bounds[index])):
                continue
            image = image.crop(bounds)
            if soften:
                image = image.filter(ImageFilter.GaussianBlur(.6))
            size = round(image.width * sx), round(image.height * sy)
            image = image.resize(size, Image.Resampling.LANCZOS)
            image = ImageOps.expand(image, 16)
            if invert:
                image = ImageOps.invert(image)
            result = words(read(image, f"-hud-row-{index}-{attempt}"))
            if len(result) != 1:
                continue
            token = result[0]
            if (abs(token["x"] - 16) > 3 or abs(token["y"] - 16) > 3
                    or abs(token["width"] - size[0]) > 3 or abs(token["height"] - size[1]) > 3
                    or not compatible(token["text"], index)):
                continue
            value = token["text"]
            if previous is not None:
                return value if value == previous else None
            previous = value

    values = [recognize(index) for index in (0, 1)]
    if None in values:
        return caption
    shape = batman_average_glyphs(column)
    if shape:
        # A stylized 9 can be OCR-read as 3. In this same frame, a uniquely
        # matching complete glyph from the independently read min/max rows
        # supplies stronger evidence than another lower-contrast OCR pass.
        _, indexes = shape
        anchors = "".join(values)
        average = "".join(anchors[i] for i in indexes)
        if not compatible(average, 2):
            return caption
        frame["benchmark_score_method"] = "same_frame_row_ocr_and_glyph_match"
        frame["benchmark_glyphs"] = dict(minimum=values[0], maximum=values[1], average=average,
                                         anchor_indices=indexes)
    else:
        average = recognize(2)
        if average is None:
            return caption
        frame["benchmark_score_method"] = "same_frame_independent_row_ocr"
    if int(values[0]) <= int(average) <= int(values[1]):
        return caption + " " + " ".join(values + [average])
    frame.pop("benchmark_score_method", None)
    frame.pop("benchmark_glyphs", None)
    return caption


def batman_hud_column(screen, packed, read, contrast=None, *, frame=None, scale=1):
    """Require two consistent reads with all three rows verified on the same image."""
    from PIL import Image, ImageFilter

    def tokens(result):
        words = [w for line in result["lines"] for w in line["words"]]
        if (result["language"] == "en-US" and not result["fallback"]
                and [w["text"] for w in words] == result["text"].split()):
            return words
        return []

    words = tokens(screen)
    heading = [w for w in words if w["y"] < 102]
    title = " ".join(w["text"] for w in heading)
    if (title.casefold() not in ("benchmark active", "benchmark complete - press esc")
            or not all(16 <= w["y"] < w["y"] + w["height"] <= 102 for w in heading)):
        return None
    labels = [w for w in words if w["y"] >= 102 and w["x"] < 271]
    values = [w for w in words if w["y"] >= 102 and w["x"] >= 271]
    centers = (136, 200, 265)
    names = ["minimum", "maximum", "average"]
    if (words[:len(heading)] != heading or len(labels) != 3 or len(values) not in (2, 3)
            or any(not 50 <= w["x"] < w["x"] + w["width"] <= 268 or abs(w["y"] + w["height"] / 2 - y) > 12
                   for w, y in zip(labels, centers))
            or any(b["y"] - a["y"] < 40 for a, b in zip(values, values[1:]))
            or any(packed.crop((271, y - 25, 382, y + 25)).getextrema()[1] < 195 for y in centers)):
        return None
    # A streak behind a label can break one letter. Require a complete
    # independent reading of all three names before considering any digits.
    mismatches = sum(w["text"].casefold() != name for w, name in zip(labels, names))
    if mismatches:
        if mismatches != 1:
            return None
        caption = packed.point(lambda v: 255 if v >= 185 else 0)
        caption.paste(0, (271, 102, 392, 300))
        anchors = tokens(read(caption, "-hud-labels"))
        if ([w["text"].casefold() for w in anchors] != title.casefold().split() + names
                or any(abs(a["y"] - b["y"]) > 12 for a, b in zip(heading, anchors))):
            return None
        labels = anchors[-3:]
    if contrast is not None:
        alternate = tokens(contrast)
        if [w["text"] for w in alternate[:len(heading)]] != title.split():
            return None
        values += [w for w in alternate if w["y"] >= 102 and w["x"] >= 271]
    if any(not re.fullmatch(r"[0-9A-Za-z]{1,4}", w["text"]) for w in values):
        return None

    completed = title.casefold() == "benchmark complete - press esc"
    observed = {}
    known_digits = {}

    def consistent(words):
        for word in words:
            y = word["y"] + word["height"] / 2
            row = next((center for center in centers if abs(y - center) <= 12), None)
            if row is None:
                return False
            value = word["text"]
            if value.isdigit() and observed.setdefault(row, value) != value:
                return False
            if completed:
                # A mixed reading such as "5S" cannot supply a value, but
                # its known digit must agree with both complete readings.
                for index, char in enumerate(value):
                    if char.isdigit() and known_digits.setdefault((row, index), char) != char:
                        return False
        return True

    if not consistent(values):
        return None
    # Preserve the original column aspect first. Narrower glyphs separate
    # square digits from letters; mild smoothing reduces upscaler edge halos.
    # Project each reading back to the source panel for clipping and row checks.
    column = packed.crop((271, 102, 392, 300))
    match = None
    if completed and frame and not mismatches and len(values) == 2 and all(
            abs(w["y"] + w["height"] / 2 - y) <= 12 for w, y in zip(values, centers)):
        # Both the full frame and the packed panel must be missing the
        # average. Do not overrule a conflicting reading with a shape match.
        raw = tokens(frame)
        if [w["text"].casefold() for w in raw[:8]] == title.casefold().split() + names:
            # The panel starts at row 128 in the 4K reference, 102 packed.
            extra = [dict(text=w["text"], y=w["y"] * scale - 26, height=w["height"] * scale) for w in raw[8:]]
            if not consistent(extra):
                return None
            if (1 <= len(extra) <= 2 and all(w["text"].isdigit() and w["x"] * scale >= 1219 for w in raw[8:])
                    and all(w["y"] + w["height"] / 2 < 230 for w in extra)):
                match = batman_average_glyphs(column)
    if match:
        spans, indexes = match
        if any(len(w["text"]) != count or abs(w["x"] - 271 - left) > 3
               or abs(w["x"] + w["width"] - 271 - right) > 3
               for w, (left, right, count, _, _) in zip(values, spans)):
            return None
        column = column.crop((0, 0, 121, 132))
    verified = None
    variants = ((195, .75, .75, False), (185, 1.5, 1.5, False),
                (185, .6, 1, False), (205, 1, 1.5, False),
                (None, .6, 1, True), (160, .9, 1.25, True))
    if completed:
        # High thresholds can open the upper loop of a 9 after upscaling.
        # First check the intact strokes at two cutoffs and aspect ratios.
        variants = ((160, 1, 1.25, True), (145, .9, 1.25, True)) + variants
    if match:
        variants = variants[:2]
    for index, (threshold, width, height, soften) in enumerate(variants):
        sample = column.point(lambda v: 255 if v >= threshold else 0) if threshold else column
        if soften:
            sample = sample.filter(ImageFilter.GaussianBlur(1))
        sample = sample.resize((round(column.width * width), round(column.height * height)), Image.Resampling.LANCZOS)
        sx, sy = column.width / sample.width, column.height / sample.height
        region = "anchors" if match else "digits"
        numbers = [dict(text=w["text"], x=271 + w["x"] * sx, y=102 + w["y"] * sy,
                        width=w["width"] * sx, height=w["height"] * sy)
                   for w in tokens(read(sample, f"-hud-{region}-{index}"))]
        if match:
            if len(numbers) != 2 or any(
                    len(w["text"]) != count or not w["text"].isdigit() or abs(w["x"] - 271 - left) > 3
                    or abs(w["x"] + w["width"] - 271 - right) > 3 or abs(w["y"] - top) > 3
                    or abs(w["y"] + w["height"] - top - height) > 3
                    for w, (left, right, count, top, height) in zip(numbers, spans)):
                return None
            digits = numbers[0]["text"] + numbers[1]["text"]
            average = "".join(digits[i] for i in indexes)
            left, right, _, top, height = spans[2]
            numbers.append(dict(text=average, x=271 + left, width=right - left, y=top, height=height))
        if not consistent(numbers):
            return None
        hud = batman_hud_rows(title, labels, numbers, packed)
        if hud:
            if verified:
                if match and hud == verified:
                    frame["benchmark_glyphs"] = dict(minimum=numbers[0]["text"], maximum=numbers[1]["text"],
                                                      average=average, anchor_indices=indexes)
                return hud if hud == verified else None
            verified = hud
    return None


def batman_hud_text(screen, packed):
    """Validate the English heading and three spatially paired rows, without digit substitutions."""
    if screen["language"] != "en-US" or screen["fallback"]:
        return None
    words = [word for line in screen["lines"] for word in line["words"]]
    if len(words) not in (8, 11) or screen["text"].split() != [w["text"] for w in words]:
        return None
    heading, body = words[:-6], words[-6:]
    title = " ".join(w["text"] for w in heading)
    if (title.casefold() not in ("benchmark active", "benchmark complete - press esc")
            or not all(16 <= w["y"] < w["y"] + w["height"] <= 102 for w in heading)):
        return None
    # Windows OCR emits either both columns separately or interleaved rows.
    labels = [w for w in body if w["x"] < 271]
    numbers = [w for w in body if w["x"] >= 271]
    if body not in (labels + numbers, [w for pair in zip(labels, numbers) for w in pair]):
        return None
    return batman_hud_rows(title, labels, numbers, packed)


def batman_hud_rows(title, labels, numbers, packed):
    if len(numbers) != 3 or [w["text"].casefold() for w in labels] != ["minimum", "maximum", "average"]:
        return None
    for label, value, center in zip(labels, numbers, (136, 200, 265)):
        if (not 50 <= label["x"] < label["x"] + label["width"] <= 268
                or not 279 <= value["x"] < value["x"] + value["width"] <= 382
                or value["x"] + value["width"] < 365
                or not re.fullmatch(r"[1-9][0-9]{0,3}", value["text"])
                or any(abs(w["y"] + w["height"] / 2 - center) > 12 for w in (label, value))
                or packed.crop((271, center - 28, round(value["x"]) - 3, center + 28)).getextrema()[1] >= 160):
            return None
    minimum, maximum, average = (int(w["text"]) for w in numbers)
    if minimum <= average <= maximum:
        return title + " " + " ".join(w["text"] for w in labels + numbers)


def batman_running_hud(text):
    line = " ".join(text.casefold().split())
    hit = re.fullmatch(r"(?:benchmark|nchm rk) active minimum maximum average "
                       r"([0-9]{1,5}) ([0-9]{1,5}) ([0-9]{1,5})", line)
    if not hit:
        return False
    minimum, maximum, average = map(int, hit.groups())
    return 0 < minimum <= average <= maximum


def batman_benchmark_screen(text):
    # Narrow corrections for the game's stylized HUD under Windows zh-Hans
    # OCR. Never apply these substitutions to menus or confirmation prompts.
    line = " ".join(text.casefold().split())
    if re.search(r"\bbenchmark active\b", line):
        return "active", []
    # For the observed clipped title, require the complete ordered HUD and
    # consistent integer values before starting a capture.
    if batman_running_hud(line):
        return "active", []
    line = line.replace("benchma 「 k", "benchmark").replace("rve 「 age", "average")
    if re.search(r"\bbenchmark [ar]ctive minimum maximum\b", line):
        return "active", []
    zh_caption = "卩 「 p55 es c" in line
    line = line.replace("卩 「 p55 es c", "press esc")
    finished = re.search(r"\bbenchmark complete\s*[-–—]?\s*press esc\b", line)
    if not finished:
        return "unverified", []
    tail = line[finished.end():].strip()
    # The OCR engine may emit two columns instead of interleaving rows.
    # Only accept an exact three-row HUD, in the game's original order.
    value = r"([0-9]{1,5}(?:[.,][0-9]+)?)"
    if zh_caption:
        tail = re.sub(r"(?<=[0-9]) *(?:囗|d) *(?=[0-9])", "0", tail)
    columns = r"minimum maximum average " + " ".join([value] * 3)
    rows = " ".join(label + r"(?: fps)?\s*[:=]?\s*" + value for label in ("minimum", "maximum", "average"))
    hit = re.fullmatch(columns, tail) or re.fullmatch(rows, tail)
    if hit:
        report = "Minimum {} Maximum {} Average {}".format(*hit.groups())
        try:
            return "complete", benchmark_metrics(report.encode("ascii"), dict(kind="batman"))
        except ValueError:
            pass
    return "complete", []


def just_cause_controller(cfg):
    from guard import _plain_path
    # The worker executes a source snapshot. DDA verified the original checkout
    # against the run and sealed target.json before this title observation.
    root = Path(cfg["hdr_region"]["root"])
    helper = Path(cfg.get("controller_path", ""))
    if (not root.is_absolute() or root.drive.upper() != "D:"
            or helper != root / ".local/game-test/xinput-readback.exe"):
        raise RuntimeError("Just Cause 2 title controller path missing or outside the verified checkout")
    if runner.sha(_plain_path(helper, file=True)) != virtual_controller.VERIFIED_SHA256:
        raise RuntimeError("Just Cause 2 title controller hash mismatch")
    return helper


def just_cause_publisher_width(image):
    """Identify the two observed aspect ratios from the publisher logo's ink span."""
    width, height = image.size
    logo = image.crop((round(width * .038), round(height * .80),
                       round(width * .1926), round(height * .86))).convert("L")
    ink = logo.point(lambda value: 255 if value < 120 else 0).getbbox()
    # The same 16:9 output can contain either a normal UI or horizontally
    # stretched 4:3 artwork. Their logo widths are 10.2% and 13.5% of the client.
    if ink is None or not .014 * height < ink[3] - ink[1] < .024 * height:
        return 0
    return (ink[2] - ink[0]) / width


def just_cause_wide_title(image):
    return .125 < just_cause_publisher_width(image) < .145


def just_cause_wide_panel(image, name):
    """Measure MAIN MENU or ATTENTION on this frame. Neither authorizes input by itself."""
    from PIL import ImageChops
    width, height = image.size
    area = {"menu": (.14, .273, .345, .304), "benchmark": (.14, .38, .33, .42),
            "choices": (.166, .316, .36, .352)}[name]
    header = image.crop(tuple(round(v * image.size[i % 2]) for i, v in enumerate(area)))
    r, g, b = header.convert("RGB").split()
    white = ImageChops.darker(r, ImageChops.darker(g, b))
    threshold = 132 if name == "choices" else 172
    ink = white.point(lambda pixel: 255 if pixel > threshold else 0).getbbox()
    low, high = (.135, .165) if name == "benchmark" else (.125, .15)
    return (ink is not None and low * width < ink[2] - ink[0] < high * width
            and .018 * height < ink[3] - ink[1] < .031 * height)


def just_cause_idle_title(path, size, screen):
    """Recognize the static title artwork for passive observation, independent of the moving ticker."""
    from PIL import Image, ImageChops
    text = " ".join(screen["text"].casefold().split())
    if (screen["fallback"] or screen["language"].casefold() != "en-us"
            or text.count("welcome to just cause 2") > 1
            or re.search(r"\b(?:attention|main menu|new game|load|save|continue|options|benchmark|exit|quit|yes|no|cancel)\b|\?", text)):
        return False
    with Image.open(path) as image:
        if image.size != size:
            return False

        def crop(*box):
            return image.crop(tuple(round(value * size[i % 2]) for i, value in enumerate(box)))

        span = just_cause_publisher_width(image)
        if .093 < span < .112:
            badge = crop(.55, .78, .655, .86)
        elif .125 < span < .145:
            badge = crop(.68, .78, .805, .86)
        else:
            return False
        r, g, b = badge.convert("RGB").split()
        green = ImageChops.subtract(g, ImageChops.lighter(r, b))
        if not .008 < sum(green.histogram()[30:]) / (g.width * g.height) < .045:
            return False
        r, g, b = crop(.18, .24, .52, .33).convert("RGB").split()
        red = ImageChops.subtract(r, ImageChops.lighter(g, b))
        r, g, b = crop(.26, .42, .61, .53).convert("RGB").split()
        white = ImageChops.darker(r, ImageChops.darker(g, b))
        if (sum(red.histogram()[75:]) < red.width * red.height * .5
                or sum(white.histogram()[170:]) < white.width * white.height * .55):
            return False
        # The centered version remains visible while the prompt pulses. Its
        # four digits and three low dots are more stable than OCR of tiny text.
        version = crop(.46, .957, .54, .994).convert("L").point(lambda value: 255 if value > 155 else 0)
        spans = list(re.finditer(b"\x01+", bytes(version.getprojection()[0])))
        if len(spans) != 7:
            return False
        for i, run in enumerate(spans):
            _, top, _, bottom = version.crop((run.start(), 0, run.end(), version.height)).getbbox()
            if not .54 < bottom / version.height < .85:
                return False
            if not (.5 < top / version.height if i % 2 else top / version.height < .34):
                return False
        return True


def just_cause_title(screen, read_publisher=None, read_ticker=None):
    """Never use a button word alone as evidence of the pre-menu title screen."""
    text = " ".join(screen["text"].casefold().split())
    count = len(re.findall(r"\bwelcome to just cause 2\b", text))
    return (not screen["fallback"] and screen["language"].casefold() == "en-us"
            and not re.search(r"\b(?:attention|main menu|new game|load|save|continue|options|benchmark|exit|quit|yes|no|cancel)\b|\?", text)
            and (count == 1 or (count == 0 and "welcome to just cause 2" not in text
                               and read_ticker is not None and read_ticker()))
            and ("square enix" in text or (read_publisher is not None and read_publisher())))


def just_cause_logo_question(path, size, lines):
    """The large CAUSE 2 artwork can be read as a separate question ending in 'i?'."""
    from PIL import Image, ImageChops
    rows = [line for line in lines if "?" in line["text"]]
    if path is None or len(rows) != 1 or len(rows[0]["words"]) != 2:
        return False
    first, last = rows[0]["words"]
    width, height = size
    if (not re.fullmatch(r"c[a-z]{2,4}e [il12]?\?", rows[0]["text"].casefold())
            or rows[0]["text"] != first["text"] + " " + last["text"]
            or not .60 * width < first["x"] < .69 * width
            or not .18 * width < first["width"] < .26 * width
            or not first["x"] + first["width"] <= last["x"] < .91 * width
            or not .035 * width < last["width"] < .085 * width
            or any(not (.45 * height < word["y"] < .54 * height
                        and .08 * height < word["height"] < .17 * height) for word in (first, last))):
        return False
    with Image.open(path) as image:
        if image.size != size:
            return False
        # Require the red upper word, white lower word and red numeral in this
        # frame. A menu candidate still needs every local row, arrow and stripe.
        for box, red in (((.63, .42, .76, .483), True), ((.65, .505, .837, .577), False),
                         ((.85, .505, .89, .577), True)):
            area = tuple(round(value * size[i % 2]) for i, value in enumerate(box))
            r, g, b = image.crop(area).convert("RGB").split()
            if red:
                ink, threshold = ImageChops.subtract(r, ImageChops.lighter(g, b)), 75
            else:
                ink, threshold = ImageChops.darker(r, ImageChops.darker(g, b)), 170
            if sum(ink.histogram()[threshold:]) < .60 * r.width * r.height:
                return False
    return True


def just_cause_exit_target(screen, size, *, path=None):
    """Only explicit English prompts from the PC title/menu are actionable."""
    unknown = None, None
    if screen["fallback"] or screen["language"].casefold() != "en-us":
        return unknown
    lines = screen["lines"]
    labels = [" ".join(line["text"].casefold().split()) for line in lines]
    text = " ".join(label for label in labels if label)
    if (labels.count("press enter to start") == 1 and text.count("press enter") == 1
            and not re.search(r"\b(?:new game|load|continue|options|benchmark|exit|quit|yes|no|cancel)\b|\?", text)):
        return "start", None
    # The warning icon can appear as one character. Only the title and the
    # exact question identify this dialog. Its moving highlight and Select
    # glyph are unreliable in the full image, so read both choices separately.
    # Native captures can include a separate performance overlay at the top.
    # Never strip part of a line or discard another dialog or menu prompt.
    conflict = (r"\?|\b(?:attention|main menu|load|save|new game|start game|continue|settings|"
                r"benchmark|credits|exit|quit|cancel|overwrite|delete)\b")
    first = 0
    for label, row in zip(labels, lines):
        if (not row["words"] or not re.search(r"\d", label) or re.search(conflict, label)
                or not all(0 <= w["y"] < w["y"] + w["height"] <= size[1] * .08 for w in row["words"])):
            break
        first += 1
    dialog = " ".join(label for label in labels[first:] if label)
    header = re.match(r"^(?:\S )?attention are you sure you want to exit the game\?(?= |$)", dialog)
    if header:
        if text != " ".join(screen["text"].casefold().split()) or re.search(conflict, dialog[header.end():]):
            return unknown
        words = [word for line in lines[first:] for word in line["words"]][:len(header[0].split())]
        if (" ".join(w["text"].casefold() for w in words) != header[0]
                or any(not (0 <= w["x"] < w["x"] + w["width"] <= size[0]
                            and 0 <= w["y"] < w["y"] + w["height"] <= size[1]) for w in words)):
            return unknown
        return "confirm", None
    if (labels.count("main menu") == 1 and not re.search(
            r"\b(?:yes|no|ok|cancel|confirm|save|start game|attention|delete|overwrite|quit)\b", text)
            and ("?" not in text or just_cause_logo_question(path, size, lines))):
        # Only a candidate. Main menu input requires a separate, complete row read.
        return "menu", None
    return unknown


JC2_SIZE_SYNTAX = ("common", "mixed")
JC2_MAIN_ROWS = ("load latest autosave", "new game", "load game", "settings",
                 "benchmark", "exit to windows", "credits", "downloadable content")
JC2_BENCHMARK_ROWS = ("the dark tower", "desert sunrise", "concrete jungle")
JC2_TITLE_OBSERVATION = 17
JC2_SCENE_SECONDS = 190
JC2_BENCHMARK_LIMIT = 210


def just_cause_separate_counters(screen, size):
    """Isolate two complete HUD lines from signs and separate top performance counters."""
    text = " ".join(screen["text"].split())
    if (screen["fallback"] or screen["language"].casefold() != "en-us" or len(screen["lines"]) <= 2
            or text != " ".join(line["text"] for line in screen["lines"])
            or re.search(r"\b(?:attention|menu|new|game|save|load|quit|exit|yes|no|cancel|benchmark|complete|loading|select|back|settings|credits|continue)\b|\?",
                         text.casefold())):
        return None
    width, height = size
    rows = []
    for line in screen["lines"]:
        words = line["words"]
        # A driver overlay may itself begin with FPS. Only ignore a whole
        # telemetry line away from the game's counters, never a menu word.
        if (words and re.search(r"\b(?:cpu|gpu|rpm|mhz)\b", line["text"], re.I) and re.search(r"\d", line["text"])
                and all(0 <= w["x"] < w["x"] + w["width"] <= width
                        and 0 <= w["y"] < w["y"] + w["height"] <= height * .08 for w in words)):
            continue
        if line["text"].startswith(("FPS ", "Time ")):
            rows.append(line)
            continue
        if (len(line["words"]) != 1 or line["words"][0]["text"] != line["text"]
                or not line["text"].isalnum() or line["text"].casefold() in ("fps", "time")):
            return None
        word = line["words"][0]
        if (not 0 <= word["x"] < word["x"] + word["width"] <= width
                or not 0 <= word["y"] < word["y"] + word["height"] <= height
                or (word["x"] < .16 * width and word["y"] + word["height"] > .90 * height)):
            return None
    return just_cause_benchmark_hud(dict(screen, lines=rows, text=" ".join(row["text"] for row in rows)), size)


def just_cause_benchmark_hud(screen, size, box=None):
    """Bind the two live counters to the game's lower-left HUD, away from performance overlays."""
    if (screen["fallback"] or screen["language"].casefold() != "en-us" or len(screen["lines"]) != 2
            or " ".join(screen["text"].split()) != " ".join(line["text"] for line in screen["lines"])):
        return None
    width, height = size
    left, top, right, bottom = box or (0, 0, width, height)
    values = {}
    for line, label, key, y in zip(screen["lines"], ("FPS", "Time"), ("fps", "seconds"), (.923, .949)):
        if len(line["words"]) != 2:
            return None
        name, number = line["words"]
        if (name["text"] != label or line["text"] != label + " " + number["text"]
                or not re.fullmatch(r"[0-9]{1,4}\.[0-9]{2}", number["text"])
                or not .01 < (left + name["x"]) / width < .035
                or not name["x"] + name["width"] <= number["x"] < .08 * width - left
                or left + number["x"] + number["width"] > .16 * width
                or any(abs((top + word["y"]) / height - y) > .009 or not .009 < word["height"] / height < .025
                       or not 0 <= word["x"] < word["x"] + word["width"] <= right - left
                       or not 0 <= word["y"] < word["y"] + word["height"] <= bottom - top
                       for word in line["words"])):
            return None
        values[key] = float(number["text"])
    return values if min(values.values()) > 0 else None


def just_cause_stretched_score(screen, size):
    """Identify a centered 4:3 page stretched to 16:9 from labels on this frame."""
    width, height = size
    if abs(width / height - 16 / 9) > .01:
        return False
    words = [word for row in screen["lines"] for word in row["words"]]
    return all(sum(word["text"].casefold() == label
                   and .092 < word["x"] / width < .12
                   and abs((word["y"] + word["height"] / 2) / height - y) < .010
                   for word in words) == 1
               for label, y in (("time", .090), ("average", .122), ("screen", .315)))


def just_cause_score_words(screen, size, box, stretched):
    if screen["fallback"] or screen["language"].casefold() != "en-us":
        return None
    text = " ".join(screen["text"].casefold().split())
    if (text != " ".join(line["text"].casefold() for line in screen["lines"])
            or re.search(r"\b(?:attention|main menu|new game|save|load|yes|no|cancel)\b|\?", text)):
        return None
    width, height = size
    left, top, right, bottom = box
    if not (0 <= left < right <= width and 0 <= top < bottom <= height):
        return None
    if stretched:
        # Receipt bounds remain in physical client pixels. The OCR input was
        # desqueezed horizontally, so map its origin into that same space.
        span = round((right - left) * .75)
        left = round(width / 2 + (left - width / 2) * .75)
        right = left + span
    words = []
    for line in screen["lines"]:
        if " ".join(w["text"] for w in line["words"]) != line["text"]:
            return None
        first = len(words)
        for w in line["words"]:
            x, y = left + w["x"], top + w["y"]
            if not (left <= x < x + w["width"] <= right and top <= y < y + w["height"] <= bottom):
                return None
            words.append((x / width, (y + w["height"] / 2) / height, w["text"].casefold(),
                          (x + w["width"]) / width, w["height"] / height))
        # OCR can split the resolution at its separator. Only join contiguous
        # tokens on the same value line, never fragments of digits.
        if len(line["words"]) > 1 and re.fullmatch(r"[1-9][0-9]{2,4} ?[x×] ?[1-9][0-9]{2,4}", line["text"].casefold()):
            parts = words[first:]
            if (not .376 < parts[0][0] < .403
                    or any(abs(w[1] - .315) >= .010 or not .010 < w[4] < .035 for w in parts)
                    or any(not 0 <= (b[0] - a[3]) * width <= .5 * min(a[4], b[4]) * height
                           or abs(b[1] - a[1]) > .2 * min(a[4], b[4]) for a, b in zip(parts, parts[1:]))):
                return None
            x, y, _, _, h = parts[0]
            words[first:] = [(x, y, "".join(w[2] for w in parts), parts[-1][3], h)]
    return words


def just_cause_benchmark_score(screen, size, box, requested, previous, interval, *, settings=None):
    """Pair labels and values geometrically, independent of the physical output resolution."""
    words = just_cause_score_words(screen, size, box, settings is not None)
    if not words:
        return None

    def field(y, name, *, value=False, source=words):
        row = sorted(word for word in source if abs(word[1] - y) < .010)
        labels = name.split()
        if (len(row) != len(labels) + int(value) or [w[2] for w in row[:len(labels)]] != labels
                or not .194 < row[0][0] < .217
                or any(not .010 < w[4] < .035 for w in row)
                or any(not 0 <= b[0] - a[3] < .023 for a, b in zip(row, row[1:len(labels)]))):
            return None
        if value:
            return row[-1][2] if .376 < row[-1][0] < .403 and row[-2][3] < row[-1][0] else None
        return True

    duration = field(.090, "time", value=True)
    score = field(.122, "average framerate", value=True)
    resolution = field(.315, "screen resolution", value=True)
    fullscreen = field(.278, "full screen", value=True)
    if settings is not None:
        display = just_cause_score_words(settings[0], size, settings[1], True)
        if not display or len(display) != 6:
            return None
        report = field(.315, "screen resolution", value=True, source=display)
        mode = field(.278, "full screen", value=True, source=display)
        if (not report or mode not in ("on", "off") or fullscreen not in (None, mode)
                or (resolution != report and not field(.315, "screen resolution"))):
            return None
        resolution, fullscreen = report, mode
    dimensions = re.fullmatch(r"([1-9][0-9]{2,4})[x×]([1-9][0-9]{2,4})", resolution or "")
    if (not field(.045, "benchmark complete") or not field(.165, "display settings")
            or not all(re.fullmatch(r"[0-9]{1,4}\.[0-9]{2}", number or "") for number in (duration, score))
            or not previous <= float(duration) <= min(JC2_SCENE_SECONDS, previous + interval + 1.5)
            or float(score) <= 0 or not dimensions):
        return None
    width, height = map(int, dimensions.groups())
    # A valid score page may report a mode the game chose instead of the
    # requested one. Only the observed layout constrains its aspect ratio.
    if (not 320 <= width <= 16384 or not 200 <= height <= 16384
            or (settings is not None and (width * 3 != height * 4 or abs(size[0] / size[1] - 16 / 9) > .01))
            or (settings is None and abs(width / height - size[0] / size[1]) > .01)):
        return None
    launch = requested.get("width") or 0, requested.get("height") or 0
    prompt = bool(field(.965, "press escape to exit") and screen["text"].casefold().count("escape") == 1)
    return dict(game_seconds=float(duration), game_average_fps=float(score), width=width, height=height,
                client_width=size[0], client_height=size[1], resolution_matches_client=(width, height) == size,
                launch_resolution_matched=None if launch == (0, 0) else launch == (width, height),
                game_fullscreen=fullscreen == "on" if fullscreen in ("on", "off") else None,
                escape_prompt=prompt)


def just_cause_benchmark_options(screen):
    text = " ".join(screen["text"].casefold().split())
    return (not screen["fallback"] and screen["language"].casefold() == "en-us"
            and "benchmark" in text and "main menu" not in text
            and sum(text.count(name) == 1 for name in JC2_BENCHMARK_ROWS) >= 2)


def just_cause_benchmark_selection(path, size, screen, read_region):
    """Require the complete panel even when full-screen OCR merges the button glyphs or misses rows."""
    text = " ".join(screen["text"].casefold().split())
    if (screen["fallback"] or screen["language"].casefold() != "en-us" or text.count("benchmark") > 1
            or re.search(r"\b(?:attention|main menu|save|load|new game|settings|credits|exit|quit|confirm|cancel|yes|no)\b|\?", text)
            or any(text.count(name) > 1 for name in JC2_BENCHMARK_ROWS)):
        return None
    menu, box = read_region(path, size, "benchmark")
    selected = just_cause_main_selection(path, size, menu, box, benchmark=True)
    if selected is None:
        return None
    if not (just_cause_benchmark_options(screen) and re.search(r"\bselect\b.*\bback\b", text)):
        for action in ("select", "back"):
            footer, (x, y, right, bottom) = read_region(path, size, "benchmark-" + action)
            if (footer["fallback"] or footer["language"].casefold() != "en-us"
                    or footer["text"].casefold() != action or len(footer["lines"]) != 1
                    or footer["lines"][0]["text"].casefold() != action or len(footer["lines"][0]["words"]) != 1):
                return None
            word = footer["lines"][0]["words"][0]
            w, h = right - x, bottom - y
            if (word["text"].casefold() != action or not .48 * w < word["width"] <= w
                    or not .3 * h < word["height"] < .85 * h
                    or not 0 <= word["x"] <= w - word["width"] or not 0 <= word["y"] <= h - word["height"]):
                return None
    return JC2_BENCHMARK_ROWS[selected]


def just_cause_arrow(image, box):
    from PIL import ImageChops
    arrow = image.crop(box)
    r, g, b = arrow.convert("RGB").split()
    light = ImageChops.darker(r, ImageChops.darker(g, b))
    return sum(light.histogram()[170:]) / (arrow.width * arrow.height)


def just_cause_main_selection(path, size, menu, box, *, benchmark=False):
    """Check every row, the pointer and the cyan stripe before a single controller step."""
    from PIL import Image, ImageStat
    if menu["fallback"] or menu["language"].casefold() != "en-us":
        return None
    labels = ("benchmark", *JC2_BENCHMARK_ROWS) if benchmark else ("main menu", *JC2_MAIN_ROWS)
    rows = menu["lines"]
    if len(rows) != len(labels) or " ".join(menu["text"].casefold().split()) != " ".join(labels):
        return None
    for label, row in zip(labels, rows):
        if (row["text"].casefold() != label or [word["text"].casefold() for word in row["words"]] != label.split()
                or any(not (0 <= w["x"] < w["x"] + w["width"] <= box[2] - box[0]
                            and 0 <= w["y"] < w["y"] + w["height"] <= box[3] - box[1]) for w in row["words"])):
            return None
    first = [row["words"][0] for row in rows[1:]]
    centers = [box[1] + word["y"] + word["height"] / 2 for word in first]
    step = (centers[-1] - centers[0]) / (len(centers) - 1)
    left = box[0] + min(word["x"] for word in first)
    selected = None
    with Image.open(path) as image:
        if image.size != size:
            return None
        dx = step * (4 / 3 if just_cause_wide_panel(image, "benchmark" if benchmark else "menu") else 1)
        if (not .04 * size[1] < step < .05 * size[1] or left - dx < 0 or left + 9 * dx > size[0]
                or any(abs(center - centers[0] - i * step) > step * .14
                       or box[0] + first[i]["x"] - left > dx * .35 for i, center in enumerate(centers))):
            return None
        if benchmark:
            header = rows[0]["words"][0]
            header_y = box[1] + header["y"] + header["height"] / 2
            if (not .8 * step < centers[0] - header_y < 1.4 * step
                    or abs(box[0] + header["x"] - left) > .25 * dx
                    or any(abs(box[1] + word["y"] + word["height"] / 2 - center) > .18 * step
                           for row, center in zip(rows[1:], centers) for word in row["words"])):
                return None
        for index, y in enumerate(centers):
            white = just_cause_arrow(image, (left - .53 * dx, y - .24 * step, left - .025 * dx, y + .24 * step))
            # The menu's animated highlight can move its bright band toward
            # the row edge. Only expand within a row whose center is cyan.
            for radius in (.29, .40):
                stripe = image.crop((left + 6.3 * dx, y - radius * step, left + 8.5 * dx, y + radius * step))
                red, green, blue = ImageStat.Stat(stripe).mean[:3]
                cyan = min(green, blue) > max(75, red + 45)
                if cyan or benchmark or min(green, blue) <= red + 45:
                    break
            if white > .13 and cyan:
                if selected is not None:
                    return None
                selected = index
            elif white > .06 or cyan:
                return None
    return selected


def just_cause_selection(path, screen, size, read_region):
    """Require the exit prompt, a white pointer and its illuminated row to agree."""
    from PIL import Image, ImageStat
    if just_cause_exit_target(screen, size)[0] != "confirm":
        return None
    choices, box = read_region(path, size, "choices")
    rows = choices["lines"]
    if (choices["fallback"] or choices["language"].casefold() != "en-us"
            or " ".join(choices["text"].casefold().split()) != "yes no"
            or [row["text"].casefold() for row in rows] != ["yes", "no"]
            or any(len(row["words"]) != 1 for row in rows)):
        return None
    words = [row["words"][0] for row in rows]
    if ([word["text"].casefold() for word in words] != ["yes", "no"]
            or any(not (0 <= w["x"] < w["x"] + w["width"] <= box[2] - box[0]
                        and 0 <= w["y"] < w["y"] + w["height"] <= box[3] - box[1]) for w in words)):
        return None
    centers = [box[1] + word["y"] + word["height"] / 2 for word in words]
    step = centers[1] - centers[0]
    left = box[0] + min(word["x"] for word in words)
    with Image.open(path) as image:
        if image.size != size:
            return None
        dx = step * (4 / 3 if just_cause_wide_panel(image, "choices") else 1)
        if (not .03 * size[1] < step < .06 * size[1] or abs(words[0]["x"] - words[1]["x"]) > dx * .35
                or left - dx < 0 or left + dx * 5 > size[0]
                or centers[0] - step < 0 or centers[1] + step > size[1]):
            return None
        selected = None
        for index, y in enumerate(centers):
            white = just_cause_arrow(image, (left - .48 * dx, y - .22 * step, left - .02 * dx, y + .22 * step))
            stripe = image.crop((left + 2 * dx, y - .33 * step, left + 5 * dx, y + .33 * step))
            red, green, blue = ImageStat.Stat(stripe).mean[:3]
            if white > .16 and min(green, blue) > 75 and min(green, blue) > red - 35:
                opposite = words[1 - index]["text"].casefold()
                if re.search(r">\s*" + opposite + r"\b", screen["text"].casefold()) or selected is not None:
                    return None
                selected = words[index]["text"].casefold()
            elif white > .04 or red < max(green, blue) + 30:
                return None
    return selected


def batman_exit_selector(panel):
    """Recognize one white right-pointing arrow beside one row of the normalized dialog."""
    pixels = panel.load()
    selected = None
    for label, y in (("yes", 48), ("no", 138)):
        # The unselected word begins at x ~38. The margin to its left must be empty.
        if not any(pixels[x, row] >= 160 for row in range(y - 26, y + 27) for x in range(34)):
            continue
        if selected is not None:
            return None
        for offset, minimum, maximum in ((0, 35, 45), (-12, 22, 34), (12, 22, 34), (-23, 0, 13), (23, 0, 13)):
            span = [x for x in range(54) if pixels[x, y + offset] >= 160]
            if (not minimum <= len(span) <= maximum
                    or (span and span[-1] - span[0] + 1 != len(span))
                    or (minimum and not 4 <= span[0] <= 11)):
                return None
        selected = label
    return selected


def configure_batman(cfg, args, install, argv):
    from guard import _plain_path

    binary = Path(cfg["executable"]).parent
    root = Path(cfg["bridge_root"])
    app = _plain_path(binary / "steam_appid.txt", file=True)
    if app.read_text(encoding="ascii").strip() != "200260":
        raise ValueError("Batman AC local Steam application ID does not match")
    game = install / "BmGame"
    launcher = _plain_path(binary / "BmLauncher.exe", file=True)
    cfg["lock_files"].extend((str(app), str(launcher)))
    cfg["restore_wait_executables"] = [str(binary / name) for name in ("BatmanAC.com", "BmLauncher.exe")]
    log = _plain_path(root / "BatmanAC.log")
    if log.exists():
        raise FileExistsError("Batman requires a new benchmark evidence path")
    cfg["batman"] = dict(api=args.game.split("-")[1], log=str(log), complete=bool(getattr(args, "complete_benchmark", False)),
                         windowed=args.windowed, vsync_requested=False,
                         launcher=dict(path=str(launcher), sha256=runner.sha(launcher)))
    argv.append("-ABSLOG=" + str(log))
    for path in sorted((game / "Save").rglob("*")):
        if _plain_path(path).is_file():
            cfg["lock_files"].append(str(path))
    # Win32/lang.ini and pkadjustCity.ini are stock inputs, not player options.
    for name in ("lang.ini", "pkadjustCity.ini"):
        path = binary / name
        if path.is_file():
            cfg["lock_files"].append(str(path))
            cfg["restorable_files"] = [item for item in cfg["restorable_files"] if Path(item) != path]
    if args.scene != "benchmark":
        return
    default = _plain_path(game / "Config/DefaultGame.ini", file=True)
    routes = re.findall(rb'(?im)^\s*\.DebugLevelStarts=\(Name="FE_Benchmark",\s*LevelNames="start ([^"]+)"\)',
                        default.read_bytes())
    if routes != [BATMAN_ROUTE.encode("ascii")]:
        raise ValueError("Expected the original Arkham City FE_Benchmark route")
    for path in (default, game / "CookedPCConsole/BatEntry.upk", game / "CookedPCConsole/Benchmark_01.upk"):
        cfg["lock_files"].append(str(_plain_path(path, file=True)))
    # UE3 map URLs must immediately follow the EXE. The generic -BENCHMARK
    # flag instead enables fixed timestep simulation and distorts FPS.
    argv.insert(0, BATMAN_ROUTE)
    cfg["batman"]["route_sha256"] = runner.sha(default)
    if cfg["batman"]["complete"]:
        cfg["run_timeout"] += 130


def batman_missing_runtime(window):
    """Only a bound BmLauncher .NET dialog with this exact dependency and stack is closable."""
    if (window.get("title") != "Microsoft .NET Framework" or Path(window["path"]).name != "BmLauncher.exe"
            or not desktop.window_alive(window)):
        return False
    # The exception details live in a UI Automation pane. Do not export the
    # raw exception, enumerate other applications or press any dialog buttons.
    program = r"""
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName UIAutomationClient
$root = [Windows.Automation.AutomationElement]::FromHandle([IntPtr]$targetHwnd)
if ($null -eq $root -or $root.Current.ProcessId -ne $targetPid -or
    $root.Current.NativeWindowHandle -ne $targetHwnd -or $root.Current.Name -cne 'Microsoft .NET Framework') { exit 2 }
$panes = $root.FindAll([Windows.Automation.TreeScope]::Descendants,
    [Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::ControlTypeProperty,
                                             [Windows.Automation.ControlType]::Pane))
foreach ($pane in $panes) {
    if ($pane.Current.ProcessId -ne $targetPid) { continue }
    $content = @($pane.Current.Name)
    $pattern = $null
    if ($pane.TryGetCurrentPattern([Windows.Automation.ValuePattern]::Pattern, [ref]$pattern)) {
        $content += $pattern.Current.Value
    }
    if ($pane.TryGetCurrentPattern([Windows.Automation.TextPattern]::Pattern, [ref]$pattern)) {
        $content += $pattern.DocumentRange.GetText(8192)
    }
    foreach ($text in $content) {
        if ($text -and $text.Contains('System.IO.FileNotFoundException') -and
            $text.Contains('Microsoft.DirectX.Direct3D, Version=1.0.2902.0, Culture=neutral, PublicKeyToken=31bf3856ad364e35') -and
            $text.Contains('BmLauncher.Settings.DetermineDefaultSystemSettings()') -and
            $text.Contains('BmLauncher.Settings.StaticInitialise(IniFile iniFile, IniFile iniEng, IniFile iniInst, SystemInfo sysInfo,')) {
            [Console]::Write('matched')
            exit 0
        }
    }
}
exit 1
"""
    shell = Path(os.environ["WINDIR"]) / "System32/WindowsPowerShell/v1.0/powershell.exe"
    command = f'$targetHwnd={window["hwnd"]:d}; $targetPid={window["pid"]:d};\n' + program
    probe = subprocess.run([str(shell), "-NoProfile", "-NonInteractive", "-Command", command],
                           capture_output=True, timeout=5, creationflags=subprocess.CREATE_NO_WINDOW)
    return probe.returncode == 0 and probe.stdout == b"matched" and desktop.window_alive(window)


def close_batman_launcher(launcher, parent, out, *, preset=None):
    """Close only an owned setup window or the renderer's verified redirect."""
    expected = Path(launcher["path"])
    owner = parent["identity"]
    rows = runner.process_inventory(expected)
    if not rows:
        return False
    if (len(rows) != 1 or rows[0].get("ParentProcessId") != owner["pid"]
            or Path(rows[0].get("ExecutablePath") or "") != expected
            or (preset is None and expected != Path(owner["path"]).with_name("BmLauncher.exe"))
            or (preset is not None and (preset.pid != rows[0]["ProcessId"] or owner["pid"] != os.getpid()))
            or runner.sha(expected) != launcher["sha256"]):
        raise RuntimeError("Unrelated or ambiguous Batman launcher; no window action")
    pid = rows[0]["ProcessId"]
    handle = int(preset._handle) if preset is not None else desktop.k.OpenProcess(desktop.QUERY_SYNC, False, pid)
    if not handle:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        row, metrics = runner.steam_launch_parent(pid)
        image = desktop._path(handle)
        earliest = parent["requested"] if preset is not None else owner["created"]
        latest = FILETIME_EPOCH + time.time_ns() // 100 if preset is not None else parent["exited"]
        if (not row or not metrics or row.get("ProcessId") != pid or row.get("ParentProcessId") != owner["pid"]
                or Path(row.get("ExecutablePath") or "") != expected or not image or Path(image) != expected
                or not owner["created"] <= earliest <= metrics["created"] <= latest):
            raise RuntimeError("Batman launcher parent, path or creation time did not match")
        child = dict(pid=pid, created=metrics["created"], path=image, hwnd=0)
        deadline = time.monotonic() + 12
        dismissed = None
        while time.monotonic() < deadline:
            if not desktop._same_handle(handle, child):
                raise RuntimeError("Batman launcher handle changed before close")
            windows = bound_windows(child)
            dialogs = [w for w in windows if w["title"] == "Microsoft .NET Framework"]
            if dialogs:
                if len(dialogs) != 1 or (dismissed and dialogs[0] != dismissed):
                    raise RuntimeError("Ambiguous Batman .NET error; no window action")
                if not dismissed:
                    dialog = dialogs[0]
                    if (not batman_missing_runtime(dialog) or not desktop._same_handle(handle, dialog)
                            or dialog not in bound_windows(child)):
                        raise RuntimeError("Unrecognized Batman .NET error; no window action")
                    runner.dump(out / "redirect-dialog-bound.json", dict(parent=parent, child=dialog,
                                parent_pid=owner["pid"], sha256=launcher["sha256"], method="WM_CLOSE",
                                reason="BmLauncher.DetermineDefaultSystemSettings.Microsoft.DirectX.Direct3D.1.0.2902.0"))
                    desktop.close(dialog)
                    dismissed = dialog
                time.sleep(.2)
                continue
            matches = [w for w in windows if w["title"] == "Batman Launcher"]
            if len(matches) > 1:
                raise RuntimeError("Ambiguous Batman launcher window")
            if matches:
                child.update(matches[0])
                break
            time.sleep(.2)
        if not child["hwnd"] or not desktop.window_alive(child) or not desktop._same_handle(handle, child):
            raise RuntimeError("No verified Batman launcher window")
        runner.dump(out / "launcher-bound.json", dict(parent=parent, child=child, parent_pid=owner["pid"],
                                                       sha256=launcher["sha256"]))
        desktop.close(child)
        if not desktop._wait_exit(handle, 15000):
            raise TimeoutError("Owned Batman launcher did not close; no forced launcher termination")
        created, exited, _, _ = desktop._process_times(handle)
        if created != child["created"] or exited < created:
            raise RuntimeError("Batman launcher exit did not match the held handle")
        runner.dump(out / "launcher-exit.json", dict(method="WM_CLOSE", window=child, exited=exited,
                                                      exit_code=_winapi.GetExitCodeProcess(handle)))
        return True
    finally:
        if preset is None:
            desktop.k.CloseHandle(handle)


def batman_section(path, section):
    # UE3 permits duplicate keys, array operations and comments. Only use the
    # scalar settings a stock launcher writes, never copy an entire game INI.
    active = False
    values = {}
    for line in path.read_bytes().decode("latin1").splitlines():
        line = line.strip()
        if line.startswith("["):
            active = line == "[" + section + "]"
        elif active and re.fullmatch(r"[A-Za-z][A-Za-z0-9]*=[\w.\\ \-]+", line, re.ASCII):
            key, value = line.split("=", 1)
            values[key] = value
    return values


def batman_engine_defaults(cfg):
    from guard import _plain_path

    install = Path(cfg["install"])
    folder = install / "BmGame/Config"
    base = _plain_path(install / "Engine/Config/BaseEngine.ini", file=True)
    default = _plain_path(folder / "DefaultEngine.ini", file=True)
    launcher = _plain_path(folder / "Launcher.ini", file=True)
    cfg["lock_files"].extend(str(p) for p in (base, default, launcher) if str(p) not in cfg["lock_files"])
    settings = batman_section(base, "SystemSettings") | batman_section(default, "SystemSettings")
    app = batman_section(launcher, "Launcher.Settings")
    # The launcher uses this version in [SystemSettings] to recognize
    # initialized user files. The engine's [IniVersion] timestamp list differs.
    if (app.get("IniVersion") != "6.9" or app.get("UserConfigPath", "").strip("\\").replace("\\", "/")
            != PROFILES["batman-dx9"]["documents_dir"] + "/Config"):
        raise ValueError("Unexpected Batman launcher version or configuration location")
    preset = batman_section(launcher, "SystemSettings_VeryHigh")
    details = batman_section(launcher, "DetailSettings_VeryHigh")
    if settings.get("DetailMode") != "2" or details.get("DetailMode") != settings["DetailMode"]:
        raise ValueError("Unexpected Batman stock detail level")
    # Preserve engine defaults for the matching detail level. EffectsLevel
    # exists only in the launcher. Do not replace native MSAA/shadow settings.
    fields = ("Fullscreen", "UseVsync", "AllowD3D10", "AllowD3D11", "ResX", "ResY", "MultisampleMode",
              "DynamicLights", "LensFlares", "bAllowLightShafts", "DynamicShadows", "MotionBlur", "Distortion",
              "Reflections", "AmbientOcclusion", "DetailMode", "MaxShadowResolution", "TessellationAdaptivePixelsPerTriangle")
    system = {key: settings[key] for key in fields}
    display = cfg.get("display_request", {})
    if display.get("width"):
        system.update(ResX=str(display["width"]), ResY=str(display["height"]))
    if display.get("mode"):
        system["Fullscreen"] = str(display["mode"] == "fullscreen")
    plan = cfg["batman"]
    system.update(UseVsync=str(plan["vsync_requested"]), AllowD3D10="False", AllowD3D11=str(plan["api"] == "dx11"),
                  IniVersion=app["IniVersion"], EffectsLevel=preset["EffectsLevel"])
    if plan["api"] == "dx9":
        system["TessellationAdaptivePixelsPerTriangle"] = "0"
    return {"SystemSettings": system,
            "Engine.Engine": {"PhysXLevel": batman_section(launcher, "Engine.Engine")["PhysXLevel"]},
            "DevOptions.Shaders": {"bAllowMultiThreadedShaderCompile":
                batman_section(launcher, "DevOptions.Shaders")["bAllowMultiThreadedShaderCompile"]}}


def batman_seed(source, engine=None):
    # The stock first section redirects to the matching Default*.ini. Never
    # copy optional game settings or bytes from a previous launcher run.
    if source.name not in ("UserEngine.ini", "UserInput.ini", "UserGame.ini"):
        raise ValueError("Unexpected Batman configuration template")
    lines = source.read_bytes().splitlines()[:2]
    if lines != [b"[Configuration]", rb"BasedOn=..\BmGame\Config\Default" + source.name[4:].encode("ascii")]:
        raise ValueError("Unrecognized Batman configuration template")
    data = b"\r\n".join(lines) + b"\r\n\r\n"
    if engine:
        for section, fields in engine.items():
            data += ("[" + section + "]\r\n" + "".join(f"{key}={value}\r\n" for key, value in fields.items())
                     + "\r\n").encode("ascii")
    return data


def batman_settings(cfg, documents):
    from guard import _plain_path

    # -NOINI is a request, not proof that this shipping build will honor it.
    # Existing INIs and saves stay locked. Only register explicit first-run paths.
    names = ("UserEngine", "UserInput", "UserGame", "BmEngine", "BmGame", "BmInput",
             "BmUI", "BmLightmass", "BmCompat", "BmControls", "BmCamera")
    paths = [documents / "Config" / (name + ".ini") for name in names]
    absent = [path for path in paths if not _plain_path(path).exists()]
    cfg["batman"]["absent_settings"] = list(map(str, absent))
    seeds = cfg["batman"]["seeds"] = {}
    cfg["batman"]["config_directory_present"] = (documents / "Config").is_dir()
    # Leave existing and partial user profiles intact, even when another
    # member of the three-file set has never been created.
    user_files = [path for path in absent if path.name.startswith("User")]
    if len(user_files) != 3:
        return
    engine = batman_engine_defaults(cfg)
    for path in user_files:
        source = _plain_path(Path(cfg["install"]) / "BmGame/Config" / path.name, file=True)
        base = _plain_path(source.with_name("Default" + source.name[4:]), file=True)
        cfg["lock_files"].extend(str(p) for p in (source, base) if str(p) not in cfg["lock_files"])
        sections = engine if path.name == "UserEngine.ini" else None
        data = batman_seed(source, sections)
        seeds[str(path)] = dict(template=str(source), sha256=hashlib.sha256(data).hexdigest(), sections=sections)


def batman_file_info(handle):
    import guard

    info = guard._FileInfo()
    if not guard._kernel.GetFileInformationByHandle(handle, ctypes.byref(info)):
        raise ctypes.WinError(ctypes.get_last_error())
    return dict(identity=[info.volume, info.index_high, info.index_low],
                created=info.created.dwHighDateTime << 32 | info.created.dwLowDateTime,
                written=info.written.dwHighDateTime << 32 | info.written.dwLowDateTime)


def stage_batman_seed(path, spec):
    import guard

    source = Path(spec["template"])
    data = batman_seed(source, spec["sections"])
    if source.name != path.name or hashlib.sha256(data).hexdigest() != spec["sha256"]:
        raise RuntimeError("Batman first-run template changed before launch")
    guard._plain_path(path.parent).mkdir(parents=True, exist_ok=True)
    handle = guard._config_handle(path, guard.GENERIC_WRITE | guard.GENERIC_READ, guard.CREATE_NEW)
    try:
        count = ctypes.wintypes.DWORD()
        if (not guard._kernel.WriteFile(handle, data, len(data), ctypes.byref(count), None)
                or count.value != len(data) or not guard._kernel.FlushFileBuffers(handle)):
            raise OSError("Could not stage Batman first-run settings")
        original = batman_file_info(handle)
    finally:
        guard._kernel.CloseHandle(handle)
    handle, identity = guard._open_reader(path)
    try:
        if list(identity) != original["identity"] or guard._stream(handle) != (spec["sha256"], len(data)):
            raise RuntimeError("Batman configuration changed during staging")
        return dict(sha256=spec["sha256"]) | batman_file_info(handle)
    finally:
        # BmLauncher opens its generated profiles for writing with exclusive
        # sharing. Existing player files remain under ProtectedFiles throughout.
        guard._kernel.CloseHandle(handle)


def check_batman_file(previous, current, intervals):
    """Accept only an unchanged checkpoint or a write in an owned process lifetime."""
    def during(value):
        return any(start <= value <= end for start, end in intervals)

    if previous:
        if any(current[k] != previous[k] for k in ("identity", "created")):
            raise RuntimeError("Batman configuration identity changed; retaining current file")
        if current["written"] == previous["written"] and current["sha256"] == previous["sha256"]:
            return
        if current["written"] <= previous["written"]:
            raise RuntimeError("Unattributed Batman configuration timestamp or digest")
    elif not during(current["created"]):
        raise RuntimeError("Unattributed Batman configuration creation")
    if current["written"] < current["created"] or not during(current["written"]):
        raise RuntimeError("Unattributed Batman configuration write")


def validate_batman_worker(grant, parent):
    root = grant["worker_root"]
    actual = parent["identity"]
    if (parent["worker_root"] != root or not root["path"] or Path(root["path"]) != Path(sys.executable)
            or root["pid"] != grant["process_id"] or root["pid"] != grant["requested_pid"]
            or not 0 < root["created"] <= actual["created"] <= parent["requested"]
            or Path(actual["path"]) not in (Path(sys.executable), Path(sys._base_executable))):
        raise RuntimeError("Batman worker image or creation time changed")
    if actual["pid"] == root["pid"]:
        if actual != root or parent["worker_parent_pid"] != grant["caller_pid"]:
            raise RuntimeError("Batman direct worker does not match the original process handle")
    elif parent["worker_parent_pid"] != root["pid"]:
        raise RuntimeError("Batman worker is not the venv redirector's direct child")


def batman_worker_identity(out):
    grant = json.loads((out / "foreground-grant.json").read_text(encoding="utf-8"))
    pid = os.getpid()
    metrics, path = desktop.process_metrics(pid), desktop.process_path(pid)
    if (not metrics or not path or not desktop.same_process(grant["worker_root"])
            or not runner.acceptance_owner_is_parent(grant["caller_pid"])):
        raise RuntimeError("Batman worker parent chain could not be verified before setup")
    parent = dict(identity=dict(pid=pid, created=metrics["created"], path=path),
                  worker_root=grant["worker_root"], worker_parent_pid=os.getppid(),
                  requested=FILETIME_EPOCH + time.time_ns() // 100)
    validate_batman_worker(grant, parent)
    return parent


def batman_preset_interval(cfg, out):
    directory = out / "batman-preset"
    binding = json.loads((directory / "launcher-bound.json").read_text(encoding="utf-8"))
    end = json.loads((directory / "launcher-exit.json").read_text(encoding="utf-8"))
    parent = json.loads((directory / "start.json").read_text(encoding="utf-8"))
    grant = json.loads((out / "foreground-grant.json").read_text(encoding="utf-8"))
    validate_batman_worker(grant, parent)
    launcher = cfg["batman"]["launcher"]
    window = binding["child"]
    if (binding["parent"] != parent or binding["parent_pid"] != parent["identity"]["pid"]
            or binding["sha256"] != launcher["sha256"]
            or window != end["window"] or Path(window["path"]) != Path(launcher["path"])
            or window["title"] != "Batman Launcher" or end["method"] != "WM_CLOSE"
            or not parent["identity"]["created"] <= parent["requested"] <= window["created"] <= end["exited"]):
        raise RuntimeError("Batman settings launcher ownership changed")
    return window["created"], end["exited"]


def batman_checkpoint(cfg, previous, *, directory=None, intervals=()):
    """Snapshot only newly generated INIs on D: through verified exclusive handles."""
    import guard

    if directory:
        directory.mkdir()
    snapshot = {}
    for name in cfg["batman"]["absent_settings"]:
        path = guard._plain_path(name)
        if not path.exists():
            if name in previous:
                raise RuntimeError("Batman configuration disappeared before launch")
            continue
        handle = guard._config_handle(path, guard.GENERIC_READ, guard.OPEN_EXISTING)
        try:
            data = io.BytesIO()
            digest, size = guard._stream(handle, data)
            details = batman_file_info(handle) | dict(sha256=digest, size=size)
            check_batman_file(previous.get(name), details, intervals)
            if directory:
                backup = directory / path.name
                with backup.open("xb") as stream:
                    stream.write(data.getbuffer())
                    stream.flush()
                    os.fsync(stream.fileno())
                if runner.sha(backup) != digest:
                    raise RuntimeError("Batman launcher checkpoint backup hash mismatch")
                keys = re.findall(rb"(?m)^([A-Za-z][A-Za-z0-9_.]*)\s*=", data.getvalue())
                details["fields"] = sorted({key.decode("ascii") for key in keys})
            snapshot[name] = details
        finally:
            guard._kernel.CloseHandle(handle)
    if directory:
        runner.dump(directory / "settings.json", snapshot)
    return snapshot


def prepare_batman_launcher(cfg, out, env):
    directory = out / "batman-preset"
    directory.mkdir()  # exactly one setup attempt within this protected run
    plan = cfg["batman"]
    launcher = plan["launcher"]
    expected = Path(cfg["executable"]).with_name("BmLauncher.exe")
    seeds = json.loads((out / "batman-settings/seed.json").read_text(encoding="utf-8"))
    if (Path(launcher["path"]) != expected or runner.sha(expected) != launcher["sha256"]
            or set(seeds) != set(plan["seeds"]) or len(seeds) != 3
            or any(seeds[name]["sha256"] != spec["sha256"] for name, spec in plan["seeds"].items())):
        raise RuntimeError("Batman launcher inputs changed after staging")
    batman_checkpoint(cfg, seeds)
    parent = batman_worker_identity(out)
    runner.dump(directory / "start.json", parent)
    child = subprocess.Popen([str(expected)], cwd=expected.parent, env=env, creationflags=subprocess.CREATE_NO_WINDOW)
    if not close_batman_launcher(launcher, parent, directory, preset=child):
        raise RuntimeError("Batman settings launcher exited before it could be verified")
    interval = batman_preset_interval(cfg, out)
    snapshot = batman_checkpoint(cfg, seeds, directory=directory / "after", intervals=[interval])
    if (child.wait(timeout=1) != 0 or (directory / "redirect-dialog-bound.json").exists()
            or any(runner.process_inventory(path) for path in (cfg["executable"], *cfg["restore_wait_executables"]))):
        raise RuntimeError("Batman launcher did not complete a clean configuration pass")
    if not any(snapshot[name]["sha256"] != seed["sha256"] for name, seed in seeds.items()):
        raise RuntimeError("Batman launcher produced no new settings")
    batman_checkpoint(cfg, snapshot)


@contextmanager
def protected_batman_settings(cfg, out, before_restore):
    import guard

    paths = cfg["batman"]["absent_settings"]
    seeds = cfg["batman"]["seeds"]
    staged = {}

    intervals = []

    def confirm_exit():
        before_restore()
        preset = out / "batman-preset"
        if (preset / "launcher-exit.json").is_file():
            period = batman_preset_interval(cfg, out)
            checkpoint = preset / "after/settings.json"
            if checkpoint.is_file():
                verified = json.loads(checkpoint.read_text(encoding="utf-8"))
                if not set(staged) <= set(verified) <= set(paths):
                    raise RuntimeError("Invalid Batman checkpoint inventory")
                for name, info in verified.items():
                    check_batman_file(staged.get(name), info, [period])
                    if runner.sha(checkpoint.parent / Path(name).name) != info["sha256"]:
                        raise RuntimeError("Batman launcher backup changed")
                staged.update(verified)
            else:
                intervals.append(period)
        if not (out / "steam-direct-exit.json").is_file():
            return
        receipt = json.loads((out / "steam-direct-exit.json").read_text(encoding="utf-8"))
        owner = json.loads((out / "owned-process.json").read_text(encoding="utf-8"))
        if owner != receipt["identity"] or Path(owner["path"]) != Path(cfg["executable"]):
            raise RuntimeError("Batman game receipt mismatch")
        intervals.append((owner["created"], receipt["exited"]))
        if (out / "launcher-exit.json").is_file():
            binding = json.loads((out / "launcher-bound.json").read_text(encoding="utf-8"))
            end = json.loads((out / "launcher-exit.json").read_text(encoding="utf-8"))
            launcher = cfg["batman"]["launcher"]
            if (binding["parent"] == receipt and binding["parent_pid"] == owner["pid"]
                    and binding["sha256"] == launcher["sha256"] and binding["child"] == end["window"]
                    and Path(end["window"]["path"]) == Path(launcher["path"])
                    and owner["created"] <= end["window"]["created"] <= receipt["exited"] <= end["exited"]):
                intervals.append((end["window"]["created"], end["exited"]))

    def verify_held(entry, record, handle):
        name = entry["path"]
        if entry["status"] != "absent" or (name in seeds and name not in staged and handle is not None):
            raise RuntimeError("Unexpected Batman configuration; retaining current file")
        if handle is None:
            if name in staged:
                raise RuntimeError("Batman configuration disappeared after staging")
            return
        info = batman_file_info(handle) | dict(sha256=record["observed_sha256"])
        check_batman_file(staged.get(name), info, intervals)

    directory = out / "batman-settings"
    with guard.restorable_settings(paths, directory, before_restore=confirm_exit, verify_held=verify_held):
        if any(Path(path).exists() for path in paths):
            raise RuntimeError("Batman first-run configuration appeared before launch")
        for path in paths:
            if path in seeds:
                staged[path] = stage_batman_seed(Path(path), seeds[path])
                runner.dump(directory / "seed.json", staged)
        yield


def portal_profile(cfg):
    with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Valve\Steam\ActiveProcess") as key:
        account = winreg.QueryValueEx(key, "ActiveUser")[0]
    if type(account) is not int or not 0 < account < 2 ** 32:
        return None
    return Path(cfg["steam"]).parent / "userdata" / str(account) / "620/remote/cfg/config.cfg"


def configure_crysis(cfg, install, x64):
    import bridge_deploy
    from guard import _plain_path

    if x64:
        stub = _plain_path(Path(cfg["executable"]).with_name("Crysis.exe"), file=True)
        bridge_deploy._check_image(stub, x86=True, dll=False)
        cfg["crysis_launcher"] = dict(path=str(stub), sha256=runner.sha(stub))
        cfg["lock_files"].append(str(stub))
    logs = [_plain_path(install / name) for name in ("Game.log", "AILog.log", "AISignals.csv")]
    history = _plain_path(install / "LogBackups")
    prior = [str(_plain_path(p, file=True)) for p in sorted(history.glob("*.log"))]
    cfg["lock_files"].extend(prior)
    # The engine derives the next rotation's name from the *old* log header.
    # Never glob-delete or replace historical backups.
    rotation = None
    if logs[0].is_file():
        with logs[0].open("rb") as stream:
            match = re.match(rb'BackupNameAttachment="( Build\(\d+\) Date\(\d{1,2} [a-zA-Z]{3} \d{4}\)'
                             rb' Time\(\d\d \d\d \d\d\))"', stream.readline(256))
        if match:
            target = _plain_path(history / ("Game" + match[1].decode("ascii") + ".log"))
            if not target.exists():
                rotation = str(target)
    cfg["crysis_logs"] = dict(files=list(map(str, logs)), prior=prior, rotation=rotation)


@contextmanager
def protected_crysis_logs(cfg, out, before_restore):
    import guard

    plan = cfg["crysis_logs"]
    directory = out / "crysis-logs"
    history = Path(cfg["install"]) / "LogBackups"
    original = Path(plan["files"][0])
    rotation = Path(plan["rotation"]) if plan["rotation"] else None
    paths = list(map(Path, plan["files"])) + ([rotation] if rotation else [])
    verified = {}

    def verify_changes():
        before_restore()
        entries = {Path(row["path"]): row for row in json.loads((directory / "before.json").read_text())}
        additions = sorted(str(path) for path in history.glob("*.log") if str(path) not in plan["prior"])
        runner.dump(directory / "rotation.json", dict(expected=plan["rotation"], added=additions))
        receipt = out / "steam-direct-exit.json"
        exit_info = json.loads(receipt.read_text(encoding="utf-8")) if receipt.is_file() else {}
        owner = exit_info.get("identity", {})
        for path, entry in entries.items():
            if not guard._plain_path(path).exists():
                if entry["status"] == "existing":
                    raise RuntimeError("Original Crysis log removed outside expected write path")
                verified[path] = (None, None, None)
                continue
            reader, identity = guard._open_reader(path)
            try:
                info = path.stat()
                digest, _ = guard._stream(reader)
                verified[path] = (identity, digest, info.st_mtime_ns)
            finally:
                guard._kernel.CloseHandle(reader)
            if digest == entry.get("sha256") and info.st_mtime_ns == entry.get("mtime_ns"):
                continue
            if (not owner or Path(owner["path"]) != Path(cfg["executable"])
                    or owner != json.loads((out / "owned-process.json").read_text(encoding="utf-8"))
                    or info.st_nlink != 1):
                raise RuntimeError("Cannot attribute changed Crysis logs to the owned game")
            start, end = owner["created"], exit_info["exited"]
            if path == rotation:
                if (entry["status"] != "absent" or digest != entries[original].get("sha256")
                        or info.st_mtime_ns != entries[original].get("mtime_ns")
                        or not start <= info.st_birthtime_ns // 100 + FILETIME_EPOCH <= end):
                    raise RuntimeError("Ambiguous Crysis log rotation; retaining file")
            elif (not start <= info.st_mtime_ns // 100 + FILETIME_EPOCH <= end
                  or (entry["status"] == "existing" and [info.st_dev, info.st_ino] != entry["identity"])
                  or (entry["status"] == "absent" and not start <= info.st_birthtime_ns // 100 + FILETIME_EPOCH <= end)):
                raise RuntimeError("Crysis log changed outside the verified game lifetime")
            elif path == original and digest != entry.get("sha256"):
                with path.open("rb") as stream:
                    if not stream.readline(256).startswith(b'BackupNameAttachment=" Build('):
                        raise RuntimeError("Unrecognized Crysis game log; retaining file")

    def verify_held(entry, record, handle):
        identity = None
        if handle is not None:
            info = guard._FileInfo()
            if not guard._kernel.GetFileInformationByHandle(handle, ctypes.byref(info)):
                raise ctypes.WinError(ctypes.get_last_error())
            identity = (info.volume, info.index_high, info.index_low)
        observed = (identity, record["observed_sha256"], record.get("observed_mtime_ns"))
        if verified[Path(entry["path"])] != observed:
            raise RuntimeError("Crysis log changed after attribution; retaining the current version")

    with guard.restorable_settings(paths, directory, before_restore=verify_changes, verify_held=verify_held):
        if rotation and rotation.exists():
            raise RuntimeError("Crysis rotation target appeared before launch")
        yield


def carrier_output_order(source, output):
    """Diagnostic snapshot only. Do not query or record information about other windows."""
    pair = []

    @ctypes.WINFUNCTYPE(desktop.W.BOOL, desktop.W.HWND, desktop.W.LPARAM)
    def visit(hwnd, _):
        if hwnd in (source, output):
            pair.append(hwnd)
        return len(pair) < 2

    desktop.u.EnumWindows(visit, 0)
    if pair == [source, output]:
        return "source_above_output"
    if pair == [output, source]:
        return "output_above_source"
    return "unresolved"


PORTAL_NO_MSAA_ARGS = ("+mat_antialias", "1", "+mat_aaquality", "0")
PORTAL_LASER_ARGS = ("+save_disable", "1", "+sv_autosave", "0", "+save_screenshot", "0",
                     "+map", "sp_a2_laser_intro")
PORTAL_PAUSE_ROWS = ("返回游戏", "保存游戏", "读取最近一次的存档", "选项", "退出到主菜单")
PORTAL_MAIN_ROWS = ("进行单人游戏", "进行双人合作", "社区实验室", "选项", "附加内容", "退出")


def verify_portal_leave_scope(cfg, out):
    """The confirmation discards progress. It applies only to our direct, save-disabled map launch."""
    args = cfg["steam_args"]
    pending = json.loads((out / "startup-pending.json").read_text(encoding="utf-8"))
    level = Path(cfg["install"]) / "portal2/maps/sp_a2_laser_intro.bsp"
    first = next((i for i, arg in enumerate(args) if arg.startswith("+")), len(args))
    commands = tuple(args[first:])
    protected = commands == PORTAL_LASER_ARGS or (
        cfg["game"] == "portal2" and commands == PORTAL_NO_MSAA_ARGS + PORTAL_LASER_ARGS)
    if (cfg["steam_scene"] != "laser-intro" or pending.get("direct_child") is not True
            or pending.get("command") != [cfg["executable"], *args] or not protected
            or Path(cfg["portal_map"]["path"]) != level or runner.sha(level) != cfg["portal_map"]["sha256"]):
        raise RuntimeError("Portal 2 leave request is outside the protected map launch")
    verify_portal_configs(cfg, out, for_pause=True)


def portal_region_ocr(path, size, out, read, name, box, *, contrast=False):
    """Read a small label in the original protected client image, without taking a second frame."""
    import guard
    from PIL import Image, ImageOps

    work = guard._plain_path(out / runner.output_lifecycle.CAPTURE_WORK / "portal2")
    work.mkdir(parents=True, exist_ok=True)
    prompt = work / (path.stem + "-" + name + ".png")
    with Image.open(path) as image:
        if image.size != size:
            raise RuntimeError("Portal 2 client size differs from its receipt")
        region = image.crop(box).convert("L")
        with prompt.open("xb") as output:
            (ImageOps.autocontrast(region) if contrast else region).save(output, "PNG")
    return read(prompt)


def portal_leave_target(path, screen, size, out, read):
    """Require both the discard warning and the two distinct button labels in this exact frame."""
    labels = ["".join(line["text"].split()) for line in screen["lines"]]
    # The information icon beside the warning can be read as a closing parenthesis.
    if (len(labels) != 3 or labels[0] not in ("PORTAL", "PORTAL2")
            or labels[1] != "是否确定要离开此游戏？"
            or labels[2].removeprefix("）") != "任何未保存的进度都将丢失。"
            or "".join(screen["text"].split()) != "".join(labels)):
        return None
    width, height = size
    for row, (lo, hi) in zip(screen["lines"][1:], ((.53, .63), (.69, .80))):
        words = row["words"]
        if ("".join(word["text"] for word in words) != "".join(row["text"].split())
                or any(not (.11 * width < w["x"] < w["x"] + w["width"] < .46 * width
                            and lo * height < w["y"] < w["y"] + w["height"] < hi * height) for w in words)):
            return None
    return portal_dialog_buttons(path, size, out, read)


def portal_info_symbol(path, size):
    """Verify the dark dot and stem of the dialog's information icon against the gap and sides."""
    from PIL import Image, ImageStat

    width, height = size
    with Image.open(path) as image:
        if image.size != size:
            return False

        def lightness(left, top, right, bottom):
            region = image.crop((round(left * width), round(top * height),
                                 round(right * width), round(bottom * height)))
            return ImageStat.Stat(region.convert("L")).mean[0] if region.width and region.height else 0

        ink = max(lightness(.145, .722, .149, .728), lightness(.145, .739, .149, .759))
        background = min(lightness(.145, .733, .149, .736), lightness(.137, .721, .141, .759),
                         lightness(.153, .721, .157, .759))
        return background - ink > 80


def portal_exit_target(path, screen, size, out, read):
    """Only accept the application exit dialog after selecting Exit on the main menu."""
    width, height = size
    lines = screen["lines"]
    labels = ["".join(row["text"].split()) for row in lines]
    if (len(labels) < 3 or labels[0] not in ("PORTAL", "PORTAL2") or labels[1] != "PORTAL2"
            or "".join(screen["text"].split()) != "".join(labels)):
        return None
    # Full-frame OCR may also report the two buttons, with deskewed boxes.
    # Require the complete pair and still read the original crop for the target.
    if labels[-2:] == ["退出", "取消"]:
        if not portal_button_words(lines[-2:], width, 0, .86 * height, .92 * height):
            return None
        lines = lines[:-2]
    question = []
    icon_marks = set()
    for i, row in enumerate(lines):
        if "".join("".join(w["text"].split()) for w in row["words"]) != labels[i]:
            return None
        for w in row["words"]:
            x, y = w["x"], w["y"]
            right, bottom = x + w["width"], y + w["height"]
            if i < 2:
                lo, hi = (.07, .20) if i == 0 else (.53, .63)
                if not (.10 * width < x < right < .33 * width and lo * height < y < bottom < hi * height):
                    return None
            elif (.14 * width < x < right < .165 * width and .715 * height < y < bottom < .77 * height
                  and len(w["text"]) == 1 and right - x < .008 * width):
                # OCR can include the upper curve in a bracket-shaped right rim.
                # The dot and stem still have to match in the original image.
                mark = "stem" if right < .151 * width else "rim" if x > .155 * width else None
                if y <= .72 * height and not (mark == "rim" and w["text"] == "〕" and bottom > .74 * height):
                    return None
                if not mark or mark in icon_marks:
                    return None
                icon_marks.add(mark)
            elif .174 * width < x < right < .48 * width and .702 * height < y < bottom < .8 * height:
                question.append(w)
            else:
                return None
    expected = "是否确定要离开？"
    if ("".join(w["text"] for w in question).replace("?", "？") != expected
            or any(a["x"] >= b["x"] for a, b in zip(question, question[1:]))
            or (icon_marks and not portal_info_symbol(path, size))):
        return None
    box = round(.174 * width), round(.702 * height), round(.48 * width), round(.8 * height)
    prompt = portal_region_ocr(path, size, out, read, "question", box)
    if (len(prompt["lines"]) != 1 or "".join(prompt["text"].split()).replace("?", "？") != expected
            or "".join(prompt["lines"][0]["text"].split()).replace("?", "？") != expected):
        return None
    return portal_dialog_buttons(path, size, out, read, contrast=True)


def portal_button_words(lines, width, offset_x, top, bottom):
    for row, (lo, hi) in zip(lines, ((.12, .17), (.19, .24))):
        words = row["words"]
        if ([w["text"] for w in words] != list("".join(row["text"].split()))
                or words[0]["x"] >= words[1]["x"]
                or any(not (lo * width < offset_x + w["x"] < offset_x + w["x"] + w["width"] < hi * width
                            and top <= w["y"] < w["y"] + w["height"] <= bottom) for w in words)):
            return False
    return True


def portal_dialog_buttons(path, size, out, read, *, contrast=False):
    width, height = size
    # Always derive the click from the observed exit word boxes in the original pixels.
    box = round(.112 * width), round(.86 * height), round(.248 * width), round(.909 * height)
    choices = portal_region_ocr(path, size, out, read, "choices", box, contrast=contrast)
    lines = choices["lines"]
    if (["".join(line["text"].split()) for line in lines] != ["退出", "取消"]
            or "".join(choices["text"].split()) != "退出取消"
            or not portal_button_words(lines, width, box[0], 0, box[3] - box[1])):
        return None
    first, last = lines[0]["words"]
    return (box[0] + round((first["x"] + last["x"] + last["width"]) / 2),
            box[1] + round((first["y"] + last["y"] + (first["height"] + last["height"]) / 2) / 2))


def portal_main_selection(image, centers, right, step, boxes):
    """Require one white label and a contrasting full-width highlight on that same row."""
    from PIL import Image

    bright = []
    for index, box in enumerate(boxes):
        row = image.crop(box).convert("L")
        white = sum(row.histogram()[185:]) / (row.width * row.height)
        if white > .06:
            bright.append(index)
        elif white > .015:
            return None
    if len(bright) != 1:
        return None
    index = bright[0]
    y = centers[index]
    # OCR deskew can put a background sample inside the selected band. Align
    # to the actual white strokes of the already identified label first.
    left, _, end, _ = boxes[index]
    top = round(y - .55 * step)
    glyphs = image.crop((left, top, end, round(y + .55 * step))).convert("L").point(
        lambda value: 255 if value >= 185 else 0)
    coverage = glyphs.resize((1, glyphs.height), Image.Resampling.BOX).tobytes()
    ink = [top + i for i, v in enumerate(coverage) if v > 10]
    if not ink or not .35 * step < ink[-1] - ink[0] < .68 * step:
        return None
    center = (ink[0] + ink[-1]) / 2
    if abs(center - y) > .23 * step:
        return None

    # The menu plays a moving background. Require the same complete band in
    # two separated strips, measuring local contrast on both sides of each.
    top, bottom = round(center - .7 * step), round(center + .7 * step)
    edge = max(1, round(step * .08))
    bands = []
    for offset in (.5, 2.5):
        x = round(right + offset * step)
        strip = image.crop((x, top, x + round(step), bottom))
        luma = strip.convert("L").resize((1, strip.height), Image.Resampling.BOX).tobytes()
        background = max(sum(luma[:edge]), sum(luma[-edge:])) / edge
        bar = [top + i for i, v in enumerate(luma) if v > background + 22]
        if (not .7 * step <= len(bar) <= .97 * step or bar[-1] - bar[0] + 1 != len(bar)
                or abs((bar[0] + bar[-1]) / 2 - center) > .12 * step):
            return None
        bands.append((bar[0], bar[-1]))
    if any(abs(a - b) > .05 * step for a, b in zip(*bands)):
        return None
    return index, sum(bands[0]) / 2


def portal_label_mask(image, box):
    from PIL import ImageOps

    # Normalize each label separately as its highlight moves over the animated backdrop.
    label = ImageOps.autocontrast(image.crop(box).convert("L"), cutoff=10)
    return label.point(lambda value: 255 if value >= 128 else 0)


def portal_main_hover_target(path, size, out, read, layout):
    """Validate the same six rows and read only the highlighted exit label in the new frame."""
    from PIL import Image, ImageChops

    if not layout or layout["size"] != size:
        return None
    boxes, step, right = layout["boxes"], layout["step"], layout["right"]
    with Image.open(path) as image:
        if image.size != size:
            return None
        selection = portal_main_selection(image, layout["centers"], right, step, boxes)
        if not selection:
            return None
        for box, previous in zip(boxes, layout["masks"]):
            current = portal_label_mask(image, box)
            overlap = ImageChops.darker(previous, current).histogram()[255]
            union = ImageChops.lighter(previous, current).histogram()[255]
            if not union or overlap < .9 * union:
                return None
    index, middle = selection
    label = PORTAL_MAIN_ROWS[index]
    if index == len(boxes) - 1:
        left, top, end, bottom = boxes[index]
        box = (round(left - .4 * step), round(middle - .6 * step),
               round(right + .4 * step), round(middle + .6 * step))
        row = portal_region_ocr(path, size, out, read, "selected", box)
        if (len(row["lines"]) != 1 or "".join(row["text"].split()) != label
                or "".join(row["lines"][0]["text"].split()) != label):
            return None
        words = row["lines"][0]["words"]
        if ([w["text"] for w in words] != list(label) or words[0]["x"] >= words[1]["x"]
                or any(not (0 <= w["x"] < w["x"] + w["width"] <= box[2] - box[0]
                            and 0 <= w["y"] < w["y"] + w["height"] <= box[3] - box[1]) for w in words)):
            return None
        actual = (box[0] + words[0]["x"], box[1] + min(w["y"] for w in words),
                  box[0] + words[-1]["x"] + words[-1]["width"],
                  box[1] + max(w["y"] + w["height"] for w in words))
        if any(abs(a - b) > .23 * step for a, b in zip(actual, (left, top, end, bottom))):
            return None
    return label, (round(right + step), round(middle)), step


def portal_menu_labels(screen, size, *, main=False):
    width, height = size
    lines = screen["lines"]
    labels = tuple("".join(line["text"].split()) for line in lines)
    expected = ((*PORTAL_MAIN_ROWS, "机器人自定义"),) if main else (PORTAL_PAUSE_ROWS, (*PORTAL_PAUSE_ROWS, "完成"))
    if (labels[1:] not in expected or labels[0].upper() not in ("PORTAL2", "PORTAL")
            or "".join(screen["text"].split()) != "".join(labels)):
        return None
    for label, line in zip(labels, lines):
        words = line["words"]
        if ("".join("".join(w["text"].split()) for w in words) != label
                or any(not (0 <= w["x"] < w["x"] + w["width"] <= width
                            and 0 <= w["y"] < w["y"] + w["height"] <= height) for w in words)):
            return None
    return labels


def portal_menu_selection(path, lines, labels, size, main, main_layout):
    from PIL import Image

    width, height = size
    rows = PORTAL_MAIN_ROWS if main else PORTAL_PAUSE_ROWS
    centers, boxes, right = [], [], 0
    for label, line in zip(labels, lines):
        words = line["words"]
        if label not in rows:
            continue
        top = min(w["y"] for w in words)
        bottom = max(w["y"] + w["height"] for w in words)
        if (not .10 * width < words[0]["x"] < .16 * width or not .018 * height < bottom - top < .043 * height
                or any(a["x"] >= b["x"] for a, b in zip(words, words[1:]))):
            return None
        centers.append((top + bottom) / 2)
        boxes.append((words[0]["x"], top, max(w["x"] + w["width"] for w in words), bottom))
        right = max(right, boxes[-1][2])
    step = (centers[-1] - centers[0]) / (len(centers) - 1)
    lo, hi, start, end = (.058, .067, .41, .47) if main else (.048, .056, .48, .54)
    if (not lo * height < step < hi * height or not start * height < centers[0] < end * height
            or any(abs(y - centers[0] - i * step) > step * .13 for i, y in enumerate(centers))
            or right + 1.5 * step > .39 * width):
        return None
    # The OCR engine can deskew individual boxes. Locate the actual row center
    # from the wide dark selection band in the blank space past every label.
    top, bottom = round(centers[0] - step), round(centers[-1] + step)
    with Image.open(path) as image:
        if image.size != size:
            return None
        if main:
            footer = lines[-1]["words"][0]
            if (not .11 * width < footer["x"] < .16 * width
                    or not .65 * step < footer["y"] + footer["height"] / 2 - centers[-1] < 1.1 * step):
                return None
            selection = portal_main_selection(image, centers, right, step, boxes)
            if not selection:
                return None
            index, middle = selection
            if main_layout is not None:
                masks = [portal_label_mask(image, box) for box in boxes]
        else:
            strip = image.crop((round(right + .5 * step), top, round(right + 1.5 * step), bottom))
            luma = strip.convert("L").resize((1, strip.height), Image.Resampling.BOX).tobytes()
            dark = [top + i for i, v in enumerate(luma) if v < 105]
            if (not .86 * step <= len(dark) <= 1.12 * step or dark[-1] - dark[0] + 1 != len(dark)
                    or sum(v > 145 for v in luma) < 4.5 * step):
                return None
            middle = (dark[0] + dark[-1]) / 2
            selected = [i for i, y in enumerate(centers) if abs(middle - y) < .40 * step]
            if len(selected) != 1:
                return None
            index = selected[0]
    point = round(right + step), round(middle + (len(centers) - 1 - index) * step)
    if main and main_layout is not None:
        main_layout.update(size=size, boxes=boxes, centers=centers, right=right, step=step, masks=masks)
    return rows[index], point, step


def portal_menu_target(path, screen, size, out=None, read=None, *, main=False, main_layout=None):
    """Require the whole expected menu and a unique highlighted band on the same client image."""
    width, height = size
    labels = portal_menu_labels(screen, size, main=main)
    if not labels:
        return None
    layout = {} if main_layout is not None else None
    target = None
    if labels[0] in ("PORTAL2", "PORTAL"):
        target = portal_menu_selection(path, screen["lines"], labels, size, main, layout)
    if not target and not main and out is not None and read is not None:
        # Whole-screen OCR can deskew the row boxes away from the actual dark band.
        # Re-read the same complete pause menu, then measure the original pixels.
        x, y = round(.106 * width), round(.08 * height)
        right, bottom = round(.312 * width), round(.92 * height)
        menu = portal_region_ocr(path, size, out, read, "menu", (x, y, right, bottom))
        local = portal_menu_labels(menu, (right - x, bottom - y))
        if not local or local[0] not in ("PORTAL2", "PORTAL") or local[1:] != labels[1:]:
            return None
        for line in menu["lines"]:
            for word in line["words"]:
                word["x"] += x
                word["y"] += y
        labels = local
        target = portal_menu_selection(path, menu["lines"], labels, size, False, None)
    if not target:
        return None
    if labels[0] == "PORTAL":
        # Full-frame OCR sometimes misses the separated numeral at 4K.
        # Keep requiring the complete title before authorizing a cursor move.
        if out is None or read is None:
            return None
        # End between the numeral and the tall pictogram. Including its edge
        # can make the reader add an extra character to the title.
        box = round(.106 * width), round(.08 * height), round(.312 * width), round(.18 * height)
        logo = portal_region_ocr(path, size, out, read, "logo", box)
        if (len(logo["lines"]) != 1 or "".join(logo["text"].split()).upper() != "PORTAL2"
                or "".join(logo["lines"][0]["text"].split()).upper() != "PORTAL2"):
            return None
        words = logo["lines"][0]["words"]
        if ("".join("".join(w["text"].split()) for w in words).upper() != "PORTAL2"
                or any(not (0 <= w["x"] < w["x"] + w["width"] <= box[2] - box[0]
                            and 0 <= w["y"] < w["y"] + w["height"] <= box[3] - box[1]) for w in words)):
            return None
    if main and main_layout is not None:
        main_layout.update(layout)
    return target


def portal_configs(install, profile):
    """Collect the original keyboard sources when startup scripts are known."""
    from guard import _plain_path

    for name in ("autoexec.cfg", "userconfig.cfg"):
        if (profile.parent / name).exists() or any(install.glob("portal2*/cfg/" + name)):
            return {}
    paths = [profile, *install.glob("portal2*/cfg/config.cfg"), *install.glob("portal2*/cfg/config_default.cfg")]
    result = {}
    for path in paths:
        content = _plain_path(path, file=True).read_bytes()
        if (not re.search(rb"(?im)^\s*unbindall\s*$", content)
                or re.search(rb"(?i)(?:^|[;\r\n])\s*(?:exec|execifexists|alias)\b", content)):
            return {}
        result[str(path)] = hashlib.sha256(content).hexdigest()
    return result


def verify_portal_configs(cfg, out, *, for_pause=False):
    profile = portal_profile(cfg)
    if (not profile or profile != Path(cfg["portal_profile"])
            or portal_configs(Path(cfg["install"]), profile) != cfg["portal_configs"]):
        raise RuntimeError("Portal 2 account or configuration changed")
    # Do not rely on the requested lock list alone. The parent publishes this
    # manifest only after acquiring sharing locks and verifying the D: backups.
    directory = out / "protected"
    entries = json.loads((directory / "manifest.json").read_text(encoding="utf-8"))
    locked = {Path(row["path"]): row for row in entries if row.get("verified") is True}
    for path, digest in cfg["portal_configs"].items():
        row = locked.get(Path(path))
        if (not row or row["sha256"] != digest or Path(row["backup_path"]).parent != directory
                or runner.sha(row["backup_path"]) != digest):
            raise RuntimeError("Portal 2 configuration lacks its verified original backup")
        if for_pause:
            for line in Path(row["backup_path"]).read_bytes().splitlines():
                if (re.search(rb"(?i)\bESC(?:APE)?\b", line)
                        and not re.fullmatch(rb'(?i)\s*bind\s+"?ESCAPE"?\s+"?cancelselect"?\s*', line)):
                    raise RuntimeError("Portal 2 has a nonstandard Escape binding")


def configure_portal(cfg, args, install):
    import bridge_deploy
    from guard import _plain_path

    data = install / "portal2"
    renderer = ()
    if args.game == "portal2-vulkan":
        cfg["private_vulkan_layer"] = str(bridge_deploy.portal_layer_directory(Path(cfg["bridge_root"])))
        if not cfg.get("rhi_service_plan"):
            child_environment(cfg)
        renderer = ("shaderapivk.dll", "dxvk_d3d9.dll")
    elif (cfg.get("bridge_root") and cfg.get("carrier")
          and str(Path(cfg["bridge_root"]) / bridge_deploy.EARLY_DISPLAY) in cfg["carrier"].get("source_runtime", ())):
        # Bind the display-mode caller and the native renderer alongside the early component.
        renderer = ("engine.dll", "shaderapidx9.dll")
    for name in renderer:
        path = _plain_path(install / "bin" / name, file=True)
        digest = runner.sha(path)
        if cfg.get("rhi_service_plan") and cfg["carrier"]["hashes"].get(str(path), digest) != digest:
            raise ValueError("Portal renderer changed after the RHI service plan: " + name)
        cfg["carrier"].setdefault("source_runtime", []).append(str(path))
        cfg["carrier"]["hashes"][str(path)] = digest
    saves = _plain_path(data / "SAVE")
    for path in sorted(saves.rglob("*")):
        if _plain_path(path).is_file():
            key = "snapshot_files" if path.name.casefold() == "steam_autocloud.vdf" else "lock_files"
            cfg.setdefault(key, []).append(str(path))
    cfg["restorable_files"].extend(str(data / "cfg" / name)
                                  for name in ("config.cfg", "video.txt", "videodefaults.txt", "video_report.txt"))
    profile = portal_profile(cfg)
    if profile and profile.is_file():
        profile = _plain_path(profile, file=True)
        cfg.update(portal_profile=str(profile), portal_profile_sha256=runner.sha(profile))
        # Keep Source's original bindings locked through exit. Never install a test binding.
        configs = portal_configs(install, profile)
        if configs:
            cfg["lock_files"].extend(configs)
            cfg["restorable_files"] = [p for p in cfg["restorable_files"] if str(p) not in configs]
            cfg["portal_configs"] = configs
    if getattr(args, "portal_no_msaa", False):
        # Source applies these game-local console variables before the map
        # command. The ordinary video configuration is protected above.
        # Device creation/reset and its actual sample count remain evidence.
        cfg["steam_args"].extend(PORTAL_NO_MSAA_ARGS)
    if args.scene == "laser-intro":
        if not cfg.get("portal_profile"):
            raise ValueError("Portal 2 map requires the active Steam profile")
        slot = _plain_path(saves / str(76561197960265728 + int(profile.parents[3].name)))
        _plain_path(slot / "steam_autocloud.vdf", file=True)
        level = _plain_path(data / "maps/sp_a2_laser_intro.bsp", file=True)
        cfg["portal_map"] = dict(path=str(level), sha256=runner.sha(level))
        if cfg.get("carrier"):
            cfg["carrier"]["hashes"][str(level)] = cfg["portal_map"]["sha256"]
        # Block existing saves and restore absence for the known rotating
        # autosave slots even when the game ignores a per-launch setting.
        for stem in ("autosave", "autosave01", "autosavedangerous", "autosavedangerous01"):
            for suffix in (".sav", ".tga"):
                path = slot / (stem + suffix)
                if not path.exists():
                    cfg["restorable_files"].append(str(path))
        cfg["steam_args"].extend(PORTAL_LASER_ARGS)


def configure_legacy(cfg, profile, args):
    install = Path(cfg["install"])
    steam = Path(cfg["steam"]).parent
    if getattr(args, "jc2_long_exit", False):
        cfg["jc2_long_exit"] = True
    if getattr(args, "test_affinity_mask", None) is not None:
        cfg["test_affinity_mask"] = args.test_affinity_mask
    args_for_game = list(profile["legacy_args"])
    args_for_game.extend(display_arguments(cfg, profile, args))
    if args.game.startswith("batman-"):
        configure_batman(cfg, args, install, args_for_game)
    elif args.game == "just-cause-2" and args.scene == "benchmark" and getattr(args, "complete_benchmark", False):
        # This menu-driven benchmark has no proven command-line self-exit.
        cfg["jc2_benchmark"] = dict(scene=JC2_BENCHMARK_ROWS[0])
        # The standard watchdog already reserves capture time within this scene.
        cfg["run_timeout"] += max(0, JC2_BENCHMARK_LIMIT - cfg["capture_hold_seconds"])
    elif args.game == "tomb-raider-2013" and args.scene == "benchmark":
        if str(cfg["steam_build_id"]) == "9573671" and (args.windowed or not getattr(args, "complete_benchmark", False)):
            raise ValueError("Tomb Raider Steam build 9573671 requires -Scene benchmark -CompleteBenchmark "
                             "without -Windowed (stock -benchmark only). For a bridge window use "
                             "-SourceWindowed -SourceSyncInterval 0 instead.")
        # Keep benchmark mode first, without the title screen's -nolauncher switch.
        args_for_game = []
        previous = sorted(Path(cfg["executable"]).parent.glob("benchmarkresults*.txt"))
        cfg["lock_files"].extend(map(str, previous))
        plan = dict(kind="tomb-raider", windowed=args.windowed,
                    existing_reports=sorted(path.name for path in previous))
        if getattr(args, "complete_benchmark", False):
            cfg["complete_benchmark"] = dict(plan, timeout_seconds=180)
        else:
            cfg["benchmark_loop"] = plan
    if args.game.startswith(("crysis-", "crysis64-")):
        configure_crysis(cfg, install, args.game.startswith("crysis64-"))
        if getattr(args, "crysis_compatibility", None) is not None:
            cfg["crysis_compatibility"] = args.crysis_compatibility
        if args.game == "crysis64-dx10" and args.scene == "window" and not cfg.get("display_request"):
            args_for_game = []
        if getattr(args, "crysis_float_exceptions_off", False):
            cfg["crysis_float_exceptions_off"] = True
            args_for_game += ["+sys_float_exceptions", "0"]
        other = "Bin64/Crysis.exe" if args.game.startswith("crysis64-") else "Bin64/Crysis64.exe"
        cfg.setdefault("restore_wait_executables", []).append(str(install / other))
        if args.scene == "gpu-benchmark":
            for name in ("Game/Config/benchmark_gpu.cfg", "Game/Levels/island/benchmark_gpu.tmd"):
                cfg["lock_files"].append(str((install / name).resolve(strict=True)))
            args_for_game += ["-DEVMODE", "+map", "island", "+exec", "benchmark_gpu"]
            log = install / "Game/Levels/island/benchmark_gpu.log"
            cfg["restorable_files"].append(str(log))
            if getattr(args, "complete_benchmark", False):
                demo = install / "Game/Config/benchmark_gpu.cfg"
                config = demo.read_text(encoding="utf-8-sig")
                if not all(re.search(r"(?im)^\s*" + key + r"\s*=\s*" + value + r"\s*$", config)
                           for key, value in (("demo_file", "benchmark_gpu"), ("demo_quit", "1"), ("demo_num_runs", "4"))):
                    raise ValueError("Expected the stock four-run self-terminating GPU demo")
                cfg["complete_benchmark"] = dict(kind="crysis", runs=4, log=str(log), config=str(demo),
                                                  config_sha256=runner.sha(demo), timeout_seconds=360)
    if cfg.get("complete_benchmark"):
        cfg["run_timeout"] += cfg["complete_benchmark"]["timeout_seconds"]
    cfg["steam_args"] = args_for_game
    # Never write Steam launch options or roll back live Cloud bookkeeping.
    for app in sorted((steam / "userdata").glob("*/" + profile["app_id"])):
        if not app.parent.name.isdecimal():
            continue
        for path in sorted(app.glob("remote/**/*")):
            if not path.is_file():
                continue
            if cfg.get("batman"):
                cfg["lock_files"].append(str(path))
            elif path.name.casefold() in ("profile.dat", "config.cfg", "video.txt"):
                cfg["restorable_files"].append(str(path))
            elif path.suffix.casefold() in (".sav", ".dat", ".crysisjmsf"):
                cfg["lock_files"].append(str(path))
            else:
                cfg.setdefault("snapshot_files", []).append(str(path))
        if (app / "remotecache.vdf").is_file():
            cfg.setdefault("snapshot_files", []).append(str(app / "remotecache.vdf"))
    if args.game in ("portal2", "portal2-vulkan"):
        configure_portal(cfg, args, install)


def resolve_target(args, *, location=None, preview_host=None):
    validate_target(args)
    profile = PROFILES[args.game]
    fsr2 = getattr(args, "bridge_curse_fsr2", False)
    steam, install, exe, manifest, build_id = location or locate_install(args)
    binary = exe.parent
    bridge_root = getattr(args, "bridge_root", None)
    control = "bridge"
    if bridge_root:
        import bridge_deploy
        control = bridge_deploy.control_mode(bridge_root)
    protected = []
    restorable = list(dict.fromkeys(str(path) for path in
                    [*sorted(binary.glob("*.ini")), binary / "ReShade.ini"]))
    savedir = (Path(os.environ["LOCALAPPDATA"]) / profile["save_dir"]
               if profile.get("save_dir") else None)
    save_glob = profile.get("save_glob", "*/Slots/Slot_*/Data.sav")
    saves = sorted(savedir.glob(save_glob)) if savedir is not None and savedir.is_dir() else []
    protected += [str(path) for path in saves]
    carrier = getattr(args, "carrier", False)
    primary = MODULES[0]
    if carrier:
        import carrier_guard

        if (args.game not in carrier_guard.SOURCE_APIS or getattr(args, "external_addon_path", None)
                or getattr(args, "native_game_control", False) or getattr(args, "native_capture_encoding", None)):
            raise ValueError("Carrier requires a supported game and a standalone bridge installation")
        primary = carrier_guard.BRIDGE32 if args.game in carrier_guard.LEGACY_APIS else carrier_guard.BRIDGE
    external = getattr(args, 'external_addon_path', None)
    if external is not None:
        if args.game not in ('bg3-vulkan', 're4-dx12', 'the-forest') or args.candidate_dir or not external.is_absolute():
            raise ValueError("External add-on requires an absolute standalone supported game fixture")
        from guard import _plain_path
        external = _plain_path(external, file=True)
        external = external.resolve(strict=True)
        if (external.name != primary or not external.is_relative_to(runner.ROOT / 'tmp')
                or not external.is_file()):
            raise ValueError("External add-on must be inside the repository tmp directory")
    if not args.candidate_dir and not (binary / primary).is_file() and profile.get("installed_mod"):
        primary = profile["installed_mod"]
    modules = () if control != "bridge" else (primary,) if carrier else (primary, *MODULES[1:])
    expected = {}
    for relative in modules:
        path = (bridge_root or binary) / relative
        if (relative == primary and external is None) or path.is_file():
            expected[relative] = runner.sha(path)
            if not bridge_root:
                protected.append(str(path))
    if args.candidate_dir and not carrier:
        declared = args.candidate_dir.resolve(strict=True)
        for relative in modules:
            path = declared / relative
            if relative == primary or path.is_file():
                if relative not in expected or runner.sha(path) != expected[relative]:
                    raise ValueError("Selected candidate is not installed: " + relative)
    if external is not None:
        expected[primary] = runner.sha(external)
        protected.append(str(external))
        for relative in MODULES[1:]:
            path = _plain_path(external.parent / relative, file=True)
            expected.pop(relative, None)
            expected[str(path)] = runner.sha(path)
            protected.append(str(path))
    cfg = dict(game=args.game, platform="steam", steam_scene=args.scene, app_id=profile["app_id"],
               control_backend="desktop", scenario="smoke", executable=str(exe), install=str(install),
               steam=str(steam / "steam.exe"), steam_args=args.launch_arg, steam_build_id=build_id,
               manifest_sha256=runner.sha(manifest), lock_files=protected, restorable_files=restorable,
               logs=["ReShade.log", "OptiScaler.log", "RenoDX-DLSS5-crash.log"],
               required_module=primary if modules else None, addon_sha256=expected.get(primary), module_sha256=expected,
               candidate_dir=str(args.candidate_dir.resolve()) if args.candidate_dir else None,
               startup_timeout=65, load_timeout=70, capture_hold_seconds=args.capture_seconds,
               run_timeout=175 + args.capture_seconds)
    if external is not None:
        cfg['external_addon_path'] = str(external)
    external_fg = getattr(args, 'bg3_external_fg_backend', None)
    if external_fg is not None:
        if args.game != 'bg3-vulkan' or external is None:
            raise ValueError('BG3 external FG backend requires its protected Vulkan fixture')
        cfg['bg3_external_fg_backend'] = external_fg
    if carrier:
        if bridge_root:
            cfg["bridge_root"] = str(bridge_root)
        if control == "bridge":
            carrier_guard.configure(cfg, MODULES, preview_host=preview_host)
        else:
            carrier_guard.configure_control(cfg, control, preview_host)
    if "legacy_args" in profile:
        configure_legacy(cfg, profile, args)
    if profile.get("steam_uri"):
        if args.launch_arg:
            raise ValueError("This Steam launch option is fixed; app arguments are not added to its URI")
        cfg.update(steam_uri=profile["steam_uri"], required_argument=profile["required_argument"])
        cfg["steam_tracking_log"] = steam_tracking.log_start(cfg["steam"])["path"]
    if profile.get("steam_arguments"):
        if args.launch_arg:
            raise ValueError("The Bridge Curse profile supplies its fixed renderer argument")
        cfg["steam_args"] = list(profile["steam_arguments"])
        settings = Path(os.environ["LOCALAPPDATA"]) / "TBC/Saved/Config/WindowsNoEditor"
        cfg["restorable_files"].extend(str(path) for path in
                    [*sorted(settings.glob("*.ini")), settings / "GameUserSettings.ini", settings / "Engine.ini"])
        if savedir is not None:
            cloud_index = savedir / "steam_autocloud.vdf"
            if cloud_index.is_file():
                cfg["lock_files"].append(str(cloud_index))
    if args.scene == "continue":
        references = args.reference_dir or runner.ROOT / ".local/game-test/bridge-curse-reference"
        templates = bridge_curse_scene.load_references(references, fsr2=fsr2)
        if fsr2:
            if not saves:
                raise ValueError("Bridge Curse FSR 2.0 requires an existing protected checkpoint")
            cfg.update(bridge_curse_fsr2=True, reference_sha256={
                name + ".png": runner.sha(references / (name + ".png")) for name in templates})
        cfg["reference_dir"] = str(references.resolve())
    if args.scene in ("dead-city", stray_scene.SLOT2_SCENE):
        slot2 = args.scene == stray_scene.SLOT2_SCENE
        if slot2 and args.reference_dir is None:
            raise ValueError("Stray Slot 2 requires --reference-dir with the matching slot2-*.png images")
        cfg.update(input_profile(args))
        if slot2 and (cfg["navigation_input"] != "controller" or Path(cfg["reference_dir"]).drive.upper() != "D:"):
            raise ValueError("Stray Slot 2 requires the qualified controller and matching local D: references")
        if cfg.get("controller_path"):
            cfg["lock_files"].append(cfg["controller_path"])
        load_references = stray_scene.load_slot2_references if slot2 else stray_scene.load_references
        load_references(cfg["reference_dir"])
        slot, zone = (2, stray_scene.INSIDE_WALL) if slot2 else (1, stray_scene.DEAD_CITY)
        matching_saves = [path for path in saves if path.parent.name == f"Slot_{slot}"]
        if len(matching_saves) != 1:
            raise ValueError(f"Stray requires a unique installed Steam Slot {slot} save")
        save = matching_saves[0]
        if stray_scene.saved_zone(save) != zone:
            raise ValueError(f"Stray Slot {slot} does not point to the selected scene")
        cfg.update(save_path=str(save), save_sha256=runner.sha(save))
    if profile.get("direct_steam_environment"):
        cfg.update(direct_steam_environment=True, direct_window_prefix=profile.get("direct_window_prefix", ""),
                   direct_window_titles=profile.get("direct_window_titles", ()))
        if cfg.get("rhi_service_plan"):
            child_environment(cfg)
    if "document_patterns" in profile:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER,
                            r"Software\Microsoft\Windows\CurrentVersion\Explorer\User Shell Folders") as key:
            documents = Path(os.path.expandvars(winreg.QueryValueEx(key, "Personal")[0]))
        game_documents = documents / profile["documents_dir"]
        if cfg.get("batman"):
            batman_settings(cfg, game_documents)
        if args.game == "tomb-raider-2013":
            log = game_documents / "Tomb Raider.log"
            cfg["tomb_native"] = dict(log=str(log), prefix=runner.script_log_identity(log),
                                      prior_dumps=sorted(path.name for path in game_documents.glob("Tomb Raider-*.mdmp")))
        cfg["lock_files"].extend(str(path) for pattern in profile["document_patterns"]
                                 for path in sorted(game_documents.glob(pattern)) if path.is_file())
        cfg["restorable_files"].extend(str(game_documents / path)
                                       for path in profile.get("document_config_paths", ()))
        cfg["restorable_files"].extend(str(path) for pattern in profile.get("document_config_patterns", ())
                                       for path in sorted(game_documents.glob(pattern)) if path.is_file())
        if args.game == "rdr2":
            # Rockstar can write ProfileSettings during the post-game cloud
            # sync, after RDR2.exe itself has exited.
            launcher = install / "PlayRDR2.exe"
            if launcher.is_file():
                cfg["restore_wait_executables"] = [str(launcher)]
            cfg["restorable_files"].extend(str(path / "ProfileSettings")
                                           for path in sorted((game_documents / "Profiles").glob("*"))
                                           if path.is_dir())
        if "snapshot_patterns" in profile:
            cfg["snapshot_files"] = [str(path) for pattern in profile["snapshot_patterns"]
                                     for path in sorted(game_documents.glob(pattern)) if path.is_file()]
    if args.game == "ffxv":
        configure_ffxv(cfg, args)
    if args.game == "cyberpunk2077":
        if args.launch_arg:
            raise ValueError("Cyberpunk 2077 uses the installed Steam launch options")
        game_dir = Path("CD Projekt Red/Cyberpunk 2077")
        settings = Path(os.environ["LOCALAPPDATA"]) / game_dir / "UserSettings.json"
        save_tree = Path(os.environ["USERPROFILE"]) / "Saved Games" / game_dir
        cfg["restorable_files"].append(str(settings))
        cfg["lock_files"].extend(str(path) for path in sorted(save_tree.rglob("*")) if path.is_file())
    if args.game == "luto":
        if args.launch_arg:
            raise ValueError("Luto main-title uses the installed Steam launch options")
        launcher = (install / "Luto.exe").resolve(strict=True)
        if not launcher.is_file() or launcher.parent != install:
            raise ValueError("Unexpected Luto bootstrapper")
        settings = savedir.parent / "Config/Windows"
        if not saves or not all((settings / name).is_file() for name in ("GameUserSettings.ini", "Engine.ini")):
            raise ValueError("Luto requires existing user saves and configuration")
        cfg.update(luto_launcher=str(launcher), luto_settings=str(settings))
        cfg["restorable_files"].extend(str(path) for path in sorted(settings.glob("*.ini")))
        cfg["lock_files"].extend(str(path) for path in sorted(savedir.iterdir())
                                 if path.is_file() and path not in saves)
    if args.game == "bg3-vulkan":
        import bg3_scene
        import bg3_steam

        if args.launch_arg not in ([], ["--skip-launcher"]):
            raise ValueError("BG3 supports only the verified one-time --skip-launcher option")
        launcher = (install / "Launcher/LariLauncher.exe").resolve(strict=True)
        if not launcher.is_file() or not launcher.is_relative_to(install):
            raise ValueError("BG3 registered launcher escaped its Steam installation")
        data = Path(os.environ["LOCALAPPDATA"]) / "Larian Studios/Baldur's Gate 3"
        profiles = data / "PlayerProfiles"
        graphics = data / "graphicSettings.lsx"
        cfg.update(bg3_launcher=str(launcher), bg3_profiles=str(profiles),
                   bg3_steam_logs={name: value["path"] for name, value in bg3_steam.log_start(cfg["steam"]).items()},
                   startup_timeout=55, load_timeout=66, run_timeout=198 + args.capture_seconds)
        cfg["restorable_files"].append(str(graphics))
        saves = sorted(profiles.glob("*/Savegames/Story/*/*.lsv"))
        if args.scene == "continue-save":
            selected = args.save_name
            local = None
            if not selected:
                path = runner.ROOT / ".local/game-test/bg3-vulkan.json"
                local = json.loads(path.read_text(encoding="utf-8-sig"))
                selected = local["save_name"]
            target, saves = bg3_scene.latest_story_save(profiles, selected)
            digest = runner.sha(target)
            if local and digest != local["save_sha256"].lower():
                raise ValueError("BG3 local exact Continue save hash changed")
            cfg.update(bg3_save_name=selected, save_path=str(target), save_sha256=digest,
                       navigation_input="keyboard-and-mouse")
        cfg["lock_files"].extend(str(path) for path in saves)
    if args.game == "re4-dx12":
        if args.scene == "checkpoint":
            directory = (args.reference_dir or runner.ROOT / ".local/game-test/re4-reference").resolve(strict=True)
            reference = directory / RE4_CHECKPOINT_IMAGE
            re4_checkpoint(directory)
            cfg.update(reference_dir=str(directory), reference_sha256=runner.sha(reference))
            cfg["lock_files"].append(str(reference))
        # The system file can change on startup. Keep actual slots read-only
        # and observe live Steam metadata without restoring it.
        cfg["restorable_files"].append(str(binary / "local_config.ini"))
        roots = sorted(path for path in (steam / "userdata").glob("*/2050650/remote/win64_save")
                       if path.parents[2].name.isdecimal() and path.is_dir())
        if not roots:
            raise ValueError("Expected Resident Evil 4 Steam save directory")
        for root in roots:
            system = root / "data00-1.bin"
            cfg["restorable_files"].append(str(system))
            cfg["lock_files"].extend(str(p) for p in sorted(root.glob("*")) if p.is_file() and p != system)
            autosave = root / "data000.bin"
            if not autosave.exists():
                cfg["restorable_files"].append(str(autosave))
            index = root.parents[1] / "remotecache.vdf"
            if index.is_file():
                cfg.setdefault("snapshot_files", []).append(str(index))
    if args.game in ("mhr", "re4-dx12") and args.scene in ("title-probe", "story-probe", "continue-probe", "checkpoint"):
        if args.input_mode == "keyboard":
            raise ValueError("The verified title probe uses the virtual controller")
        helper = (args.controller_path or runner.ROOT / ".local/game-test/xinput-readback.exe").resolve(strict=True)
        if helper.drive.upper() != "D:" or runner.sha(helper) != virtual_controller.VERIFIED_SHA256:
            raise ValueError("Use the qualified local D: XInput helper")
        cfg.update(controller_path=str(helper), navigation_input="controller")
        cfg["lock_files"].append(str(helper))
    if args.game == "mhr":
        saves = sorted((steam / "userdata").glob("*/1446780/remote/win64_save/*.bin"))
        if not saves:
            raise ValueError("Expected Monster Hunter Rise Steam save files")
        cfg["lock_files"].extend(str(path) for path in saves)
        cfg.update(startup_timeout=45, load_timeout=65, run_timeout=132 + args.capture_seconds)
    if args.game == "mafia-de":
        if args.launch_arg:
            raise ValueError("The verified Mafia direct launch uses its installed EXE without extra arguments")
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER,
                            r"Software\Microsoft\Windows\CurrentVersion\Explorer\User Shell Folders") as key:
            documents = Path(os.path.expandvars(winreg.QueryValueEx(key, "Personal")[0]))
        profile_path = documents / "My Games/Mafia Definitive Edition"
        saves = sorted(path for path in profile_path.rglob("*") if path.is_file()
                       and path.suffix.casefold() in (".sav", ".pf", ".cfg", ".vdf"))
        if not any(path.suffix.casefold() == ".sav" for path in saves):
            raise ValueError("Mafia's installed player-save files are missing")
        modules = [binary / name for name in ("dxgi.dll", "renodx-mafiade.addon64", "nvngx_dlssnr.dll")
                   if (binary / name).is_file()]
        cfg["restorable_files"].extend(str(path) for path in saves if path.suffix.casefold() == ".cfg")
        cfg["lock_files"].extend(str(path) for path in [*saves, *modules] if path.suffix.casefold() != ".cfg")
        cfg.update(startup_timeout=55, run_timeout=90 + args.capture_seconds)
    if args.game == "the-forest":
        # The original game has its own save tree, distinct from the sequel.
        # A passive window probe needs no save and makes no gameplay changes.
        source = Path(os.environ["USERPROFILE"]) / "AppData/LocalLow/SKS/TheForest"
        cfg["lock_files"].extend(str(path) for path in sorted(source.glob("*/SinglePlayer/**/*")) if path.is_file())
        cfg["lock_files"].extend(str(path) for path in sorted(source.glob("*/Multiplayer/**/*")) if path.is_file())
        cfg["lock_files"].extend(str(path) for path in sorted(source.glob("PlayerPrefsFile*.dat")) if path.is_file())
    if args.game == "forest":
        import forest_scene

        source = Path(os.environ["USERPROFILE"]) / "AppData/LocalLow/Endnight/SonsOfTheForest"
        settings = source / "SonsGameSettings.cfg"
        save_tree = source / "Saves"
        saves = sorted(path for path in save_tree.rglob("*") if path.is_file())
        if args.scene != "window" and (not settings.is_file() or not saves):
            raise ValueError("Forest installed settings or protected save tree missing")
        cfg["restorable_files"].append(str(settings))
        cfg["lock_files"].extend(str(path) for path in saves)
        cfg.update(forest_save_root=str(save_tree), forest_engine_log=str(source / "Player.log"),
                   load_timeout=115, run_timeout=205 + args.capture_seconds)
        if args.scene == "day-00":
            targets = forest_scene.save_inputs(save_tree)
            directory = (args.reference_dir or runner.ROOT / ".local/game-test/forest-reference").resolve(strict=True)
            if directory.drive.upper() != "D:":
                raise ValueError("Forest references must be local to D:")
            forest_scene.load_references(directory)
            cfg.update(reference_dir=str(directory), reference_sha256={
                           name: runner.sha(directory / (name + ".png")) for name in forest_scene.REGIONS},
                       forest_save_sha256={str(path): runner.sha(path) for path in targets},
                       navigation_input="mouse")
    if args.game == "pal7":
        import pal7_scene

        source = Path(os.environ["LOCALAPPDATA"]) / "Pal7/Saved"
        config = source / "Config/WindowsNoEditor/GameUserSettings.ini"
        cfg.update(pal7_engine_log=str(source / "Logs/Pal7.log"), startup_timeout=70)
        cfg["restorable_files"].append(str(config))
        if args.scene == "continue-103":
            save = pal7_scene.latest_continue_save(savedir)
            reference_dir = args.reference_dir or runner.ROOT / ".local/game-test/pal7-reference"
            reference = (reference_dir / pal7_scene.CONTINUE_IMAGE).resolve(strict=True)
            if reference.drive.upper() != "D:":
                raise ValueError("PAL7 reference must be local to D:")
            with pal7_scene.reference_image(reference):
                pass
            cfg.update(pal7_save_root=str(savedir), save_path=str(save), save_sha256=runner.sha(save),
                       reference_image=str(reference), reference_sha256=runner.sha(reference),
                       navigation_input="mouse")
    if args.capture_script:
        script = runner.capture_script_path(args.capture_script)
        cfg.update(capture_script=str(script), capture_script_sha256=runner.sha(script))
    cfg["restorable_files"] = list(dict.fromkeys(cfg["restorable_files"]))
    native_encoding = getattr(args, "native_capture_encoding", None)
    if native_encoding is not None:
        import native_capture
        native_capture.prepare_target(cfg, native_encoding)
    if getattr(args, "hdr_region_dll", None):
        if not cfg.get("batman") and (args.game, args.scene) not in (
                                          ("tomb-raider-2013", "benchmark"), ("just-cause-2", "window"),
                                          ("just-cause-2", "benchmark"),
                                          ("portal2", "laser-intro"), ("portal2-vulkan", "laser-intro")):
            raise ValueError("This scene does not expose a protected display region")
        import hdr_region
        cfg["hdr_region"] = hdr_region.prepare(runner.ROOT, args.hdr_region_dll)
    return cfg


def configure_native_game_control(cfg):
    """Seal the tested Stray no-plugin source-capture configuration."""
    from guard import _plain_path
    if (cfg["game"] != "stray" or not cfg.get("capture_script")
            or cfg["steam_scene"] not in ("dead-city", stray_scene.SLOT2_SCENE)
            or cfg.get("candidate_dir") or cfg.get("external_addon_path")
            or cfg.get("native_capture")):
        raise ValueError("Native no-plugin capture requires a Stray gameplay scene and separate capture script")
    binary = Path(cfg["executable"]).parent
    loader = _plain_path(binary / "dxgi.dll", file=True)
    active = ("d3d11.dll", "d3d12.dll", "dinput8.dll", "winmm.dll", "version.dll", "opengl32.dll")
    if any((binary / name).exists() for name in active):
        raise RuntimeError("Native control cannot isolate an additional active local proxy")
    cfg.update(native_game_control=dict(proxy=str(loader), sha256=runner.sha(loader)),
               addon_absent_control=True)
    return cfg


def run_native_game_control(cfg, out):
    """Temporarily remove only the sealed game-local ReShade loader; restore after owned exit."""
    from guard import _plain_path, restorable_settings
    policy = cfg["native_game_control"]
    loader = _plain_path(policy["proxy"], file=True)
    if loader != Path(cfg["executable"]).parent / "dxgi.dll" or runner.sha(loader) != policy["sha256"]:
        raise RuntimeError("Native source proxy identity changed")
    if runner.process_inventory(cfg["executable"]):
        raise RuntimeError("An existing game session cannot be adopted")
    backup = out.parent / (out.name + "-native-proxy")
    with restorable_settings([loader], backup, before_restore=lambda: runner.wait_for_fixture_exit(cfg, out)):
        if runner.sha(loader) != policy["sha256"]:
            raise RuntimeError("Native source proxy changed after its protected snapshot")
        loader.unlink()
        if loader.exists():
            raise RuntimeError("Local graphics proxy still present")
        code = runner.run_trials(cfg, out, retries=0)
    if runner.sha(loader) != policy["sha256"]:
        raise RuntimeError("Native graphics proxy restoration mismatch")
    runner.dump(out.parent / (out.name + "-native-restored.json"),
                dict(proxy=str(loader), sha256=policy["sha256"], restored=True, run=str(out)))
    return code


def verify_write_scope(output):
    root = runner.ROOT.resolve(strict=True)
    tmp = (root / "tmp").resolve(strict=True)
    if root.drive.upper() != "D:" or tmp.parent != root:
        raise ValueError("Expected the actual project tmp directory on D:")
    if not output.resolve().is_relative_to(tmp):
        raise ValueError("Output must remain in this project's D: tmp directory")
    actual = ctypes.create_unicode_buffer(32768)
    length = ctypes.windll.kernel32.GetTempPathW(len(actual), actual)
    for value in (actual.value, *(os.environ.get(key) for key in ("TEMP", "TMP", "TMPDIR"))):
        if not value or not Path(value).resolve(strict=True).is_relative_to(tmp):
            raise ValueError("The task or Windows temporary directory is outside project tmp")
    if not 0 < length < len(actual) or not Path.cwd().resolve().is_relative_to(root):
        raise ValueError("Python cwd or actual Windows temporary path is unverified")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--game", required=True, choices=PROFILES)
    parser.add_argument("--scene", default="window")
    parser.add_argument("--save-name", help="Exact existing BG3 Continue save directory name (otherwise local profile)")
    parser.add_argument("--reference-dir", type=Path)
    parser.add_argument("--bridge-curse-fsr2", action="store_true")
    parser.add_argument("--input-mode", choices=("auto", "controller", "keyboard"), default="auto")
    parser.add_argument("--controller-path", type=Path)
    parser.add_argument("--launch-arg", action="append", default=[])
    parser.add_argument("--candidate-dir", type=Path, help="Require files to match this installed candidate")
    parser.add_argument("--carrier", action="store_true", help="Verify the predeployed game bridge and x64 carrier")
    parser.add_argument("--bridge-root", type=Path, help="Use an isolated x86 source and x64 carrier on D:")
    parser.add_argument("--recover-bridge", action="store_true", help="Restore a recorded interrupted proxy deployment")
    parser.add_argument("--windowed", action="store_true", help="Request a window through fixed game launch options")
    parser.add_argument("--fullscreen", action="store_true")
    parser.add_argument("--borderless", action="store_true")
    parser.add_argument("--width", type=int, default=0)
    parser.add_argument("--height", type=int, default=0)
    parser.add_argument("--hdr-region-dll", type=Path)
    parser.add_argument("--complete-benchmark", action="store_true", help="Wait for the game benchmark to exit and verify its own results")
    parser.add_argument("--crysis-float-exceptions-off", action="store_true",
                        help="Request +sys_float_exceptions 0 for this Crysis process only")
    compat = parser.add_mutually_exclusive_group()
    compat.add_argument("--crysis-compatibility", choices=CRYSIS_COMPATIBILITY,
                        help="Set the compatibility layer only for a new Crysis launch and its descendants.")
    compat.add_argument("--crysis-win8-compatibility", action="store_const", dest="crysis_compatibility",
                        const="WIN8RTM", help=argparse.SUPPRESS)
    parser.add_argument("--test-affinity-mask", type=parse_test_affinity,
                        help="JC2/Crysis worker launch mask, decimal or 0x-prefixed. Carrier may inherit it.")
    parser.add_argument("--portal-no-msaa", action="store_true",
                        help="Request no multisample AA for a new Portal 2 Direct3D session")
    parser.add_argument("--jc2-long-exit", action="store_true",
                        help="Allow JC2 150 seconds to exit after a confirmed Yes and controller readback")
    parser.add_argument("--jc2-size-syntax", choices=JC2_SIZE_SYNTAX,
                        help="Compare JC2 launch dimensions using /width or /WidthW and /WidthFS")
    parser.add_argument("--external-addon-path", type=Path, help="Verify an external supported game add-on fixture")
    parser.add_argument("--bg3-external-fg-backend", choices=("amd-fsr", "streamline"),
                        help="Select FG in the protected BG3 Vulkan external fixture (default Streamline)")
    parser.add_argument("--output-root", type=Path, default=runner.ROOT / "tmp/game-test")
    parser.add_argument("--capture-script", type=Path)
    parser.add_argument("--capture-seconds", type=int, default=0)
    parser.add_argument("--native-capture-encoding", choices=("srgb", "pq"),
                        help="Capture native-only 4K reference images using the protected gameplay runner")
    parser.add_argument("--native-game-control", action="store_true",
                        help="Capture the native Stray image without loading the game-local ReShade proxy")
    parser.add_argument("--preflight", action="store_true")
    args = parser.parse_args()
    if args.native_capture_encoding:
        if args.capture_script:
            parser.error("Native capture selects its own existing capture script")
        args.capture_script = Path(__file__).with_name("native_capture.py")
        args.capture_seconds = args.capture_seconds or 125
    if bool(args.capture_script) != bool(args.capture_seconds) or not (
            args.capture_seconds == 0 or 10 <= args.capture_seconds <= 360):
        parser.error("Provide --capture-script and --capture-seconds (10-360) together")
    if args.scene not in ("dead-city", stray_scene.SLOT2_SCENE, "hammerhead-05", "title-probe", "story-probe", "continue-probe", "checkpoint") and (args.input_mode != "auto" or args.controller_path):
        parser.error("Controller options require a matching game navigation or title-probe scene")
    if args.controller_path and args.input_mode == "keyboard":
        parser.error("--controller-path requires controller or auto input")
    if args.save_name is not None and (args.game, args.scene) != ("bg3-vulkan", "continue-save"):
        parser.error("--save-name applies to BG3 continue-save only")
    if not args.preflight and PROFILES[args.game].get("steam_uri"):
        parser.error("Steam URI entry is preflight-only until launch-request ownership can be verified")
    if args.recover_bridge and (not args.bridge_root or args.preflight or args.capture_script):
        parser.error("--recover-bridge requires --bridge-root without launch or capture options")
    validate_target(args)
    verify_write_scope(args.output_root)
    context = normal_process.require_normal_context()
    if args.preflight:
        location = locate_install(args)
        preview = None
        if args.bridge_root:
            import bridge_deploy
            preview = bridge_deploy.preview(args, location[2], context)
        cfg = resolve_target(args, location=location, preview_host=preview)
        if args.native_game_control:
            configure_native_game_control(cfg)
        cfg.update(filesystem_context=context, capture_outputs=runner.output_lifecycle.game_capture_layout())
        print(json.dumps(cfg, ensure_ascii=False, indent=2))
        return 0
    with runner.runner_lock(), ExitStack() as scope:
        location = locate_install(args)
        if args.bridge_root:
            import bridge_deploy
            if args.recover_bridge:
                bridge_deploy.recover(args, location[2], context)
                return 0
            scope.enter_context(bridge_deploy.protected(args, location[2], context))
        cfg = resolve_target(args, location=location)
        if args.native_game_control:
            configure_native_game_control(cfg)
        cfg.update(filesystem_context=context)
        if runner.process_inventory(cfg["executable"]):
            raise RuntimeError("An existing game session cannot be adopted")
        output = runner.local_output_root(args.output_root)
        jc2_exit = args.game == "just-cause-2" and cfg.get("hdr_region") and cfg.get("capture_hold_seconds")
        if jc2_exit:
            helper = runner.ROOT / ".local/game-test/xinput-readback.exe"
            if helper.is_file() and runner.sha(helper) == virtual_controller.VERIFIED_SHA256:
                cfg["controller_path"] = str(helper)
        portal_exit = (args.game in ("portal2", "portal2-vulkan") and cfg.get("portal_map")
                       and cfg.get("portal_configs") and cfg.get("hdr_region") and cfg.get("capture_hold_seconds"))
        if portal_exit or jc2_exit or cfg.get("batman") or (args.game, args.scene) in (
                ("bg3-vulkan", "continue-save"), ("mhr", "title-probe"),
                ("re4-dx12", "title-probe"), ("re4-dx12", "story-probe"), ("re4-dx12", "continue-probe"),
                ("re4-dx12", "checkpoint"), ("luto", "main-title")):
            cfg["ocr_executable"] = runner.prepare_ocr(cfg, output)
        out = output / (datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ") + "-" + secrets.token_hex(3))
        if args.native_game_control:
            return run_native_game_control(cfg, out)
        return runner.run_trials(cfg, out, retries=0)


if __name__ == "__main__":
    sys.exit(main())
