"""Run a stock Xonotic WGL or SDL OpenGL demo with an isolated userdir and optional bridge."""
import argparse
import configparser
from contextlib import ExitStack
import ctypes as ct
from ctypes import wintypes as wt
import hashlib
import json
import math
import os
from pathlib import Path
import re
import statistics
import struct
import subprocess
import time
import winreg
import zipfile

import carrier_guard
import desktop
import guard
import normal_process
import runner


ROOT = runner.ROOT
DEMO = "demos/the-big-keybench.dem"
SHORT_DEMO = "demos/nexus-keybench-short.dem"
PROCESSOR = Path("NR-Nexus-Carrier/nexus-carrier.exe")
ADDON = "renodx-dlss5.addon64"
FULLSCREEN_MODES = {"follow": 0, "borderless": 1, "auto": 2}
EXECUTABLES = {"wgl": {32: "xonotic-x86-wgl.exe", 64: "xonotic-wgl.exe"},
               "sdl": {32: "xonotic-x86.exe", 64: "xonotic.exe"}}
# DarkPlaces loads this local startup script before the stock archive's
# quake.rc, which otherwise requests registration even for an offline timedemo.
OFFLINE_RC = """exec default.cfg
exec font-xolonium.cfg
stuffcmds
g_playerstats_gamereport_uri ""
g_playerstats_playerbasic_uri ""
g_playerstats_playerdetail_uri ""
exec post-config.cfg
echo NR_NEXUS_OFFLINE_BENCHMARK
vid_desktopfullscreen
vid_vsync
cl_maxfps
defer 3 "vid_desktopfullscreen"
defer 3 "vid_vsync"
defer 8 "vid_vsync"
defer 3 "cl_maxfps"
defer 8 "cl_maxfps"
"""
COMMON_INI = """[GENERAL]
NoReloadOnInit=1
PerformanceMode=1
[OVERLAY]
ShowFPS=0
ShowClock=0
ShowFrameTime=0
ShowSplash=0
TutorialProgress=4
"""
RESULT = re.compile(
    r"date .+? \| enginedate .*? \| demo (.+?) \| commandline (.*?) \| run (\d+) \| result "
    r"(\d+) frames +([\d.]+) seconds +([\d.]+) fps, one-second fps min/avg/max: "
    r"(\d+) (\d+) (\d+) \((\d+) seconds\)")


def image(path, bits):
    with guard._plain_path(path, file=True).open("rb") as stream:
        if stream.read(2) != b"MZ":
            raise ValueError(f"Missing DOS header: {path}")
        stream.seek(60)
        stream.seek(int.from_bytes(stream.read(4), "little"))
        header = stream.read(26)
    machine, magic = {32: (0x14c, 0x10b), 64: (0x8664, 0x20b)}[bits]
    if (len(header) != 26 or header[:4] != b"PE\0\0" or struct.unpack_from("<H", header, 4)[0] != machine
            or struct.unpack_from("<H", header, 24)[0] != magic):
        raise ValueError(f"Expected {bits}-bit PE: {path}")
    return dict(path=str(path), bits=bits, laa=bool(header[22] & 0x20), sha256=runner.sha(path))


def carrier_settings(ini):
    values = dict(EnableHooks="1", NeuralUplift="0", NRHookPoint="2", NRPasses="1")
    if ini:
        parser = configparser.RawConfigParser()
        parser.optionxform = str
        parser.read_string(guard._plain_path(ini, file=True).read_text(encoding="utf-8-sig"))
        if parser.defaults() or not parser.has_section("RenoDX.DLSS5"):
            raise ValueError("Expected explicit [RenoDX.DLSS5] settings")
        for key, value in parser.items("RenoDX.DLSS5"):
            if (not re.fullmatch(r"[A-Za-z0-9_]+", key)
                    or not re.fullmatch(r"[-+]?(?:\d+\.?\d*|\.\d+)(?:[Ee][-+]?\d+)?", value)
                    or not math.isfinite(float(value))):
                raise ValueError("Use numeric Nexus settings only: " + key)
            values[key] = value
    return values


def project_path(path):
    path = guard._plain_path(path)
    if not any(path.is_relative_to(ROOT / name) for name in ("build", ".local", "tmp", "artifacts")):
        raise ValueError(f"Expected a project test input: {path}")
    return path


def output_path(path, *, fresh=False):
    out = guard._plain_path(ROOT / path)
    if out.drive.casefold() != "d:" or (ROOT / "tmp") not in out.parents or (fresh and out.exists()):
        raise ValueError("Expected a new directory below the current project's D: tmp/")
    return out


def official_layout(directory):
    return any((directory / f"ReShade{bits}.{ext}").exists() for bits in (32, 64) for ext in ("dll", "json"))


def official_host(path, bits, digest):
    directory = project_path(path.parent)
    if any((directory / item).exists() for item in ("stage", "stage32", "SOURCE.json")):
        raise ValueError("Mixed official and source-built ReShade layout")
    lock_path = ROOT / "host/reshade-official.lock.json"
    lock = json.loads(lock_path.read_text(encoding="utf-8-sig"))
    dll, manifest = f"ReShade{bits}.dll", f"ReShade{bits}.json"
    if (lock["schema"] != "nr-nexus-reshade-official/1" or lock["edition"] != "full-addon"
            or path.name != dll or lock["files"][dll]["sha256"].lower() != digest):
        raise ValueError("Wrong official ReShade edition, image or architecture")
    for name in (dll, manifest):
        member = guard._plain_path(directory / name, file=True)
        record = lock["files"][name]
        if member.stat().st_size != record["bytes"] or runner.sha(member) != record["sha256"].lower():
            raise ValueError("Modified official ReShade input: " + name)
    # The PS entry independently checks the PE, version resource and both
    # Vulkan loader manifests. No source-build or custom feature claims here.
    return dict(schema=lock["schema"], edition=lock["edition"], architecture="x86" if bits == 32 else "x64",
                fileVersion=lock["files"][dll]["fileVersion"], path=str(path), dll=dll, dllSha256=digest,
                manifest=manifest, manifestSha256=lock["files"][manifest]["sha256"].lower(),
                lockSha256=runner.sha(lock_path))


def verified_host(path, bits, digest, require_bridge):
    path = guard._plain_path(path, file=True)
    if path.name in ("ReShade32.dll", "ReShade64.dll"):
        return official_host(path, bits, digest)
    receipt = guard._plain_path(path.with_name("SOURCE.json"), file=True)
    host = json.loads(receipt.read_text(encoding="utf-8-sig"))
    lock_path = ROOT / "host/reshade-build.lock.json"
    lock = json.loads(lock_path.read_text(encoding="utf-8-sig"))
    expected = dict(schema="nr-nexus-reshade-source/1", architecture="x86" if bits == 32 else "x64",
                    repository=lock["source"]["repository"], sourceTag=lock["source"]["tag"],
                    sourceRevision=lock["source"]["revision"], sourceTree=lock["source"]["tree"],
                    configuration=lock["configuration"], addonApi=lock["addonApi"],
                    fullAddonLevel=lock["fullAddonLevel"], dll="dxgi.dll", dllBytes=path.stat().st_size)
    if (any(host.get(k) != v for k, v in expected.items()) or host["dllSha256"].lower() != digest
            or host["buildLockSha256"].lower() != runner.sha(lock_path)
            or host["noticeLockSha256"].lower() != runner.sha(ROOT / "host/reshade-notices.lock.json")):
        raise ValueError("ReShade source, architecture or binary differs from the build receipt: " + str(path))
    if require_bridge and (not host.get("compatibility") or not host.get("bridgeHdr")):
        raise ValueError("Expected both -BridgeSupport adaptations")
    # The PowerShell entry checks the exact adaptations against the shared bridge-rules.ps1.
    return dict(expected, path=str(path), dllSha256=digest, receipt_sha256=runner.sha(receipt),
                compatibility=host.get("compatibility"), bridgeHdr=host.get("bridgeHdr"))


def verified_bridge(candidate, links, bits, dev_required):
    receipt = guard._plain_path(candidate / "bridge/bridge-build.json", file=True)
    build = json.loads(receipt.read_text(encoding="utf-8-sig"))
    if (build["schema"] != "nr-nexus-bridge-build/1" or build["configuration"] != "Release"
            or type(build["devControl"]) is not bool or (dev_required and not build["devControl"])
            or not re.fullmatch(r"[0-9a-f]{40}", build["commit"])):
        raise ValueError("Expected a matching Release bridge build and DEV mode for diagnostics")
    frontend = carrier_guard.BRIDGE32 if bits == 32 else carrier_guard.BRIDGE
    for relative in (Path(frontend), PROCESSOR):
        records = [r["sha256"].lower() for r in build["files"] if r["name"] == relative.name]
        if records != [links[relative]["sha256"]]:
            raise ValueError("Bridge input differs from build receipt: " + str(relative))
    return dict(build, receipt_sha256=runner.sha(receipt))


def component_links(candidate, build, component, bits, *, wsi=False):
    """Bind the selected component to the very same frontend/Carrier receipt."""
    if build["receipt_sha256"] != component["receiptSha256"].lower():
        raise ValueError("Bridge build changed during component selection")
    if wsi:
        directory = "VulkanWSI/x86" if bits == 32 else "VulkanWSI/x64"
        name = f"nexus-vulkan-wsi{bits}"
        if (component["directory"] != directory or component["dll"] != name + ".dll"
                or component["manifest"] != name + ".json" or
                "VK_LAYER_NR_Nexus_WSI" not in component["enable"].split(",")):
            raise ValueError("Unexpected explicit Vulkan WSI layer")
        names = (f"{directory}/{name}.dll", f"{directory}/{name}.json")
    else:
        if component["dll"] != f"nexus-wgl{bits}.dll":
            raise ValueError("Wrong WGL component architecture")
        names = (component["dll"],)
    for relative in names:
        path = guard._plain_path(candidate / "bridge" / relative, file=True)
        digest = image(path, bits)["sha256"] if path.suffix == ".dll" else runner.sha(path)
        records = [r["sha256"].lower() for r in build["files"] if r["name"] == relative]
        if records != [digest] or component["files"][relative].lower() != digest:
            raise ValueError("Changed Bridge component: " + relative)
        yield dict(relative=str(Path(relative)), source=str(path), sha256=digest)


def mapped_component(component, root, modules):
    name = component["dll"]
    relative = component["directory"] + "/" + name if "directory" in component else name
    target = root / relative
    matches = [Path(p) for p in modules if Path(p).name.casefold() == name.casefold()]
    if not matches:
        return None
    digest = component["files"][relative].lower()
    if matches != [target] or runner.sha(target) != digest:
        raise RuntimeError("Wrong mapped Bridge component: " + name)
    return dict(path=str(target), sha256=digest)


def host_paths(bits, bridge_support, bridge_directory, official_carrier):
    stage = bridge_directory or ROOT / (".local/reshade-bridge" if bridge_support else ".local/reshade-package")
    stock = bridge_directory is not None and official_layout(stage)
    source_host = stage / f"ReShade{bits}.dll" if stock else stage / ("stage32" if bits == 32 else "stage") / "dxgi.dll"
    stock_carrier = official_carrier or (stage if stock else None)
    carrier_host = stock_carrier / "ReShade64.dll" if stock_carrier else stage / "stage/dxgi.dll"
    return source_host, carrier_host


def candidate_links(candidate, bits, bridge_support, bridge_directory=None, official_carrier=None):
    source_host, carrier_host = host_paths(bits, bridge_support, bridge_directory, official_carrier)
    frontend = carrier_guard.BRIDGE32 if bits == 32 else carrier_guard.BRIDGE
    files = {
        Path("opengl32.dll"): source_host,
        Path(frontend): candidate / "bridge" / frontend,
        PROCESSOR: candidate / "bridge" / PROCESSOR.name,
        PROCESSOR.parent / "dxgi.dll": carrier_host,
        PROCESSOR.parent / ADDON: candidate / ADDON,
    }
    database = candidate / "NR-Nexus/Database"
    listed = (ROOT / "tools/scene-database-files.txt").read_text(encoding="utf-8").splitlines()
    for path in sorted((candidate / "NR-Nexus").rglob("*")):
        if path.is_relative_to(database):
            if path.relative_to(database).as_posix() not in listed:
                continue
        elif path.suffix.lower() not in {".dll", ".exe", ".dxil", ".fatbin", ".onnx", ".bin", ".dat", ".json"}:
            continue
        files[PROCESSOR.parent / path.relative_to(candidate)] = path
    if PROCESSOR.parent / "NR-Nexus/nexus-temporal.dll" not in files:
        raise FileNotFoundError("Candidate lacks the x64 Temporal backend")
    vfg = json.loads((ROOT / "host/nvidia-vfg-lock.json").read_text(encoding="utf-8-sig"))
    libs = PROCESSOR.parent / "NR-Nexus/nvidia-vfg/nvvfx/libs"
    included = sum(libs / name in files for name in vfg["runtime"])
    if not included:
        depot = ROOT / ".local/temporal" / ("nvidia-vfx-python-" + vfg["wheel"]["version"]) / "nvvfx/libs"
        for name in vfg["runtime"]:
            files[libs / name] = project_path(depot / name)
    elif included != len(vfg["runtime"]):
        raise ValueError("Refusing to mix a partial VFG runtime with the dependency cache")
    nr = PROCESSOR.parent / "NR-Nexus/nvngx_dlssnr.dll"
    if nr not in files:
        depot = os.environ.get("NR_NEXUS_NGX_RUNTIME_DIR")
        if not depot or not Path(depot).is_absolute():
            raise ValueError("Missing project NR runtime or NR_NEXUS_NGX_RUNTIME_DIR depot")
        files[nr] = Path(depot) / nr.name
    for relative, path in files.items():
        source = guard._plain_path(path, file=True)
        if source.suffix.lower() in {".dll", ".exe", ".addon32", ".addon64"}:
            expected_bits = bits if relative.parent == Path(".") else 64
            # The Carrier package includes the signed GameInput redist for
            # both architectures, even though its main executable is x64.
            if relative.parent == PROCESSOR.parent / "NR-Nexus/gameinput/x86":
                expected_bits = 32
            digest = image(source, expected_bits)["sha256"]
        else:
            digest = runner.sha(source)
        item = dict(relative=str(relative), source=str(source), sha256=digest)
        if relative == nr:
            lock = json.loads((ROOT / "host/dlssnr-runtime-lock.json").read_text(encoding="utf-8"))
            item["matches_release_lock"] = digest == lock["dll"]["sha256"].lower()
        yield item


def game_files(game, bits, backend="wgl"):
    exe = game / EXECUTABLES[backend][bits]
    libs = game / f"bin{bits}"
    # ReShade checks the EXE directory for a base override before consulting the proxy path.
    conflicts = ("ReShade.ini", "opengl32.dll", "dxgi.dll", "d3d9.dll")
    if backend == "sdl":
        # The stock Windows executables link SDL2 into the game image.
        conflicts += ("SDL2.dll",)
    for directory in (game, libs):
        for name in conflicts:
            if (directory / name).exists():
                raise ValueError(f"Conflicting installation: {directory / name}")
    data = sorted((game / "data").iterdir())
    if not data or any(path.suffix.lower() != ".pk3" for path in data):
        raise ValueError("Expected a stock PK3-only data directory without loose overrides")
    return exe, sorted(libs.glob("*.dll")), data


def short_demo(path, name, packets):
    """Use full DarkPlaces messages only. Retain the stock final svc_disconnect message."""
    with zipfile.ZipFile(path) as archive, archive.open(name) as stream:
        prefix = bytearray(stream.readline(64))
        if not prefix.endswith(b"\n"):
            raise ValueError("Invalid demo header")
        count = 0
        last = None
        while size := stream.read(4):
            if len(size) != 4:
                raise ValueError("Incomplete demo packet size")
            length = int.from_bytes(size, "little")
            if not 0 < length <= 65536:
                raise ValueError("Expected stock server-to-client DarkPlaces messages")
            # Three camera angles precede each packet's payload.
            body = stream.read(12 + length)
            if len(body) != 12 + length:
                raise ValueError("Incomplete demo packet body")
            count += 1
            last = size + body
            if count <= packets:
                prefix.extend(last)
        if packets < 1 or packets >= count - 1 or len(last) != 17 or last[-1] != 2:
            raise ValueError("Expected a shorter prefix and the stock final disconnect")
        prefix.extend(last)
        return prefix, count


def demo_identity(archives, packets):
    matches = []
    for path in archives:
        with zipfile.ZipFile(guard._plain_path(path, file=True)) as package:
            for entry in package.infolist():
                if entry.filename.casefold() == DEMO:
                    with package.open(entry) as stream:
                        matches.append(dict(path=str(path), name=entry.filename, size=entry.file_size,
                                            sha256=hashlib.file_digest(stream, "sha256").hexdigest()))
    if len(matches) != 1 or not matches[0]["size"]:
        raise ValueError("Expected exactly one stock the-big-keybench demo")
    demo = matches[0]
    demo.update(prefix_packets=packets, benchmark_name=DEMO, benchmark_sha256=demo["sha256"])
    if packets:
        data, count = short_demo(demo["path"], demo["name"], packets)
        demo.update(stock_packets=count, benchmark_name=SHORT_DEMO, benchmark_packets=packets + 1,
                    benchmark_sha256=hashlib.sha256(data).hexdigest())
    return demo


def check_dpi_compatibility(executables):
    # Never replace a pre-existing compatibility policy during an A/B test.
    inherited = os.environ.get("__COMPAT_LAYER", "").strip()
    if inherited and inherited.upper() != "HIGHDPIAWARE":
        raise ValueError("Existing __COMPAT_LAYER conflicts with -ProcessDpiAware")
    layers = r"Software\Microsoft\Windows NT\CurrentVersion\AppCompatFlags\Layers"
    for hive in (winreg.HKEY_CURRENT_USER, winreg.HKEY_LOCAL_MACHINE):
        for view in (winreg.KEY_WOW64_32KEY, winreg.KEY_WOW64_64KEY):
            try:
                key = winreg.OpenKey(hive, layers, 0, winreg.KEY_QUERY_VALUE | view)
            except FileNotFoundError:
                continue
            with key:
                for executable in executables:
                    try:
                        value, kind = winreg.QueryValueEx(key, str(executable))
                    except FileNotFoundError:
                        continue
                    if kind != winreg.REG_SZ or value.upper().lstrip("~ ").strip() != "HIGHDPIAWARE":
                        raise ValueError("Existing application compatibility policy for " + str(executable))


def make_plan(args):
    out = output_path(args.output)
    if args.realtime and args.runs != 1:
        raise ValueError("Normal playback accepts one demo, not repeated timedemo runs")
    if args.source_fps < 0 or (args.source_fps and not args.realtime):
        raise ValueError("Use -Realtime for a source FPS limit. Timedemo bypasses cl_maxfps.")
    if not 0 <= args.capture_seconds <= 900 or args.capture_seconds >= args.timeout:
        raise ValueError("Choose a capture shorter than the run timeout")
    if args.reflex and not args.capture_seconds:
        raise ValueError("Reflex requires a positive -CaptureSeconds")
    changes = getattr(args, "hot_settings", [])
    observe_rebind = getattr(args, "observe_rebind", False)
    if observe_rebind and (not changes or args.reflex):
        raise ValueError("ObserveRebind requires hot settings and a separate Reflex run")
    if changes:
        import carrier_capture
        if args.native or not args.capture_seconds:
            raise ValueError("Hot settings require a DEV Carrier capture")
        carrier_capture.hot_schedule(changes, args.capture_seconds)
    bridge_support = bool(args.bridge_support or args.reshade_bridge_directory)
    official_carrier = getattr(args, "official_carrier_directory", None)
    wgl = getattr(args, "wgl_component", None)
    no_wgl = getattr(args, "no_wgl_proxy", False)
    depth_gl = getattr(args, "source_depth_gl", 0)
    if depth_gl not in (0, 1, 2):
        raise ValueError("SourceDepthGL requires 0, 1 or 2")
    if args.native and (args.candidate or args.ini or args.stats or args.capture_seconds or bridge_support or official_carrier
                        or args.fullscreen_mode or wgl or no_wgl or depth_gl):
        raise ValueError("Native control cannot use carrier inputs or telemetry")
    if not args.native and not args.candidate:
        raise ValueError("Select -Native or provide -CandidateDirectory")
    game = guard._plain_path(args.game)
    bits = 32 if args.architecture == "x86" else 64
    backend = getattr(args, "video_backend", "wgl")
    exe, libs, archives = game_files(game, bits, backend)
    if args.process_dpi_aware:
        check_dpi_compatibility([exe] if args.native else [exe, out / PROCESSOR])
    region = None
    if args.hdr_region_dll:
        import hdr_region
        region = hdr_region.prepare(ROOT, args.hdr_region_dll)
    if not (game / f"bin{bits}/zlib1.dll").is_file():
        raise FileNotFoundError(f"Missing Xonotic bin{bits}/zlib1.dll")
    candidate = project_path(args.candidate) if args.candidate else None
    depot = project_path(args.reshade_bridge_directory) if args.reshade_bridge_directory else None
    stock = bool(depot and official_layout(depot))
    if bool(wgl) != (stock and not no_wgl) or (no_wgl and not stock):
        raise ValueError("Expected matching official WGL component selection")
    if official_carrier:
        official_carrier = project_path(official_carrier)
    links = list(candidate_links(candidate, bits, bridge_support, depot, official_carrier)) if candidate else []
    stats = bool(candidate and (args.stats or args.capture_seconds or os.environ.get("NR_NEXUS_BRIDGE_STATS") == "1"))
    hosts, bridge = [], None
    if candidate:
        indexed = {Path(item["relative"]): item for item in links}
        for key, host_bits in ((PROCESSOR.parent / "dxgi.dll", 64), (Path("opengl32.dll"), bits)):
            item = indexed[key]
            if not any(h["path"] == item["source"] for h in hosts):
                hosts.append(verified_host(item["source"], host_bits, item["sha256"], bridge_support))
        bridge = verified_bridge(candidate, indexed, bits, stats)
        if wgl:
            links.extend(component_links(candidate, bridge, wgl, bits))
    if args.capture_seconds:
        import carrier_capture
        monitor = PROCESSOR.parent / carrier_capture.MONITOR
        if not any(Path(item["relative"]) == monitor for item in links):
            raise ValueError("Carrier capture requires the candidate's x64 PresentMon helper")
    assets = []
    for path in [*libs, *archives]:
        info = guard._plain_path(path, file=True).stat()
        asset = image(path, bits) if backend == "sdl" and path.suffix.lower() == ".dll" else dict(path=str(path))
        assets.append(dict(asset, size=info.st_size, modified_ns=info.st_mtime_ns))
    return dict(source=image(exe, bits), video_backend=backend, demo=demo_identity(archives, args.packets),
                output_directory=str(out), staging_executable=str(out / PROCESSOR) if candidate else None,
                bridge_support=bridge_support and not stock, hosts=hosts, bridge=bridge,
                **({"wgl_component": wgl} if wgl else {}), **({"no_wgl_proxy": True} if no_wgl else {}),
                **({"source_depth_gl": depth_gl} if depth_gl else {}),
                assets=assets,
                width=args.width, height=args.height, display_mode=args.display_mode, runs=args.runs, timeout=args.timeout,
                fullscreen_mode=args.fullscreen_mode, process_dpi_aware=args.process_dpi_aware, hdr_region=region,
                realtime=args.realtime, source_fps=args.source_fps, vsync=args.vsync, capture=args.capture,
                native=args.native, bridge_stats=stats,
                capture_seconds=args.capture_seconds, reflex=args.reflex,
                settings=carrier_settings(project_path(args.ini) if args.ini else None) if candidate else {},
                links=links, **({"hot_settings": changes} if changes else {}),
                **({"observe_rebind": True} if observe_rebind else {}))


def command(plan, out):
    source = Path(plan["source"]["path"])
    fullscreen = plan["display_mode"] != "windowed"
    desktop_mode = plan["display_mode"] == "desktopfullscreen"
    argv = [str(source), "-basedir", str(source.parent), "-userdir", str(out / "user"),
            "-fullscreen" if fullscreen else "-window", "-width", str(plan["width"]), "-height", str(plan["height"]),
            "-condebug", "-nosound", "-nocdaudio", "-nojoy", "-noforcemparms",
            "+vid_fullscreen", str(int(fullscreen)), "+vid_desktopfullscreen", str(int(desktop_mode)),
            "+vid_vsync", "1" if plan["vsync"] == "on" else "0",
            "+cl_curl_enabled", "0", "+r_texture_dds_load", "1",
            "+cl_allow_uidtracking", "0", "+cl_allow_uidranking", "0", "+cl_allow_uid2name", "0",
            "+net_address", "127.0.0.1", "+net_address_ipv6", "::1",
            "+cl_playerdetailreduction", "0", "+developer", "1", "+log_file_stripcolors", "1"]
    if not plan["native"]:
        argv += ["-gl_driver", str(out / "opengl32.dll")]
    if plan["realtime"]:
        # Keep equal quality at all source caps. Zero disables the game's limiter.
        argv += ["+cl_maxfps", str(plan["source_fps"]), "+cl_minfps", "0", "-demo", plan["demo"]["benchmark_name"]]
    else:
        if plan["runs"] > 1:
            argv += ["-benchmarkruns_skipfirst"]
        argv += ["-benchmarkruns", str(plan["runs"]), "-benchmark", plan["demo"]["benchmark_name"]]
    # Keep the same command-line constraints for comparable WGL and SDL runs.
    if len(argv) > 50 or not all(arg.isascii() for arg in argv):
        raise ValueError("Use ASCII paths and at most 50 arguments for the stock Xonotic fixture")
    return argv


def child_environment(plan, out):
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith("RESHADE_")}
    if plan.get("video_backend") == "sdl":
        # Do not allow an inherited override to load a different SDL or GL driver.
        for name in ("SDL_DYNAMIC_API", "SDL_VIDEODRIVER", "SDL_VIDEO_GL_DRIVER"):
            env.pop(name, None)
    source = plan["source"]
    libs = Path(source["path"]).parent / f"bin{source['bits']}"
    env.update(TEMP=str(out), TMP=str(out), TMPDIR=str(out),
               PATH=str(libs) + os.pathsep + env["PATH"],
               NR_NEXUS_BRIDGE_STATS="1" if plan["bridge_stats"] else "0")
    if plan["process_dpi_aware"]:
        check_dpi_compatibility([source["path"]] if plan["native"] else [source["path"], out / PROCESSOR])
        # Experimental and scoped to this launch tree. Carrier can inherit it.
        env["__COMPAT_LAYER"] = "HIGHDPIAWARE"
    return env


def benchmark(text, argv, runs):
    rows = []
    for line in text.splitlines():
        if not line.strip():
            continue
        match = RESULT.fullmatch(line.strip())
        if not match or match[1] != argv[-1] or match[2].strip().casefold() != subprocess.list2cmdline(argv).casefold():
            raise ValueError("Missing or mismatched Xonotic benchmark identity")
        run, frames, seconds, fps = int(match[3]), int(match[4]), float(match[5]), float(match[6])
        if (run != len(rows) + 1 or min(frames, seconds, fps) <= 0
                or not math.isclose(frames / seconds, fps, rel_tol=.0001)):
            raise ValueError("Invalid timedemo run, frame count or throughput")
        rows.append(dict(run=run, frames=frames, seconds=seconds, fps=fps, one_second_min=int(match[7]),
                         one_second_avg=int(match[8]), one_second_max=int(match[9]), intervals=int(match[10])))
    if len(rows) != runs:
        raise ValueError(f"Expected {runs} runs, found {len(rows)}")
    measured = rows[1:] if runs > 1 else rows
    return dict(runs=rows, warmup_runs=runs - len(measured),
                median_timedemo_fps=statistics.median(row["fps"] for row in measured),
                aggregate_timedemo_fps=sum(row["frames"] for row in measured) / sum(row["seconds"] for row in measured))


def gl_evidence(text, plan, out):
    backend = plan.get("video_backend", "wgl")
    label = backend.upper()
    evidence = {}
    graphics = text
    if backend == "sdl":
        # vid_sdl.c logs versions before SDL_GL_LoadLibrary. Only the final
        # attempt may supply GL and video-mode evidence. DLLs are checked live.
        linked = re.findall(r"Linked against SDL version (2\.\d+\.\d+)\b", text)
        running = re.findall(r"Using SDL library version (2\.\d+\.\d+)\b", text)
        if not linked or len(linked) != len(running) or "Loading OpenGL driver " in text:
            raise ValueError("Missing or conflicting SDL driver evidence")
        evidence["sdl"] = dict(linked=linked[-1], runtime=running[-1], attempts=len(running))
        graphics = text.rpartition("Using SDL library version ")[2]
    for key in ("GL_RENDERER", "GL_VENDOR", "GL_VERSION", "Video Mode"):
        values = re.findall(re.escape(key) + r": ([^\r\n]+)", graphics)
        if not values:
            raise ValueError(f"Missing {label} evidence: {key}")
        evidence[key] = values[-1].strip()
    expected = "opengl32.dll" if plan["native"] else str(out / "opengl32.dll")
    drivers = re.findall(r"Loading OpenGL driver ([^\r\n]+)", text)
    size = re.match(r"(window|fullscreen) (\d+)x(\d+)x(\d+)x(\d+(?:\.\d+)?)hz\b", evidence["Video Mode"])
    if not size or (backend == "wgl" and (not drivers or drivers[-1].strip().casefold() != expected.casefold())):
        raise ValueError(f"{label} driver mismatch or missing video mode")
    mode, w, h, bpp, hz = size.groups()
    width, height = int(w), int(h)
    requested = plan["display_mode"]
    desktop_values = [bool(int(v)) for v in re.findall(r'"vid_desktopfullscreen" is "([01])"', text)]
    if (mode == "fullscreen") != (requested != "windowed"):
        raise ValueError(f"Unexpected {label} window/fullscreen mode")
    if mode == "fullscreen" and (not desktop_values or any(v != (requested == "desktopfullscreen")
                                                          for v in desktop_values)):
        raise ValueError(f"Unconfirmed {label} vid_desktopfullscreen setting")
    matched = (width, height) == (plan["width"], plan["height"])
    # Both Windows video backends use AdjustWindowBounds for windowed mode.
    # Desktop fullscreen replaces both dimensions with the initial desktop mode.
    clamped = mode == "window" and (width, height) == (plan["width"], plan["height"] - 2)
    if not width or not height or not (matched or clamped or requested == "desktopfullscreen"):
        raise ValueError(f"Unexpected {label} resolution")
    return dict(driver=expected if backend == "wgl" else None, width=width, height=height, vsync=vsync_evidence(text, plan),
                requested_mode=requested, requested_size=[plan["width"], plan["height"]],
                requested_size_matched=matched, engine_mode=mode, engine_bpp=int(bpp),
                engine_refresh_hz=float(hz) or None, desktop_fullscreen_cvar=desktop_values[-1] if desktop_values else None,
                exclusive_fullscreen=None, **evidence)


def vsync_evidence(text, plan):
    # vid_wgl.c computes vid_vsync && !cls.timedemo && qwglSwapIntervalEXT.
    # The cvar and extension alone do not reveal the driver or physical output interval.
    values = re.findall(r'"vid_vsync" is "([01])"', text)
    samples = re.findall(r'"vid_vsync" is "([01])"', text.partition("CL_SignonReply: 4")[2])
    fps = re.findall(r'"cl_maxfps" is "([\d.]+)"', text)
    extension = re.findall(r"checking for WGL_EXT_swap_control\.\.\.\s*([^\r\n]+)", text)
    sdl = plan.get("video_backend") == "sdl"
    supported = extension[-1].strip() == "enabled" if extension and not sdl else None
    cvar = bool(int(values[-1])) if values else None
    policy = None
    if not plan["realtime"]:
        policy = False
    elif (sdl or supported is True) and cvar is not None:
        policy = cvar
    return dict(requested=plan["vsync"], cvar=cvar, after_signon=[bool(int(v)) for v in samples],
                cl_maxfps=float(fps[-1]) if fps else None, swap_control=supported,
                timedemo_forces_off=not plan["realtime"], engine_policy=policy,
                observed_wgl_interval=None, observed_physical_sync_interval=None)


def trace_summary(path, identity, bits, *, sample=None):
    from bridge_metrics import reduce_bridge
    scope = {}
    if sample:
        directory = path.parent.parent / "carrier-capture"
        scope = dict(wires=[directory / "presentmon.npm1"], chain=sample["presentmon"]["chain"],
                     session_qpc=sample["session"]["session_qpc"], start_qpc=sample["start_qpc"],
                     end_qpc=sample["end_qpc"])
    report = reduce_bridge(path, source_pid=identity["source_pid"], processor_pid=identity["pid"],
                           generation=identity["generation"], **scope)
    if len(report["sessions"]) != 1:
        raise ValueError("Missing or ambiguous bridge trace session")
    metrics = report["sessions"][0]
    if sample and sample.get("hot_settings"):
        metrics.update(sample_kind="hot_transitions", steady_state=False)
        if sample.get("observe_rebind"):
            metrics["display"] = dict(available=False, reason="hot_transitions",
                                      segments=sample["presentmon"]["segments"])
    header = metrics["session"]
    if (header["source_bits"] != bits
            or "source_window" in header and header["source_window"] != identity["source_hwnd"]):
        raise ValueError("Unexpected bridge source bitness or window")
    if (metrics["active_frames"] < 2 or metrics["excluded"].get("nonmonotonic")
            or metrics["excluded"].get("invalid_or_incomplete")):
        raise ValueError("Missing or invalid bridge transfers for the verified carrier")
    return metrics


def carrier_config(plan, out):
    hashes = {}
    for item in plan["links"]:
        path = guard._plain_path(out / item["relative"], file=True)
        if not path.samefile(item["source"]):
            raise ValueError("Not the registered test input: " + str(path))
        hashes[str(path)] = item["sha256"]
    bits = plan["source"]["bits"]
    frontend = carrier_guard.BRIDGE32 if bits == 32 else carrier_guard.BRIDGE
    optional = {"nexus-temporal.dll", "nexus-ffx-dx12.dll", "nvngx_dlss.dll", "nvngx_dlssnr.dll",
                "nvngx_vsr.dll", "nvngx_truehdr.dll", "frayxel_d3d12.dll"}
    return dict(carrier=dict(executable=str(out / PROCESSOR), frontend=str(out / frontend),
                             source_host=str(out / "opengl32.dll"), source_log=str(out / "ReShade.log"),
                             api="opengl", game_sha256=plan["source"]["sha256"], source_bits=bits,
                             addon=ADDON, hashes=hashes, optional=[p for p in hashes if Path(p).name in optional]))


def source_ini(fullscreen_mode, *, upgrade_d3d9=False, wgl=None, early_only=False, depth_gl=0, depth_dx9=0):
    ini = COMMON_INI + "[NR-Nexus-Bridge]\nEnabled=1\n"
    if depth_gl not in (0, 1, 2):
        raise ValueError("SourceDepthGL requires 0, 1 or 2")
    if depth_gl:
        ini += f"SourceDepthGL={depth_gl}\n"
    if type(depth_dx9) is not int or depth_dx9 not in (0, 1, 2):
        raise ValueError("SourceDepthDX9 requires 0, 1 or 2")
    if depth_dx9:
        ini += f"SourceDepthDX9={depth_dx9}\n"
    if upgrade_d3d9:
        ini += "UpgradeD3D9=1\n"
    if fullscreen_mode is not None:
        ini += f"[RenoDX.DLSS5]\nNRFullscreenMode={FULLSCREEN_MODES[fullscreen_mode]}\n"
    if wgl:
        if not early_only:
            ini += f"[PROXY]\nEnableProxyLibrary=1\nProxyLibrary={wgl['dll']}\n"
        # The installed OpenGL companion observes native requests even in Follow.
        if not early_only or fullscreen_mode in ("borderless", "auto"):
            ini += f"[ADDON]\nLoadFromDllMain={wgl['dll']}\n"
    return ini


def setup(out, plan, stack):
    source = plan["source"]
    for item in [source, *plan["assets"]]:
        handle, _ = guard._open_reader(item["path"])
        stack.callback(guard._kernel.CloseHandle, handle)
        if "sha256" in item and runner.sha(item["path"]) != item["sha256"]:
            raise ValueError("Source image changed before launch: " + item["path"])
    (out / "user/data").mkdir(parents=True)
    (out / "user/data/quake.rc").write_text(OFFLINE_RC, encoding="ascii")
    demo = plan["demo"]
    if demo["prefix_packets"]:
        data, _ = short_demo(demo["path"], demo["name"], demo["prefix_packets"])
        target = out / "user/data" / SHORT_DEMO
        target.parent.mkdir()
        target.write_bytes(data)
        if runner.sha(target) != demo["benchmark_sha256"]:
            raise ValueError("Timedemo prefix differs from preflight")
        handle, _ = guard._open_reader(target)
        stack.callback(guard._kernel.CloseHandle, handle)
    if plan["native"]:
        return None
    cfg = carrier_config(plan, out)
    stack.enter_context(carrier_guard.fixed_inputs(cfg))
    with (out / "ReShade.ini").open("x", encoding="ascii") as stream:
        stream.write(source_ini(plan["fullscreen_mode"], wgl=plan.get("wgl_component"),
                                depth_gl=plan.get("source_depth_gl", 0)))
    with (out / PROCESSOR.parent / "ReShade.ini").open("x", encoding="ascii") as stream:
        stream.write(COMMON_INI + "[RenoDX.DLSS5.Update]\nAutoCheck=0\n[RenoDX.DLSS5]\n")
        for key, value in plan["settings"].items():
            stream.write(f"{key}={value}\n")
    return cfg


def verify_modules(paths, native, out):
    system = {Path(os.environ["WINDIR"]) / folder / "opengl32.dll" for folder in ("System32", "SysWOW64")}
    loaded = {Path(path) for path in paths}
    drivers = {p for p in loaded if p.name.casefold() == "opengl32.dll"}
    expected = set() if native else {out / "opengl32.dll"}
    if not drivers & system or drivers - system != expected:
        raise RuntimeError(f"Unexpected WGL driver mappings: {drivers}")
    if native and any(p.suffix.lower() in {".addon", ".addon32", ".addon64"}
                      or p.name.casefold().startswith(("reshade", "nexus-")) for p in loaded):
        raise RuntimeError("Unexpected add-on or ReShade image in native control")
    return sorted(map(str, drivers))


def find_window(proc, owned, deadline, *, sdl_console=None):
    while proc.poll() is None and time.monotonic() < deadline:
        if sdl_console is not None:
            # SDL can create a temporary GL window before the game context.
            # Wait for the engine's completed video mode before binding HWND.
            text = sdl_console.read_text(encoding="utf-8", errors="replace") if sdl_console.is_file() else ""
            _, version, current = text.rpartition("Using SDL library version ")
            if not version or "GL_VERSION: " not in current or "Video Mode: " not in current:
                time.sleep(.1)
                continue
        matches = [w for w in desktop.windows(owned["path"])
                   if w["pid"] == owned["pid"] and w["created"] == owned["created"]
                   and Path(w["path"]) == Path(owned["path"])
                   and "xonotic" in w["title"].casefold()]
        if len(matches) > 1:
            raise RuntimeError("Ambiguous Xonotic game windows")
        if matches and desktop.window_alive(matches[0]):
            return matches[0]
        time.sleep(.1)
    raise RuntimeError(f"Missing owned Xonotic window, process status {proc.poll()}")


def activate_source(window, out, stage):
    receipt = dict(time=runner.stamp(), stage=stage, pid=window["pid"], hwnd=window["hwnd"], ok=False)
    path = out / ("activation.json" if stage == "startup" else "capture-activation.json")
    try:
        active = desktop.ensure_foreground(window)
    except Exception as error:
        # The shared diagnostics include previously active, unrelated HWNDs.
        # Keep only the result of attempting to activate our own source.
        details = getattr(error, "diagnostics", None) or {}
        last = details.get("last_attempt") or {}
        receipt.update(reason=type(error).__name__, attempts=details.get("attempts"),
                       visible=last.get("target", {}).get("visible"), minimized=last.get("target", {}).get("minimized"),
                       **{key: last.get(key) for key in ("attach_error", "bring_error", "set_foreground_error",
                                                        "bring_to_top", "set_foreground")})
        runner.dump(path, receipt)
        raise
    receipt.update(ok=True, elapsed_ms=active.get("elapsed_ms"), result=active.get("activation", {}).get("result"))
    runner.dump(path, receipt)
    return receipt


class MonitorInfo(ct.Structure):
    _fields_ = [("cbSize", wt.DWORD), ("rcMonitor", wt.RECT), ("rcWork", wt.RECT),
                ("dwFlags", wt.DWORD), ("szDevice", wt.WCHAR * 32)]


class DisplayMode(ct.Structure):
    # DEVMODEW, display-device variant. No private driver payload.
    _fields_ = [("device", wt.WCHAR * 32), ("spec", wt.WORD), ("driver", wt.WORD), ("size", wt.WORD),
                ("extra", wt.WORD), ("fields", wt.DWORD), ("position", wt.POINT), ("orientation", wt.DWORD),
                ("fixed", wt.DWORD), ("printer", wt.SHORT * 5), ("form", wt.WCHAR * 32), ("log_pixels", wt.WORD),
                ("bits", wt.DWORD), ("width", wt.DWORD), ("height", wt.DWORD), ("flags", wt.DWORD),
                ("frequency", wt.DWORD), ("remaining", wt.DWORD * 8)]


def display_mode(device, selector):
    read = desktop.u.EnumDisplaySettingsW
    read.argtypes, read.restype = [wt.LPCWSTR, wt.DWORD, ct.POINTER(DisplayMode)], wt.BOOL
    mode = DisplayMode()
    mode.size = ct.sizeof(mode)
    if not read(device, selector, ct.byref(mode)) or not mode.width or not mode.height:
        return None
    # 0 and 1 stand for the hardware default, not a measured refresh rate.
    return dict(width=mode.width, height=mode.height, bits=mode.bits, flags=mode.flags,
                frequency=mode.frequency, hz=mode.frequency if mode.frequency > 1 else None)


def display_snapshot():
    # Enumerate monitors rather than assuming the eventual game window will
    # be on the primary one. No unrelated HWND is examined.
    monitors, displays = [], {}
    callback = ct.WINFUNCTYPE(wt.BOOL, wt.HANDLE, wt.HDC, ct.POINTER(wt.RECT), wt.LPARAM)

    @callback
    def collect(monitor, dc, bounds, data):
        monitors.append(monitor)
        return True

    u = desktop.u
    u.EnumDisplayMonitors.argtypes = [wt.HDC, ct.POINTER(wt.RECT), callback, wt.LPARAM]
    u.GetMonitorInfoW.argtypes = [wt.HANDLE, ct.POINTER(MonitorInfo)]
    u.GetDpiForSystem.argtypes, u.GetDpiForSystem.restype = [], wt.UINT
    if not u.EnumDisplayMonitors(None, None, collect, 0) or not monitors:
        raise RuntimeError("No active display boundary")
    for monitor in monitors:
        info = MonitorInfo()
        info.cbSize = ct.sizeof(info)
        if not u.GetMonitorInfoW(monitor, ct.byref(info)) or not info.szDevice or info.szDevice in displays:
            raise RuntimeError("Missing or ambiguous active display")
        rect = info.rcMonitor
        displays[info.szDevice] = dict(primary=bool(info.dwFlags & 1), rect=[rect.left, rect.top, rect.right, rect.bottom],
                                       current=display_mode(info.szDevice, 0xffffffff),
                                       registry=display_mode(info.szDevice, 0xfffffffe))
    return dict(time=runner.stamp(), system_dpi=u.GetDpiForSystem(), monitors=displays)


def display_restored(before, after):
    if (before["monitors"].keys() != after["monitors"].keys() or before["system_dpi"] != after["system_dpi"]):
        return False
    if (not before["system_dpi"] or not before["monitors"] or
            any(not row["current"] or not row["registry"] for boundary in (before, after)
                for row in boundary["monitors"].values())):
        return None
    return before["monitors"] == after["monitors"]


def window_geometry(window):
    """Observe the specific HWND in the runner's per-monitor DPI context."""
    if not desktop.window_alive(window):
        raise RuntimeError("Display window identity changed")
    hwnd, u = window["hwnd"], desktop.u
    u.MonitorFromWindow.argtypes, u.MonitorFromWindow.restype = [wt.HWND, wt.DWORD], wt.HANDLE
    u.GetMonitorInfoW.argtypes = [wt.HANDLE, ct.POINTER(MonitorInfo)]
    u.GetWindowRect.argtypes = [wt.HWND, ct.POINTER(wt.RECT)]
    u.GetWindowLongW.argtypes, u.GetWindowLongW.restype = [wt.HWND, ct.c_int], wt.LONG
    u.GetClassLongW.argtypes, u.GetClassLongW.restype = [wt.HWND, ct.c_int], wt.DWORD
    u.GetDpiForWindow.argtypes, u.GetDpiForWindow.restype = [wt.HWND], wt.UINT
    u.GetWindowDpiAwarenessContext.argtypes, u.GetWindowDpiAwarenessContext.restype = [wt.HWND], wt.HANDLE
    u.GetAwarenessFromDpiAwarenessContext.argtypes = [wt.HANDLE]
    monitor, info, frame = u.MonitorFromWindow(hwnd, 0), MonitorInfo(), wt.RECT()
    info.cbSize = ct.sizeof(info)
    if not monitor or not u.GetMonitorInfoW(monitor, ct.byref(info)) or not u.GetWindowRect(hwnd, ct.byref(frame)):
        raise RuntimeError("Cannot identify the window's display or bounds")
    client = list(desktop.client_screen_rect(window))
    style, ex_style = (u.GetWindowLongW(hwnd, key) & 0xffffffff for key in (-16, -20))
    ct.set_last_error(0)
    class_style = u.GetClassLongW(hwnd, -26)  # GCL_STYLE
    if not class_style and ct.get_last_error():
        class_style = None
    dpi = u.GetDpiForWindow(hwnd)
    awareness = u.GetAwarenessFromDpiAwarenessContext(u.GetWindowDpiAwarenessContext(hwnd))
    if not dpi or not desktop.window_alive(window):
        raise RuntimeError("Display window identity changed")
    rect = info.rcMonitor
    bounds = [rect.left, rect.top, rect.right, rect.bottom]
    return dict(pid=window["pid"], hwnd=hwnd, dpi=dpi, dpi_scale=dpi / 96,
                style=style, ex_style=ex_style, class_style=class_style,
                cs_owndc=bool(class_style & 0x20) if class_style is not None else None,
                cs_classdc=bool(class_style & 0x40) if class_style is not None else None,
                clip_children=bool(style & 0x02000000), clip_siblings=bool(style & 0x04000000),
                dpi_awareness={0: "unaware", 1: "system", 2: "per_monitor"}.get(awareness),
                popup=bool(style & 0x80000000), topmost=bool(ex_style & 8),
                window_rect=[frame.left, frame.top, frame.right, frame.bottom],
                client_rect=client, client_size=[client[2] - client[0], client[3] - client[1]],
                monitor=dict(device=info.szDevice, primary=bool(info.dwFlags & 1), rect=bounds,
                             size=[rect.right - rect.left, rect.bottom - rect.top]),
                client_equals_monitor=client == bounds)


def wgl_device_context(text, source, child, *, sdl=False):
    """Attribute the game's WGL HDC only to a unique active, bound context.

    ReShade's wgl_swapchain::on_present logs the source process GetClientRect.
    Never pass foreign HDCs to GDI or substitute that rect for a sampled frame.
    """
    owners = [match.groups() for match in carrier_guard.MARKER.finditer(text)]
    expected = (str(source["pid"]), str(source["hwnd"]), "opengl", str(child["pid"]), str(child["generation"]))
    if owners != [expected]:
        return dict(available=False, reason="ambiguous_or_unbound_source")
    formats = [(int(dc, 16), int(index)) for dc, index in
               re.findall(r"wglSetPixelFormat\(hdc = ([\da-fA-F]+), iPixelFormat = (\d+),", text)]
    contexts = {int(dc, 16) for dc in re.findall(r"wglCreate(?:Layer)?Context(?:AttribsARB)?\(hdc = ([\da-fA-F]+)[,)]", text)}
    sizes = [(int(dc, 16), int(w), int(h)) for dc, w, h in
             re.findall(r"Resizing device context ([\da-fA-F]+) to (\d+)x(\d+)", text)]
    if sdl:
        # Ignore only extra bootstrap HDCs that never hosted a ReShade
        # swapchain. Never select a game HDC by log ordering or size alone.
        resized = {dc for dc, _, _ in sizes}
        if len(resized) != 1 or not resized <= contexts or 0 in resized:
            return dict(available=False, reason="ambiguous_or_missing_sdl_context")
        active = next(iter(resized))
        requests = {index for dc, index in formats if dc == active}
        return dict(available=True, source="ReShade.log/SDL", hdc=f"0x{active:X}",
                    other_context_dcs=len(contexts - resized),
                    requested_pixel_format=next(iter(requests)) if len(requests) == 1 else None,
                    source_client_sizes=[[w, h] for _, w, h in sizes])
    if (len(set(formats)) != 1 or not formats[0][0] or not sizes or
            contexts != {formats[0][0]} or {dc for dc, _, _ in sizes} != contexts):
        return dict(available=False, reason="ambiguous_or_missing_wgl_context")
    return dict(available=True, source="ReShade.log/WGL", hdc=f"0x{formats[0][0]:X}",
                requested_pixel_format=formats[0][1], source_client_sizes=[[w, h] for _, w, h in sizes],
                missing_owndc_warning=any(int(hwnd, 16) == source["hwnd"] for hwnd in re.findall(
                    r"Window class style of window ([\da-fA-F]+) is missing 'CS_OWNDC'", text)))


def visible_roi(geometry):
    # The game's DPI-virtualized client can extend far beyond the actual monitor.
    left, top, right, bottom = geometry["client_rect"]
    ml, mt, mr, mb = geometry["monitor"]["rect"]
    x, y = max(left, ml), max(top, mt)
    width, height = min(right, mr) - x, min(bottom, mb) - y
    if width < 64 or height < 64:
        raise RuntimeError("Insufficient visible client area for HDR observation")
    w, h = min(1920, width * 3 // 4), min(1080, height * 3 // 4)
    return x - left + (width - w) // 2, y - top + (height - h) // 2, w, h


class RegionRun:
    """Own a separate protected review inside the PowerShell fixture lifecycle."""
    def __init__(self, out, plan):
        self.out, self.plan = out, plan
        self.collectors_stopped, self.restored = True, False

    def __enter__(self):
        self.run = runner.output_lifecycle.open_game_capture(ROOT, self.out / "hdr-region")
        return self

    def bind(self, cfg):
        import hdr_region
        target = self.run / "target.json"
        runner.dump(target, dict(executable=self.plan["source"]["path"], hdr_region=self.plan["hdr_region"],
                                 carrier=cfg["carrier"] if cfg else None, inputs_sha256=runner.sha(self.out / "inputs.json")))
        files = [dict(name=p.name, sha256=runner.sha(p)) for p in (Path(__file__), Path(hdr_region.__file__))]
        runner.dump(self.run / "source-manifest.json", dict(files=files, target_sha256=runner.sha(target)))

    def observe(self, proc, window, carrier, output):
        import hdr_region
        def verify():
            if (proc.pid != window["pid"] or proc.poll() is not None
                    or not desktop._same_handle(int(proc._handle), window)):
                raise RuntimeError("HDR observation lost the original Xonotic handle")
            if carrier:
                carrier.require_current()
            desktop.require_foreground(window, "Xonotic HDR observation")

        verify()
        runner.dump(self.run / "owned-process.json", window)
        if carrier:
            path = guard._plain_path(self.out / "carrier-process.json", file=True)
            runner.dump(self.run / "carrier-process.json", json.loads(path.read_text(encoding="utf-8")))
        receipt = hdr_region.capture(self.run, window, self.plan["hdr_region"], label="gameplay",
                                     carrier=carrier.identity if carrier else None, roi=visible_roi(window_geometry(window)))
        verify()
        if carrier:
            hwnd = receipt["output_hwnd"]
            if output and output["hwnd"] != hwnd:
                raise RuntimeError("Carrier output changed after the measured sample")
            return window_geometry(dict(carrier.identity, hwnd=hwnd))
        return None

    def __exit__(self, kind, error, traceback):
        unlaunched = not (self.out / "launch.json").exists()
        finished = runner.output_lifecycle.finish_game_capture(
            self.run, "Failed" if kind else "Passed", collectors_stopped=self.collectors_stopped,
            game_exited=unlaunched or (self.out / "exit.json").is_file(),
            originals_restored=unlaunched or self.restored)
        if not finished and kind is None:
            raise RuntimeError("Xonotic HDR observation awaits verified recovery")


def record_transfer(binding, sample, out):
    import carrier_capture
    session = sample["session"]
    carrier_capture.check_binding(binding, sample["source"], sample["output"], session)
    # A valid transfer is useful even when PresentMon cannot resolve a display
    # chain. Keep it separate from the successful capture boundary.
    count = sample.get("source_frames", 0)
    if count > 0:
        runner.dump(out / "capture-transfer.json", dict(
            time=runner.stamp(), source="carrier-capture/capture.json", capture_ok=sample["ok"],
            source_pid=session["source_pid"], source_hwnd=session["source_window"],
            processor_pid=session["processor_pid"], output_hwnd=session["output_window"],
            generation=session["generation"], session_qpc=session["session_qpc"],
            source_size=[session["width"], session["height"]], format=session["format"],
            output_size=[session["output_width"], session["output_height"]], source_frames=count,
            first_sequence=sample["first_sequence"], last_sequence=sample["last_sequence"]))


def capture_carrier(plan, window, carrier, out, deadline, region=None):
    import carrier_capture
    identity = carrier.identity
    executable = Path(identity["path"])
    binding = dict(source=window, child=identity, api=carrier_capture.SOURCE_API["opengl"],
                   bits=plan["source"]["bits"], offset=0)
    seconds = plan["capture_seconds"]
    startup = min(20, deadline - time.monotonic() - seconds)
    if startup <= 0:
        raise TimeoutError("Insufficient time remaining for the requested sample")
    args = argparse.Namespace(source_pid=window["pid"], source_created=window["created"],
                              carrier=executable, generation=identity["generation"], binding=binding,
                              jsonl=executable.with_name("NR-Nexus-Bridge.jsonl"),
                              presentmon=executable.parent / carrier_capture.MONITOR, output=out / "carrier-capture",
                              dev="required", warmup_frames=30, timeout=startup, seconds=seconds,
                              reflex=plan["reflex"])
    if plan.get("hot_settings"):
        args.hot_settings = plan["hot_settings"]
    if plan.get("observe_rebind"):
        args.observe_rebind = True
    carrier.require_current()
    desktop.require_foreground(window, "carrier capture")
    runner.dump(out / "collecting.json", dict(time=runner.stamp()))
    if region:
        region.collectors_stopped = False
    try:
        try:
            sample = carrier_capture.capture(args)
        finally:
            carrier_capture.ensure_collectors_stopped(args.output, binding)
            runner.dump(out / "collectors-stopped.json", dict(time=runner.stamp()))
            if region:
                region.collectors_stopped = True
    except Exception as error:
        report = args.output / "capture.json"
        if report.is_file():
            try:
                record_transfer(binding, json.loads(report.read_text(encoding="utf-8")), out)
            except (KeyError, ValueError, RuntimeError, OSError) as issue:
                error.add_note("Transfer evidence unavailable: " + type(issue).__name__)
        raise
    carrier.require_current()
    record_transfer(binding, sample, out)
    carrier_capture.check_windows(sample["source"], sample["output"])
    if not sample["ok"] or sample["end_qpc"] - sample["start_qpc"] != seconds * sample["session"]["frequency"]:
        raise RuntimeError("Carrier sample did not cover the requested interval")
    return window_geometry(sample["output"])


def wait_after_failed_sample(proc, window, carrier, out, deadline, error):
    # Both -demo and -benchmark are finite. Avoid interrupting playback with
    # WM_CLOSE while the game is still presenting. Never extend its deadline.
    failure = dict(time=runner.stamp(), error=type(error).__name__, wait="not_started")
    try:
        if (out / "collectors-stopped.json").is_file() and proc.poll() is None:
            if proc.pid != window["pid"] or not desktop._same_handle(int(proc._handle), window):
                raise RuntimeError("Original handle changed")
            carrier.require_current()
            desktop.require_foreground(window, "sample failure recovery")
            failure["wait_seconds"] = max(0, deadline - time.monotonic())
            failure["status"] = proc.wait(timeout=failure["wait_seconds"])
            failure["wait"] = "automatic_exit"
    except subprocess.TimeoutExpired:
        failure["wait"] = "deadline"
    except (OSError, RuntimeError) as problem:
        failure.update(wait="unconfirmed_identity_or_foreground", reason=type(problem).__name__)
    runner.dump(out / "capture-failure.json", failure)


def capture(proc, window, carrier, out, deadline, plan, region=None):
    console = out / "user/data/qconsole.log"
    marker = f"Playing demo {plan['demo']['benchmark_name']}."
    while proc.poll() is None and time.monotonic() < deadline:
        if console.is_file():
            text = console.read_text(encoding="utf-8", errors="replace")
            # Signon 4 is the first world update. Do not collect the startup image.
            _, playing, current = text.rpartition(marker)
            if playing and "CL_SignonReply: 4" in current:
                index = text.count(marker)
                time.sleep(.35)
                if carrier:
                    carrier.require_current()
                activation = activate_source(window, out, "capture")
                source_begin = window_geometry(window)
                runner.dump(out / "capture-start.json", dict(time=runner.stamp(), demo_run=index,
                            source=source_begin, signon=4, desktop=display_snapshot()))
                output_end = None
                if plan["capture"]:
                    metrics = desktop.capture(window, out / "window.png", activate=False)
                    runner.dump(out / "capture.json", dict(time=runner.stamp(), source=window, metrics=metrics))
                if plan["capture_seconds"]:
                    try:
                        output_end = capture_carrier(plan, window, carrier, out, deadline, region)
                    except Exception as error:
                        wait_after_failed_sample(proc, window, carrier, out, deadline, error)
                        raise
                if region:
                    # Keep desktop duplication and PNG conversion outside the measured interval.
                    output_end = region.observe(proc, window, carrier, output_end)
                if carrier:
                    carrier.require_current()
                source_end = window_geometry(window)
                desktop.require_foreground(window, "capture completion")
                if console.read_text(encoding="utf-8", errors="replace").count(marker) != index:
                    raise RuntimeError("Demo restarted during the sample")
                runner.dump(out / "capture-boundary.json", dict(time=runner.stamp(), demo_run=index,
                            source_begin=source_begin, source_end=source_end, output_end=output_end,
                            demo_sha256=plan["demo"]["benchmark_sha256"], signon=4, activation=activation,
                            desktop=display_snapshot()))
                return
        time.sleep(.15)
    raise RuntimeError("Timedemo ended or timed out before the gameplay capture")


def confirm_carrier(carrier, out):
    if carrier:
        carrier.confirm_exit()
    # Binding may fail during startup. Never release a staged image still used by an unbound child.
    deadline = time.monotonic() + 8
    while runner.process_inventory(out / PROCESSOR):
        if time.monotonic() >= deadline:
            raise TimeoutError("Carrier process still present. Retaining test inputs.")
        time.sleep(.25)


def execute(plan, out, cfg, stack, region=None):
    argv = command(plan, out)
    env = child_environment(plan, out)
    if runner.query_processes("Name LIKE 'xonotic%.exe' OR Name='nexus-carrier.exe'"):
        raise RuntimeError("An existing Xonotic or carrier process is running")
    displays = dict(before_launch=display_snapshot(), restored=None)
    runner.dump(out / "display-boundaries.json", displays)
    runner.dump(out / "launch.json", dict(time=runner.stamp(), argv=argv, cwd=str(out)))
    proc = owned = window = carrier = None
    deadline = time.monotonic() + plan["timeout"]
    try:
        proc = subprocess.Popen(argv, cwd=out, env=env, stdin=subprocess.DEVNULL,
                                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                                creationflags=subprocess.CREATE_NO_WINDOW)
        # This handle returned by CreateProcess belongs to the new launch even if its PID is reused.
        handle = int(proc._handle)
        created, _, _, _ = desktop._process_times(handle)
        path = desktop._path(handle)
        if not created or not path or Path(path) != Path(argv[0]):
            raise RuntimeError("Cannot bind the original Xonotic launch")
        owned = dict(pid=proc.pid, created=created, path=path)
        runner.dump(out / "owned-process.json", owned)
        grant = desktop.grant_foreground_permission(proc.pid)
        runner.dump(out / "foreground-grant.json", {key: grant[key] for key in ("requested_pid", "granted", "error")})
        sdl = plan.get("video_backend") == "sdl"
        window = find_window(proc, owned, deadline, sdl_console=out / "user/data/qconsole.log" if sdl else None)
        runner.dump(out / "window.json", window)
        if cfg:
            carrier = carrier_guard.Carrier(cfg, window, out)
            stack.callback(carrier.close)
            carrier.bind()
        activate_source(window, out, "startup")
        modules = desktop.modules(window)
        drivers = verify_modules(modules, plan["native"], out)
        mapped = dict(source=window, opengl=drivers)
        if sdl:
            if any(Path(path).name.casefold() == "sdl2.dll" for path in modules):
                raise RuntimeError("Unexpected external SDL2 module in the stock SDL fixture")
            mapped["video_backend"] = "sdl"
        if wgl := plan.get("wgl_component"):
            mapped["wgl"] = mapped_component(wgl, out, modules)
            if not mapped["wgl"]:
                raise RuntimeError("Official OpenGL host did not load the selected WGL component")
        runner.dump(out / "source-modules.json", mapped)
        geometry = window_geometry(window)
        geometry["desktop"] = display_snapshot()
        if carrier:
            log = (out / "ReShade.log").read_text(encoding="utf-8-sig", errors="replace")
            geometry["wgl"] = wgl_device_context(log, window, carrier.identity, sdl=sdl)
        runner.dump(out / "window-display.json", geometry)
        if plan["capture"] or plan["capture_seconds"] or region:
            capture(proc, window, carrier, out, deadline, plan, region)
        status = proc.wait(timeout=max(0, deadline - time.monotonic()))
        if status:
            raise RuntimeError(f"Xonotic returned {status:#x}")
    finally:
        recovery = "no_process"
        exited = None
        if proc:
            recovery = "automatic_exit"
            if owned and proc.poll() is None:
                if proc.pid != owned["pid"] or not desktop._same_handle(int(proc._handle), owned):
                    raise RuntimeError("Refusing to close a changed Xonotic identity")
                recovery = desktop.close_owned_or_terminate(owned, window, timeout=8)
            proc.wait(timeout=5)
            if owned:
                created, exited, _, _ = desktop._process_times(int(proc._handle))
                if proc.pid != owned["pid"] or created != owned["created"] or not exited:
                    raise RuntimeError("Exit of original game process is unconfirmed")
        source_exit = dict(time=runner.stamp(), recovery=recovery, source=owned, exited=exited,
                           status=proc.returncode if proc else None)
        runner.dump(out / "source-exit.json", source_exit)
        if cfg:
            confirm_carrier(carrier, out)
        if (out / "collecting.json").is_file() and not (out / "collectors-stopped.json").is_file():
            raise RuntimeError("Collector shutdown unconfirmed. Retaining the Xonotic fixture.")
        runner.dump(out / "exit.json", dict(source_exit, time=runner.stamp()))
        displays["after_exit"] = display_snapshot()
        displays["restored"] = display_restored(displays["before_launch"], displays["after_exit"])
        runner.dump(out / "display-boundaries.json", displays)
    if displays["restored"] is not True:
        raise RuntimeError("Display restoration not confirmed. See display-boundaries.json")
    return carrier.identity if carrier else None


def swapchain_request(log, hwnd):
    # ReShade dumps the arguments of CreateSwapChainForHwnd, before the API call.
    # Only PresentMon can bind an actually displayed chain to the output HWND.
    requests = []
    calls = re.split(r"::CreateSwapChainForHwnd\([^\r\n]*?\bhWnd = ([0-9A-Fa-f]+),", log)
    for handle, block in zip(calls[1::2], calls[2::2]):
        target = int(handle, 16)
        if hwnd is not None and target != hwnd:
            continue
        fields = dict(re.findall(r"\| +\| (Width|Height|Windowed|Format) +\| (\S+) +\|", block[:3600]))
        if (fields.get("Width", "").isdigit() and fields.get("Height", "").isdigit()
                and fields.get("Windowed") in ("TRUE", "FALSE")):
            requests.append(dict(hwnd=target, size=[int(fields["Width"]), int(fields["Height"])],
                                 windowed=fields["Windowed"] == "TRUE", format=fields.get("Format")))
    return requests[0] if len(requests) == 1 else None


def wgl_proxy_evidence(text, plan, generation, covered):
    backend = plan.get("video_backend", "wgl")
    if Path(plan["source"]["path"]).name.lower() not in EXECUTABLES[backend].values():
        return None
    forced = plan["fullscreen_mode"] == "borderless"
    automatic = plan["fullscreen_mode"] == "auto"
    policy = forced or automatic
    virtual = policy and plan["display_mode"] == "fullscreen"
    requires_copy = forced or virtual
    entry = re.search(rf"NR-WGL-FSE/2 policy={int(policy)} installed=([01]) component=proxy", text)
    # Xonotic WGL uses ChoosePixelFormat. SDL may use a temporary HDC and
    # wglChoosePixelFormatARB. An unbound format choice is not the game PFD.
    pixel = re.search(r"NR-WGL-PFD/1 GDI native=(\d+) selected=([1-9]\d*)", text) if backend == "wgl" else None
    swap = "NR-WGL-SWAP/1 import=1" in text
    if not entry or not swap or (backend == "wgl" and requires_copy and not pixel):
        raise ValueError("Missing WGL proxy, GDI pixel format or swap import evidence")
    switches = re.findall(r"NR-WGL-FSE/2 action=virtual-(enter|leave) display=(\S+) requested=(\d+x\d+) "
                          r"observed=(\d+x\d+) hz=\d+ result=0\b", text)
    if virtual:
        size = f"{plan['width']}x{plan['height']}"
        if (entry[1] != "1" or len(switches) < 2 or switches[0][0] != "enter" or switches[0][2] != size
                or switches[-1][0] != "leave" or switches[0][1] != switches[-1][1]):
            raise ValueError("Missing matching virtual fullscreen entry or release")
    elif (automatic or backend == "sdl") and switches:
        raise ValueError("Unexpected virtual display switch without an exclusive request")
    swaps = re.findall(r"NR-BRIDGE WGL delegated=([01]) [^\r\n]*?"
                       rf"generation={generation} presented=(\d+) visible=([01])\b", text)
    initial = bool(swaps and swaps[0][0] == "0")
    delegated = any(active == visible == "1" and int(count) > 0 for active, count, visible in swaps)
    if covered and requires_copy and (not initial or not delegated):
        raise ValueError("Missing initial source swap or visible Carrier handoff")
    return dict(component=plan["wgl_component"]["dll"], generation=generation, cds_installed=entry[1] == "1",
                virtual_fullscreen=virtual,
                virtual_switches=switches, swap_import=swap, native_format=int(pixel[1]) if pixel else None,
                selected_format=int(pixel[2]) if pixel else None,
                initial_source_swap=initial, delegated=delegated, covered_sample=covered)


def result(plan, out, identity):
    data = out / "user/data"
    console = (data / "qconsole.log").read_text(encoding="utf-8", errors="replace")
    if "NR_NEXUS_OFFLINE_BENCHMARK" not in console:
        raise ValueError("The private offline startup profile did not execute")
    timing = None
    if plan["realtime"]:
        played = console.partition(f"Playing demo {plan['demo']['benchmark_name']}.")
        if not played[1] or "CL_SignonReply: 4" not in played[2] or (data / "benchmark.log").exists():
            raise ValueError("Missing real-time playback or unexpected timedemo")
    else:
        timing = benchmark((data / "benchmark.log").read_text(encoding="utf-8"), command(plan, out), plan["runs"])
    backend = plan.get("video_backend", "wgl")
    summary = dict(source=plan["source"], video_backend=backend, demo=plan["demo"], gl=gl_evidence(console, plan, out),
                   playback="realtime" if plan["realtime"] else "timedemo", benchmark=timing,
                   native=plan["native"], capture=plan["capture"], carrier=identity)
    if plan["capture"] or plan["capture_seconds"] or plan["hdr_region"]:
        boundary = json.loads((out / "capture-boundary.json").read_text(encoding="utf-8"))
        source, output = boundary["source_end"], boundary["output_end"]
        stable = boundary["source_begin"]["client_rect"] == source["client_rect"]
    else:
        source = json.loads((out / "window-display.json").read_text(encoding="utf-8"))
        output = stable = None
    if backend == "sdl":
        # The SDL console never logs the library path. Bind the module snapshot
        # to the exact launch and sampled game window before reporting it.
        mapped = json.loads((out / "source-modules.json").read_text(encoding="utf-8"))
        owned = json.loads((out / "owned-process.json").read_text(encoding="utf-8"))
        window = mapped["source"]
        if (mapped.get("video_backend") != backend or Path(window["path"]) != Path(plan["source"]["path"])
                or any(window[k] != owned[k] for k in ("pid", "path", "created"))
                or any(window[k] != source[k] for k in ("pid", "hwnd"))):
            raise ValueError("SDL module mapping does not match the sampled game")
        drivers = verify_modules(mapped["opengl"], plan["native"], out)
        summary["gl"]["driver"] = drivers[0] if plan["native"] else str(out / "opengl32.dll")
        summary["gl"]["driver_evidence"] = "source-modules.json"
    display = summary["display"] = dict(source=source, output=output, sample_client_rect_unchanged=stable,
                                        requested_fullscreen_policy=plan["fullscreen_mode"],
                                        requested_process_dpi_aware=plan["process_dpi_aware"],
                                        engine_matches_client=source["client_size"] == [
                                            summary["gl"]["width"], summary["gl"]["height"]],
                                        bridge=None, dxgi_create_request=None, displayed_chain=None)
    if plan["hdr_region"]:
        review = out / "hdr-region" / runner.output_lifecycle.CAPTURE_REVIEW
        receipt = json.loads((review / "gameplay.json").read_text(encoding="utf-8"))
        if (receipt["hwnd"] != source["hwnd"] or receipt["output_hwnd"] != (output or source)["hwnd"]
                or runner.sha(review / "gameplay.png") != receipt["sha256"]):
            raise ValueError("HDR review identity changed")
        summary["hdr_region"] = dict(path=str(review / "gameplay.json"), width=receipt["width"], height=receipt["height"],
                                     sha256=receipt["sha256"], visual_acceptance=False)
    if plan["realtime"]:
        values = re.findall(r'"cl_maxfps" is "([\d.]+)"', console.partition("CL_SignonReply: 4")[2])
        summary["source_rate"] = dict(requested_cap=plan["source_fps"], after_signon=list(map(float, values)),
                                      session_callback_fps=None, sample_callback_fps=None)
        if plan["source_fps"] and (summary["gl"]["vsync"]["cl_maxfps"] != plan["source_fps"]
                                   or any(float(v) != plan["source_fps"] for v in values)):
            raise ValueError("Xonotic did not keep the requested cl_maxfps setting")
    if not plan["native"]:
        processor = out / PROCESSOR.parent
        log = (processor / "ReShade.log").read_text(encoding="utf-8-sig", errors="replace")
        if 'Registered add-on "NR Nexus"' not in log or "D3D12" not in log:
            raise ValueError("Missing the registered Nexus add-on or D3D12 carrier log")
        output_hwnd = None
        if plan["bridge_stats"]:
            metrics = trace_summary(processor / "NR-Nexus-Bridge.jsonl", identity, plan["source"]["bits"])
            if plan.get("hot_settings"):
                metrics.update(sample_kind="hot_transitions", steady_state=False)
                summary.update(sample_kind="hot_transitions", steady_state=False)
            runner.dump(out / "bridge-metrics.json", metrics)
            header = metrics["session"]
            output_hwnd = header["output_window"]
            display["bridge"] = {k: header[k] for k in ("source_window", "output_window", "width", "height",
                                                       "output_width", "output_height", "format", "color")}
            summary["trace"] = {k: metrics[k] for k in ("active_frames", "diagnostics_complete", "retained_sources")}
            if plan["realtime"]:
                summary["source_rate"]["session_callback_fps"] = metrics["source_callback_fps"]
        display["dxgi_create_request"] = swapchain_request(log, output_hwnd)
        if plan["capture_seconds"]:
            directory = out / "carrier-capture"
            sample = json.loads((directory / "capture.json").read_text(encoding="utf-8"))
            metrics = trace_summary(processor / "NR-Nexus-Bridge.jsonl", identity, plan["source"]["bits"],
                                    sample=sample)
            runner.dump(directory / "bridge-metrics.json", metrics)
            if output["hwnd"] != output_hwnd or sample["session"]["output_window"] != output_hwnd:
                raise ValueError("Sampled output window does not match the bridge session")
            display["displayed_chain"] = sample["presentmon"]["chain"]
            summary["sample"] = dict(seconds=plan["capture_seconds"], display=metrics["display"],
                                     retained_sources=metrics["retained_sources"], reflex=sample.get("reflex"),
                                     diagnostics_complete=metrics["diagnostics_complete"])
            if plan.get("hot_settings"):
                summary["sample"].update(steady_state=False, hot_intervals=sample["hot_intervals"],
                                          commands="carrier-capture/capture.json")
            if plan["realtime"]:
                summary["source_rate"]["sample_callback_fps"] = metrics["source_callback_fps"]
        if plan.get("wgl_component") or backend == "sdl":
            source_log = (out / "ReShade.log").read_text(encoding="utf-8-sig", errors="replace")
            if backend == "sdl":
                display["sdl_context"] = wgl_device_context(source_log, source, identity, sdl=True)
        if plan.get("wgl_component"):
            covered = bool(plan["capture_seconds"] and stable and output
                           and source["client_rect"] == output["client_rect"]
                           and summary["sample"]["display"].get("hardware_displays"))
            display["wgl_proxy"] = wgl_proxy_evidence(source_log, plan, identity["generation"], covered)
    return summary


def run(args):
    out = output_path(args.output)
    marker = json.loads(guard._plain_path(out / "artifact-lifecycle.json", file=True).read_text(encoding="utf-8-sig"))
    if (marker["status"] != "Running" or Path(marker["entry"]) != Path(__file__).with_name("run-xonotic.ps1")
            or not runner.acceptance_owner_is_parent(marker["ownerPid"])):
        raise ValueError("Run via run-xonotic.ps1 under the active lifecycle owner")
    normal_process.require_normal_context()
    with runner.runner_lock(), ExitStack() as stack:
        plan = make_plan(args)
        if json.loads((out / "inputs.json").read_text(encoding="utf-8-sig")) != plan:
            raise ValueError("Xonotic test inputs changed after preflight")
        region = stack.enter_context(RegionRun(out, plan)) if plan["hdr_region"] else None
        cfg = setup(out, plan, stack)
        if region:
            region.bind(cfg)
        try:
            identity = execute(plan, out, cfg, stack, region)
        finally:
            if (out / "exit.json").is_file():
                verified = make_plan(args) == plan
                runner.dump(out / "restoration.json", dict(time=runner.stamp(), inputs_unchanged=verified,
                                                           userdir=str(out / "user")))
                if region:
                    region.restored = verified
                if not verified:
                    raise ValueError("Source installation or candidate changed during the test")
        summary = result(plan, out, identity)
        runner.dump(out / "result.json", summary)
        print(json.dumps(summary))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--game", required=True)
    parser.add_argument("--architecture", required=True, choices=("x86", "x64"))
    parser.add_argument("--video-backend", choices=EXECUTABLES, default="wgl")
    parser.add_argument("--width", type=int, required=True)
    parser.add_argument("--height", type=int, required=True)
    parser.add_argument("--display-mode", choices=("windowed", "desktopfullscreen", "fullscreen"), default="windowed")
    parser.add_argument("--fullscreen-mode", choices=FULLSCREEN_MODES)
    parser.add_argument("--process-dpi-aware", action="store_true")
    parser.add_argument("--hdr-region-dll")
    parser.add_argument("--runs", type=int, required=True)
    parser.add_argument("--packets", type=int, default=0)
    parser.add_argument("--vsync", choices=("on", "off"), default="off")
    parser.add_argument("--realtime", action="store_true")
    parser.add_argument("--source-fps", type=int, default=0)
    parser.add_argument("--bridge-support", action="store_true")
    parser.add_argument("--source-depth-gl", type=int, choices=(0, 1, 2), default=0)
    parser.add_argument("--reshade-bridge-directory", type=Path)
    parser.add_argument("--official-carrier-directory", type=Path)
    parser.add_argument("--wgl-component", type=json.loads)
    parser.add_argument("--no-wgl-proxy", action="store_true")
    parser.add_argument("--capture-seconds", type=int, default=0)
    parser.add_argument("--hot-setting", action="append", dest="hot_settings", default=[])
    parser.add_argument("--observe-rebind", action="store_true")
    parser.add_argument("--reflex", action="store_true")
    parser.add_argument("--timeout", type=int, required=True)
    parser.add_argument("--candidate")
    parser.add_argument("--ini")
    parser.add_argument("--native", action="store_true")
    parser.add_argument("--stats", action="store_true")
    parser.add_argument("--capture", action="store_true")
    parser.add_argument("--plan", action="store_true")
    parser.add_argument("--output", required=True)
    args = parser.parse_args()
    if args.plan:
        out = output_path(args.output, fresh=True)
        plan = make_plan(args)
        command(plan, out)
        print(json.dumps(plan))
    else:
        run(args)


if __name__ == "__main__":
    main()
