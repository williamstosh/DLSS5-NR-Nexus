"""Short-lived Steam bridge deployment, called inside the normal-context runner lock."""
from contextlib import ExitStack, contextmanager
import configparser
import ctypes
from ctypes import wintypes
import hashlib
import json
from pathlib import Path
import re
import struct

import guard
import runner


TARGETS = {
    "portal2": ("portal2.exe", "d3d9.dll"),
    "portal2-vulkan": ("portal2.exe", None),
    "just-cause-2": ("JustCause2.exe", "dxgi.dll"),
    "tomb-raider-2013": ("TombRaider.exe", "dxgi.dll"),
    "crysis-dx9": ("Crysis.exe", "d3d9.dll"),
    "crysis-dx10": ("Crysis.exe", "dxgi.dll"),
    "crysis64-dx9": ("Crysis64.exe", "d3d9.dll"),
    "crysis64-dx10": ("Crysis64.exe", "dxgi.dll"),
    "batman-dx9": ("BatmanAC.exe", "d3d9.dll"),
    "batman-dx11": ("BatmanAC.exe", "dxgi.dll"),
}
PROXIES = {"dxgi.dll", "d3d9.dll", "d3d10.dll", "d3d10_1.dll", "d3d11.dll", "d3d12.dll",
           "opengl32.dll", "reshade32.dll", "reshade64.dll", "reshade.ini", "gshade.ini", "nexus-dx10.dll"}
DX10_GAMES = {"just-cause-2", "crysis-dx10", "crysis64-dx10"}
DX10_ADAPTER = "nexus-dx10.dll"
JOURNAL = "bridge-deployment.json"
CARRIER = "NR-Nexus-Carrier/nexus-carrier.exe"
FRONTEND = "renodx-dlss5-bridge.addon32"
FRONTEND64 = "renodx-dlss5-bridge.addon64"
WSI = "VulkanWSI/x86/nexus-vulkan-wsi32"
WSI_LAYER = "VK_LAYER_NR_Nexus_WSI"
EARLY_DISPLAY = "nexus-wgl32.dll"
RHI_SCHEMA = "nr-nexus-rhi-source/1"
RHI_PROXY = "bin/d3d9.dll"


def _read(path):
    return json.loads(guard._plain_path(path, file=True).read_text(encoding="utf-8-sig"))


def control_mode(root):
    mode = _read(Path(root) / "bridge-inputs.json").get("control", "bridge")
    if mode not in ("bridge", "native", "reshade-only"):
        raise ValueError("Unknown game control mode")
    return mode


def _portal_layers(inputs):
    """Installation stems. Build receipt keys always use VulkanWSI/x86."""
    if "installedLayout" not in inputs:
        return "layer/ReShade32", WSI
    if (inputs.get("game") != "portal2-vulkan" or inputs.get("control") != "bridge"
            or inputs.get("official") is not True or inputs.get("devControl") is not False
            or inputs["installedLayout"]["schema"] != RHI_SCHEMA):
        raise ValueError("Expected an official Release Portal Vulkan service deployment")
    return "NR-Nexus-Carrier/Vulkan/ReShade32", "NR-Nexus-Carrier/VulkanWSI/nexus-vulkan-wsi32"


def portal_layer_directory(root):
    layer, _ = _portal_layers(_read(root / "bridge-inputs.json"))
    return (root / layer).parent


def installed_source(root, exe, inputs):
    """Recheck the service plan against its session and the actual Steam installation."""
    if "installedLayout" not in inputs:
        return None
    identity = inputs["installedLayout"]
    session = root.parent
    if (not isinstance(identity, dict) or identity.get("schema") != RHI_SCHEMA
            or not re.fullmatch("[0-9a-f]{32}", session.name) or identity["session"] != session.name
            or root != session / "game" or inputs["game"] not in ("portal2", "portal2-vulkan")
            or inputs.get("control") != "bridge" or inputs.get("official") is not True
            or inputs.get("devControl") is not False or inputs.get("sourceBits") != 32
            or inputs.get("displayRequest", {}).get("NRFullscreenMode") != 1
            or Path(inputs["candidate"]) != runner.ROOT / "build/Release"):
        raise ValueError("Expected the official Release Portal service installation")
    path = Path(identity["plan"])
    if (not path.is_absolute() or path != guard._plain_path(path, file=True) or path.name != "plan.json"
            or path.parent.parent != session / "evidence" or runner.sha(path) != identity["sha256"].lower()):
        raise ValueError("Wrong or changed RHI service plan")
    plan, owner = _read(path), _read(session / "artifact-lifecycle.json")
    settings = _read(session / "session.json")
    vk = inputs["game"] == "portal2-vulkan"
    scenario = "source-vk" if vk else "source-dx9"
    if (owner["schema"] != "nr-nexus-test-output/1" or owner["status"] != "Running"
            or owner["runId"] != identity["owner"] or settings["official"] is not True
            or settings["pipeline"] is not False or plan["schema"] != RHI_SCHEMA
            or any(row["id"] != session.name or row["owner"] != owner["runId"] or row["scenario"] != scenario
                   for row in (plan, settings))
            or plan["sessionSha256"].lower() != runner.sha(session / "session.json")
            or plan["inputsSha256"].lower() != runner.sha(guard._plain_path(session / "inputs.json", file=True))
            or plan["rhiSha256"].lower() != settings["rhiSha256"].lower()
            or plan["gameMode"] != "official" or plan["carrierMode"] != "official"
            or Path(plan["gameRoot"]) != root or Path(plan["workingDirectory"]) != root
            or Path(plan["fileName"]) != root / "portal2.exe" or plan["useShellExecute"] is not (not vk)
            or not isinstance(plan["argv"], list) or plan["arguments"] != " ".join(plan["argv"])
            or plan["exe"]["sha256"].lower() != settings["exeSha256"].lower()
            or inputs["portalBinProxy"] is not (not vk)):
        raise ValueError("RHI service session, launcher or host ownership mismatch")
    source = plan["source"]
    renderer = "bin/shaderapivk.dll" if vk else "bin/shaderapidx9.dll"
    proxy = None if vk else RHI_PROXY
    expected = {"portal2.exe", "bin/shaderapidx9.dll", "bin/shaderapivk.dll", "bin/dxvk_d3d9.dll"}
    if (source["game"] != inputs["game"] or source["bits"] != 32 or source["api"] != ("vulkan" if vk else "dx9")
            or source["module"] != renderer or source["builtInDxvk"] is not vk or source["proxy"] != proxy
            or Path(source["exePath"]) != exe or Path(settings["sourceExe"]) != exe
            or source["exeSha256"].lower() != settings["sourceExeSha256"].lower()
            or source["exeSha256"].lower() != source["files"]["portal2.exe"].lower()
            or set(source["files"]) != expected or set(plan["synthetic"]) != expected):
        raise ValueError("RHI service Source renderer or executable mismatch")
    for name, digest in source["files"].items():
        actual = guard._plain_path(exe.parent / name, file=True)
        _check_image(actual, x86=True, dll=actual.suffix.lower() == ".dll")
        if runner.sha(actual) != digest.lower():
            raise ValueError("Steam Source file changed after the RHI plan: " + name)
    layer, adapter = _portal_layers(inputs) if vk else (None, None)
    environment = (dict(VK_ADD_IMPLICIT_LAYER_PATH=str((root / layer).parent),
                        VK_ADD_LAYER_PATH=str((root / adapter).parent), VK_LOADER_LAYERS_ENABLE=WSI_LAYER) if vk else {})
    if (plan["environment"] != environment or Path(plan["gameHost"]["path"]) != root / (layer + ".dll" if vk else proxy)
            or Path(plan["carrierHost"]["path"]) != root / "NR-Nexus-Carrier/dxgi.dll"
            or plan["gameHost"]["sha256"].lower() != inputs["proxySha256"].lower()
            or plan["carrierHost"]["sha256"].lower() != inputs["sha256"]["NR-Nexus-Carrier/dxgi.dll"].lower()):
        raise ValueError("RHI service host paths or private environment mismatch")
    for field, stem in (("layer", layer), ("wsi", adapter)):
        if (plan[field] != (str(root / (stem + ".dll")) if vk else None)
                or plan[field + "Manifest"] != (str(root / (stem + ".json")) if vk else None)
                or plan[field + "Relative"] != (stem + ".dll" if vk else None)):
            raise ValueError("RHI service layer path mismatch")
    for folder in (root, root / "NR-Nexus-Carrier"):
        ini = configparser.RawConfigParser()
        ini.read(guard._plain_path(folder / "ReShade.ini", file=True), encoding="utf-8-sig")
        expected_base = ".." if folder == root and not vk else ""
        if ((ini.get("INSTALL", "BasePath", fallback="") or "") != expected_base
                or ini.get("ADDON", "AddonPath", fallback="") or ini.has_section("PROXY")
                or (expected_base and guard._plain_path((root / RHI_PROXY).parent / expected_base) != root)):
            raise ValueError("RHI ReShade base or add-on path is outside the installed layout")
    return plan


def _service_payload(root, inputs, plan):
    """Bind installed names to the package inventory, never to the synthetic PE inputs."""
    receipt = "NR-Nexus-Carrier/rhi-bridge-install.json"
    output = "NR-Nexus-Carrier/"
    nr = output + "NR-Nexus/nvngx_dlssnr.dll"
    sealed = inputs["sha256"]
    installed = plan["files"] | plan["ini"] | plan["synthetic"] | {
        receipt: plan["receiptSha256"], "rhi_install.txt": plan["manifestSha256"]}
    if (set(plan["ini"]) != {"ReShade.ini", output + "ReShade.ini"}
            or set(sealed) != set(installed)
            or len({name.casefold() for name in sealed}) != len(sealed)
            or any(Path(name).as_posix() != name or Path(name).anchor or ".." in Path(name).parts for name in sealed)
            or any(sealed[key].lower() != value.lower() for key, value in installed.items())
            or plan["synthetic"]["portal2.exe"].lower() != plan["exe"]["sha256"].lower()
            or Path(plan["exe"]["path"]) != root / "portal2.exe"
            or sealed[nr].lower() != _read(runner.ROOT / "host/dlssnr-runtime-lock.json")["dll"]["sha256"].lower()):
        raise ValueError("RHI service inputs differ from the installed package or locked NR runtime")
    candidate = Path(inputs["candidate"])
    expected = {FRONTEND: "bridge/" + FRONTEND, CARRIER: "bridge/nexus-carrier.exe",
                output + "renodx-dlss5.addon64": "renodx-dlss5.addon64"}
    # The Full archive supplies the locked NR runtime in place of the local
    # build's copy. The outer installer also verifies separately staged VFG DLLs.
    for key in sealed:
        if key != nr and key.startswith(output + "NR-Nexus/"):
            relative = key[len(output):]
            if guard._plain_path(candidate / relative).is_file():
                expected[key] = relative
    for name, relative in expected.items():
        if runner.sha(guard._plain_path(candidate / relative, file=True)) != sealed[name].lower():
            raise ValueError("RHI installation differs from the Release candidate: " + name)
    for name in sealed:
        if name.startswith(output + "NR-Nexus/") and Path(name).suffix.lower() in (".dll", ".exe"):
            _check_image(root / name, x86=False, dll=Path(name).suffix.lower() == ".dll")


def proxy_path(game, exe, root):
    if game == "portal2-vulkan":
        return portal_layer_directory(root) / "ReShade32.dll"
    # Portal 2 imports d3d9.dll from bin/shaderapidx9.dll. ReShade still
    # resolves INSTALL.BasePath next to portal2.exe, independently of this path.
    use_bin = _read(root / "bridge-inputs.json").get("portalBinProxy", False)
    if type(use_bin) is not bool or (use_bin and game != "portal2"):
        raise ValueError("Only Portal 2 has a bin proxy profile")
    folder = exe.parent / "bin" if use_bin else exe.parent
    guard._plain_path(folder)
    if not folder.is_dir():
        raise FileNotFoundError(f"Missing existing game proxy directory: {folder}")
    return folder / TARGETS[game][1]


def _check_image(path, *, x86, dll):
    with guard._plain_path(path, file=True).open("rb") as image:
        dos = image.read(64)
        if len(dos) != 64 or dos[:2] != b"MZ":
            raise ValueError(f"Invalid DOS header: {path}")
        offset, = struct.unpack_from("<I", dos, 60)
        image.seek(offset)
        pe = image.read(26)
    if (offset < 64 or len(pe) != 26 or pe[:4] != b"PE\0\0"
            or struct.unpack_from("<H", pe, 4)[0] != (0x14c if x86 else 0x8664)
            or struct.unpack_from("<H", pe, 24)[0] != (0x10b if x86 else 0x20b)
            or struct.unpack_from("<H", pe, 22)[0] & 0x2002 != (0x2002 if dll else 2)):
        raise ValueError(f"Wrong bridge PE architecture or image type: {path}")
    return bool(pe[22] & 0x20)


def _target(args, executable, context):
    exe = guard._plain_path(executable, file=True)
    root = guard._plain_path(args.bridge_root)
    if (not args.carrier or args.game not in TARGETS or context["redirected"]
            or not args.bridge_root.is_absolute() or root.drive.upper() != "D:"
            or runner.ROOT / "tmp" not in root.parents or exe.is_relative_to(runner.ROOT)):
        raise ValueError("Expected a protected Steam target and a project tmp bridge root on D:")
    name, _ = TARGETS[args.game]
    if (exe.name.lower() != name.lower()
            or (args.game.startswith("batman-") and not exe.match("Binaries/Win32/BatmanAC.exe"))
            or (args.game.startswith("crysis-") and exe.parent.name.lower() != "bin32")
            or (args.game.startswith("crysis64-") and exe.parent.name.lower() != "bin64")):
        raise ValueError("Unexpected game executable")
    marker = _read(root / "artifact-lifecycle.json")
    if (marker["schema"] != "nr-nexus-test-output/1" or marker["status"] != "Running"
            or Path(marker["entry"]) != Path(__file__).with_suffix(".ps1")):
        raise ValueError("Expected a live bridge deployment fixture")
    proxy = (proxy_path(args.game, exe, root).relative_to(exe.parent).as_posix()
             if TARGETS[args.game][1] else None)
    return root, exe, proxy, marker["runId"]


def _idle(exe, root):
    images = [exe, root / CARRIER]
    if exe.name.lower() == "crysis.exe":
        images.append(exe.parent.parent / "Bin64/Crysis64.exe")
    elif exe.name.lower() == "crysis64.exe":
        # The x86 Crysis.exe stub shares the Bin64 folder and game data.
        images.append(exe.parent / "Crysis.exe")
    elif exe.name.lower() == "batmanac.exe":
        # Both the settings launcher and the console executable share the proxy directory.
        images.extend(exe.with_name(name) for name in ("BmLauncher.exe", "BatmanAC.com"))
    for image in images:
        if runner.process_inventory(image):
            raise RuntimeError(f"Refusing to change the installation while {image.name} is running")


def _host_stage(path, x86):
    stage = guard._plain_path(path)
    if (not Path(path).is_absolute() or
            not any(stage.is_relative_to(runner.ROOT / item) for item in (".local", "tmp"))):
        arch = "Win32" if x86 else "x64"
        raise ValueError(f"Expected a {arch} test host under a project-owned directory")
    return stage


def _official_host(inputs, stage, x86):
    lock_path = runner.ROOT / "host/reshade-official.lock.json"
    lock = _read(lock_path)
    arch, name = ("x86", "ReShade32.dll") if x86 else ("x64", "ReShade64.dll")
    record = inputs["hosts"][arch]
    host = guard._plain_path(stage / name, file=True)
    if (lock["schema"] != "nr-nexus-reshade-official/1" or lock["edition"] != "full-addon"
            or record["schema"] != lock["schema"] or record["edition"] != lock["edition"]
            or record["architecture"] != arch or record["dll"] != name
            or record["lockSha256"].lower() != runner.sha(lock_path)
            or record["dllSha256"].lower() != lock["files"][name]["sha256"].lower()
            or runner.sha(host) != record["dllSha256"].lower()):
        raise ValueError(f"Wrong official ReShade {arch} image or receipt")
    return host


def _portal_components(root, inputs):
    vulkan = inputs["game"] == "portal2-vulkan"
    wsi = inputs.get("vulkan_wsi")
    early = inputs.get("wgl_component")
    forced = inputs.get("displayRequest", {}).get("NRFullscreenMode") == 1
    ini = configparser.RawConfigParser()
    ini.read(guard._plain_path(root / "ReShade.ini", file=vulkan or "displayRequest" in inputs),
             encoding="utf-8-sig" if "installedLayout" in inputs else "ascii")
    if (bool(wsi) != vulkan or bool(early) != forced or (forced and early.get("relative") != EARLY_DISPLAY)
            or ini.get("ADDON", "LoadFromDllMain", fallback=None) != (EARLY_DISPLAY if forced else None)
            or (not forced and (root / EARLY_DISPLAY).exists()) or ini.has_section("PROXY")):
        raise ValueError("Incorrect Portal renderer or early display policy")
    if not wsi and not early:
        return {}

    # Reuse the portable verifier to bind the components to the same frontend and Carrier.
    import xonotic

    candidate = guard._plain_path(inputs["candidate"])
    links = {Path(key): dict(sha256=inputs["sha256"][key].lower()) for key in (FRONTEND, CARRIER)}
    build = xonotic.verified_bridge(candidate, links, 32, inputs["devControl"])
    if build["devControl"] != inputs["devControl"]:
        raise ValueError("Portal source components differ from the selected Bridge build")
    components = {}
    installed_wsi = _portal_layers(inputs)[1] if vulkan else None
    for component in (wsi, early):
        if not component:
            continue
        for item in xonotic.component_links(candidate, build, component, 32, wsi=component is wsi):
            relative = Path(item["relative"]).as_posix()
            installed = installed_wsi + Path(relative).suffix if component is wsi else relative
            path = guard._plain_path(root / installed, file=True)
            if (inputs["sha256"][installed].lower() != item["sha256"] or runner.sha(path) != item["sha256"]):
                api = "Vulkan" if vulkan else "DX9"
                raise ValueError(f"Modified {api} source input: {installed}")
            if path.suffix == ".dll":
                _check_image(path, x86=True, dll=True)
                components[path] = "bridge/" + relative
    if not vulkan:
        return components
    manifest = root / (installed_wsi + ".json")
    layer = _read(manifest)["layer"]
    if (set(manifest.parent.glob("*.json")) != {manifest} or layer["name"] != WSI_LAYER
            or layer["library_arch"] != "32" or layer["type"] != "GLOBAL"
            or layer["library_path"] != r".\nexus-vulkan-wsi32.dll"
            or "enable_environment" in layer or "disable_environment" in layer):
        raise ValueError("Invalid explicit x86 Vulkan WSI manifest")
    return components


def private_vulkan_environment(cfg, env):
    """Additional loader settings for the owned Portal child only."""
    root = Path(cfg["bridge_root"])
    inputs = _read(root / "bridge-inputs.json")
    if inputs.get("installedLayout") != cfg.get("rhi_service_plan"):
        raise ValueError("Changed Portal Vulkan service identity")
    if not inputs.get("official"):
        return {}
    installed_layer, installed_wsi = _portal_layers(inputs)
    manifest = root / (installed_wsi + ".json")
    module = manifest.with_suffix(".dll")
    wsi = inputs["vulkan_wsi"]
    enabled = [name for name in env.get("VK_LOADER_LAYERS_ENABLE", "").split(",") if name]
    if WSI_LAYER not in enabled:
        enabled.append(WSI_LAYER)
    if (cfg["game"] != "portal2-vulkan" or cfg["game"] != inputs["game"]
            or env.get("VK_ADD_IMPLICIT_LAYER_PATH") != str((root / installed_layer).parent)
            or any(env.get(name) for name in ("VK_LAYER_PATH", "VK_ADD_LAYER_PATH", "VK_IMPLICIT_LAYER_PATH",
                                              "VK_LOADER_LAYERS_DISABLE", "DISABLE_VK_LAYER_reshade_1"))
            or set(manifest.parent.glob("*.json")) != {manifest}
            or str(module) not in cfg["carrier"].get("source_runtime", ())
            or cfg["carrier"]["hashes"][str(module)] != wsi["files"][WSI + ".dll"].lower()
            or runner.sha(guard._plain_path(manifest, file=True)) != wsi["files"][WSI + ".json"].lower()
            or wsi["enable"] != ",".join(enabled)):
        raise ValueError("Cannot establish the isolated Portal Vulkan WSI environment")
    return {"VK_ADD_LAYER_PATH": str(manifest.parent), "VK_LOADER_LAYERS_ENABLE": wsi["enable"]}


def source_components(root, game):
    """Return only required game-side DLLs relative to the sealed candidate."""
    if game not in DX10_GAMES and game not in ("portal2", "portal2-vulkan"):
        return {}
    inputs = _read(root / "bridge-inputs.json")
    if not inputs.get("official") or inputs.get("control", "bridge") != "bridge":
        return {}
    if inputs["game"] != game:
        raise ValueError("Source renderer differs from the selected game")
    if game in ("portal2", "portal2-vulkan"):
        return _portal_components(root, inputs)
    arch = "x64" if game == "crysis64-dx10" else "x86"
    relative = f"DX10/{arch}/{DX10_ADAPTER}"
    record = inputs.get("dx10", {})
    source = root / DX10_ADAPTER
    candidate = Path(inputs["candidate"]) / "bridge"
    ini = configparser.RawConfigParser()
    ini.read(guard._plain_path(root / "ReShade.ini", file=True), encoding="ascii")
    if (record.get("relative") != relative or record.get("dll") != DX10_ADAPTER
            or ini.get("PROXY", "EnableProxyLibrary", fallback=None) != "1"
            or ini.get("PROXY", "ProxyLibrary", fallback=None) != DX10_ADAPTER
            or record["receiptSha256"].lower() != runner.sha(guard._plain_path(candidate / "bridge-build.json", file=True))
            or record["files"][relative].lower() != inputs["sha256"][DX10_ADAPTER].lower()
            or runner.sha(guard._plain_path(candidate / relative, file=True)) != inputs["sha256"][DX10_ADAPTER].lower()):
        raise ValueError("Missing or changed DX10 compiler adapter or proxy configuration")
    _check_image(source, x86=arch == "x86", dll=True)
    return {source: "bridge/" + relative}


def _validate(args, executable, context):
    root, exe, proxy, run_id = _target(args, executable, context)
    folders = [exe.parent]
    if args.game.startswith("portal2") and guard._plain_path(exe.parent / "bin").is_dir():
        folders.append(exe.parent / "bin")
    for folder in folders:
        for path in folder.iterdir():
            if path.name.lower() in PROXIES or path.suffix.lower() in {".addon", ".addon32", ".addon64"}:
                raise FileExistsError(f"Existing game proxy, configuration or add-on: {path}")
    if guard._plain_path(root / JOURNAL).exists():
        raise FileExistsError("Bridge deployment already attempted in this directory")
    inputs = _read(root / "bridge-inputs.json")
    if (inputs["runId"] != run_id or inputs["game"] != args.game or not args.candidate_dir
            or Path(inputs["candidate"]) != guard._plain_path(args.candidate_dir)):
        raise ValueError("Wrong bridge fixture, source game or build")
    service = installed_source(root, exe, inputs)
    if service:
        _service_payload(root, inputs, service)
    if "displayRequest" in inputs:
        # SourceBorderless is an add-on option, never an implicit game launch argument.
        launch = {key: value for key in ("Windowed", "Fullscreen", "Borderless", "Width", "Height")
                  if (value := getattr(args, key.lower(), None))}
        if getattr(args, "portal_no_msaa", False):
            launch["PortalNoMSAA"] = True
        if inputs["displayRequest"]["launch"] != launch:
            raise ValueError("Game display arguments differ from the requested deployment")
    mode = control_mode(root)
    request = inputs.get("displayRequest", {})
    if "NRFullscreenMode" in request:
        policy = request["NRFullscreenMode"]
        config = configparser.RawConfigParser()
        config.read(guard._plain_path(root / "ReShade.ini", file=True),
                    encoding="utf-8-sig" if "installedLayout" in inputs else "ascii")
        if (mode != "bridge" or type(policy) is not int or policy not in (0, 1)
                or config.get("RenoDX.DLSS5", "NRFullscreenMode", fallback=None) != str(policy)):
            raise ValueError("Fullscreen policy differs from the game-side configuration")
    x86 = not args.game.startswith("crysis64-")
    laa = _check_image(exe, x86=x86, dll=False)
    official = inputs.get("official", False)
    if type(official) is not bool or (official and (mode == "native" or "sourceStage" not in inputs
                                                   or (mode == "bridge" and "carrierStage" not in inputs))):
        raise ValueError("Invalid official ReShade source or Carrier selection")
    stage = runner.ROOT / ".local/reshade-package" / ("stage32" if x86 else "stage")
    if mode == "native" and ("sourceStage" in inputs or "carrierStage" in inputs):
        raise ValueError("A native control cannot select a ReShade package")
    if "sourceStage" in inputs:
        stage = _host_stage(inputs["sourceStage"], x86)
    if "carrierStage" in inputs:
        carrier_stage = _host_stage(inputs["carrierStage"], False)
        if mode != "bridge" or ((official or not x86) and stage != carrier_stage):
            raise ValueError("Expected the same x64 package for the game proxy and Carrier")
        host = (_official_host(inputs, carrier_stage, False) if official
                else guard._plain_path(carrier_stage / "dxgi.dll", file=True))
        if runner.sha(host) != inputs["sha256"]["NR-Nexus-Carrier/dxgi.dll"].lower():
            raise ValueError("Carrier differs from the selected x64 ReShade package")
    if mode != "bridge":
        if (not proxy or (root / "NR-Nexus-Carrier").exists()
                or any(path.suffix.lower() in {".addon", ".addon32", ".addon64"} for path in root.iterdir())):
            raise ValueError("A control must be a non-Vulkan fixture with no add-ons or Carrier")
        if mode == "native":
            _idle(exe, root)
            return root, exe, None, run_id, laa, {}
    if proxy:
        source = (_official_host(inputs, stage, x86) if official
                  else guard._plain_path(stage / "dxgi.dll", file=True))
        if service:
            if proxy != RHI_PROXY or runner.sha(source) != inputs["sha256"][RHI_PROXY].lower():
                raise ValueError("RHI DX9 proxy differs from the official x86 ReShade package")
            source = guard._plain_path(root / RHI_PROXY, file=True)
    else:
        source = proxy_path(args.game, exe, root)
        layer_key = source.relative_to(root).with_suffix("").as_posix()
        layer = _read(source.with_suffix(".json"))["layer"]
        if (layer["name"] != "VK_LAYER_reshade" or layer["type"] != "GLOBAL"
                or layer["library_path"] != r".\ReShade32.dll"
                or set(source.parent.glob("*.json")) != {source.with_suffix(".json")}
                or not {layer_key + ".dll", layer_key + ".json"} <= inputs["sha256"].keys()):
            raise ValueError("Expected the staged private x86 ReShade layer")
        if official:
            host = _official_host(inputs, stage, True)
            record = inputs["hosts"]["x86"]
            name = "ReShade32.json"
            lock = _read(runner.ROOT / "host/reshade-official.lock.json")
            manifest_hash = lock["files"][name]["sha256"].lower()
            if (record["manifest"] != name or record["manifestSha256"].lower() != manifest_hash
                    or runner.sha(guard._plain_path(stage / name, file=True)) != manifest_hash
                    or inputs["sha256"][layer_key + ".json"].lower() != manifest_hash
                    or runner.sha(host) != inputs["sha256"][layer_key + ".dll"].lower()):
                raise ValueError("Private Vulkan layer differs from the official x86 ReShade lock")
    _check_image(source, x86=x86, dll=True)
    if mode == "bridge":
        components = source_components(root, args.game)
        if root / EARLY_DISPLAY in components and any((folder / EARLY_DISPLAY).exists() for folder in folders):
            raise FileExistsError("An existing game-local early display component conflicts with the isolated base")
        _check_image(root / (FRONTEND if x86 else FRONTEND64), x86=x86, dll=True)
        _check_image(root / CARRIER, x86=False, dll=False)
        for name in ("dxgi.dll", "renodx-dlss5.addon64"):
            _check_image(root / "NR-Nexus-Carrier" / name, x86=False, dll=True)
    for relative, digest in inputs["sha256"].items():
        path = guard._plain_path(root / relative, file=True)
        if root not in path.parents or runner.sha(path) != digest.lower():
            raise ValueError(f"Bridge fixture changed before launch: {relative}")
    content = source.read_bytes()
    if hashlib.sha256(content).hexdigest() != inputs["proxySha256"].lower():
        raise ValueError("Source proxy differs from staged ReShade")
    # ReShade reads INSTALL.BasePath beside the EXE before opening its log,
    # global INI, add-ons and preset under the selected base directory.
    redirect = f"[INSTALL]\r\nBasePath={root}\r\n".encode("utf-8")
    _idle(exe, root)
    files = {"ReShade.ini": redirect}
    if proxy:
        files[proxy] = content
    return root, exe, source, run_id, laa, files


def preview(args, executable, context):
    """Validate the payload and return the undeployed proxy for read-only preflight."""
    return _validate(args, executable, context)[2]


def _identity(handle):
    info = guard._FileInfo()
    if not guard._kernel.GetFileInformationByHandle(handle, ctypes.byref(info)):
        raise ctypes.WinError(ctypes.get_last_error())
    return [info.volume, info.index_high, info.index_low, info.created.dwHighDateTime, info.created.dwLowDateTime]


def _delete_on_close(handle, enabled):
    delete = ctypes.c_ubyte(enabled)
    if not guard._kernel.SetFileInformationByHandle(handle, 4, ctypes.byref(delete), 1):
        raise ctypes.WinError(ctypes.get_last_error())


def _install(path, content, record, publish, locks):
    handle = guard._config_handle(path, guard.GENERIC_READ | guard.GENERIC_WRITE | guard.DELETE, guard.CREATE_NEW)
    try:
        # If the worker dies mid-copy, Windows drops the uncommitted file.
        _delete_on_close(handle, True)
        written = wintypes.DWORD()
        if (not guard._kernel.WriteFile(handle, content, len(content), ctypes.byref(written), None)
                or written.value != len(content) or not guard._kernel.FlushFileBuffers(handle)
                or guard._stream(handle) != (record["sha256"], len(content))):
            raise OSError(f"Unable to write and verify temporary proxy or INI: {path}")
        record["identity"] = _identity(handle)
        publish()
        _delete_on_close(handle, False)
    finally:
        guard._kernel.CloseHandle(handle)
    handle, _ = guard._open_reader(path)
    locks.callback(guard._kernel.CloseHandle, handle)
    if _identity(handle) != record["identity"] or guard._stream(handle)[0] != record["sha256"]:
        raise RuntimeError(f"Temporary game input changed before it could be locked: {path}")


def recover(args, executable, context):
    """Restore only this run's additions. Existing files are never replaced or adopted."""
    root, exe, proxy, run_id = _target(args, executable, context)
    journal = root / JOURNAL
    state = _read(journal)
    mode = control_mode(root)
    expected = () if mode == "native" else ((proxy, "ReShade.ini") if proxy else ("ReShade.ini",))
    if (state["schema"] != "nr-nexus-bridge-deploy/1" or state["runId"] != run_id
            or state.get("control", "bridge") != mode or state["game"] != args.game or Path(state["executable"]) != exe
            or state["exeSha256"] != runner.sha(exe) or set(state["files"]) != set(expected)):
        raise ValueError("Recovery target differs from the temporary deployment")
    if state["phase"] == "restored":
        return
    _idle(exe, root)
    with ExitStack() as locks:
        handles = []
        for name in expected:
            path = guard._plain_path(exe.parent / name)
            record = state["files"][name]
            if not path.exists():
                continue
            handle = guard._config_handle(path, guard.GENERIC_READ | guard.DELETE, guard.OPEN_EXISTING)
            locks.callback(guard._kernel.CloseHandle, handle)
            if (record.get("identity") != _identity(handle) or record["sha256"] != guard._stream(handle)[0]):
                raise RuntimeError(f"Recovery refused: changed or unowned game file {path}")
            handles.append(handle)
        # Verify both files first. Delete by the same exclusive handles, never by path.
        for handle in handles:
            _delete_on_close(handle, True)
    if any(guard._plain_path(exe.parent / name).exists() for name in state["files"]):
        raise RuntimeError("Temporary deployment files still present after recovery")
    state["phase"] = "restored"
    runner.dump(journal, state)


@contextmanager
def protected(args, executable, context):
    root, exe, _, run_id, laa, files = _validate(args, executable, context)
    journal = root / JOURNAL
    state = dict(schema="nr-nexus-bridge-deploy/1", runId=run_id, game=args.game, control=control_mode(root),
                 executable=str(exe),
                 exeSha256=runner.sha(exe), largeAddressAware=laa, phase="preparing",
                 files={name: dict(original="absent", sha256=hashlib.sha256(content).hexdigest())
                        for name, content in files.items()})
    runner.dump(journal, state)
    try:
        with ExitStack() as locks:
            if args.game in ("portal2", "portal2-vulkan"):
                inputs = _read(root / "bridge-inputs.json")
                private = []
                if args.game == "portal2-vulkan":
                    layer, installed_wsi = _portal_layers(inputs)
                    private.append(layer + ".json")
                    if inputs.get("official"):
                        private.append(installed_wsi + ".json")
                if inputs.get("official") and inputs.get("wgl_component"):
                    private.append(EARLY_DISPLAY)
                if "installedLayout" in inputs and args.game == "portal2":
                    private.append(RHI_PROXY)
                for relative in private:
                    handle, _ = guard._open_reader(root / relative)
                    locks.callback(guard._kernel.CloseHandle, handle)
                    if guard._stream(handle)[0] != inputs["sha256"][relative].lower():
                        raise RuntimeError("Private Portal input changed before launch: " + relative)
            for name, content in files.items():
                _install(exe.parent / name, content, state["files"][name], lambda: runner.dump(journal, state), locks)
            state["phase"] = "deployed" if files else "observing"
            runner.dump(journal, state)
            yield
    finally:
        recover(args, executable, context)


def _hot_metrics(root, sample, metrics, diagnostics, wire, scope):
    from bridge_metrics import validate_hot_handoffs
    from bridge_summary import hot_segments
    from carrier_capture import hot_schedule

    plan = runner.independent_fixture_file(root / "bridge-hot-settings.json")
    if (runner.sha(plan) != sample["hot_settings_sha256"] or sample["end_qpc"] - sample["start_qpc"]
            != 10 * sample["session"]["frequency"]):
        raise ValueError("Protected hot plan or measurement duration changed")
    settings = hot_schedule(_read(plan)["hot_settings"], 10)
    if (not settings or len(settings) != len(sample["hot_settings"])
            or any(any(event[k] != v or type(event[k]) is not type(v) for k, v in item.items())
                   for item, event in zip(settings, sample["hot_settings"]))):
        raise ValueError("Protected hot commands differ from the approved plan")
    validate_hot_handoffs(sample, metrics)
    monitor = sample["presentmon"]
    if metrics.get("output_handoffs"):
        parts = monitor["segments"]
        if (monitor["chain"] is not None or monitor.get("available") is not True or not parts
                or not parts[-1].get("tail_observed") or len(parts) != len(metrics["output_intervals"])
                or any(any(part.get(k) != v for k, v in interval.items())
                       for part, interval in zip(parts, metrics["output_intervals"]))):
            raise ValueError("Unverified visible segments in protected hot capture")
        chains = {part["display_epoch"]: part["chain"] for part in parts}
    else:
        chains = {sample["display_epoch"]: monitor["chain"]}
    # The same chain address may return after a handoff. Scope each reduction
    # to both the setting interval and its independently verified visible epoch.
    segments = hot_segments(sample, metrics, diagnostics, [wire], scope)
    for segment, interval in zip(segments, sample["hot_intervals"], strict=True):
        segment.update(chain=chains[segment["display_epoch"]], start_qpc=interval["start_qpc"], end_qpc=interval["end_qpc"])
    observed = {part["display_epoch"] for part in segments if part["display"]["available"]}
    verified = (observed == chains.keys() and all(part["display"]["available"] or not part["source"]["frames"]
                                               for part in segments))
    metrics.update(sample_kind="hot_transitions", steady_state=False, segments=segments,
                   segments_verified=verified, display=dict(available=False, reason="hot_transitions",
                                                         receipts_available=False))


def capture_metrics(root, trial):
    """Use the collector's exact window, never the whole session or a nearby Present."""
    from bridge_metrics import IDENTITY, reduce_bridge

    capture = trial / "carrier-capture"
    sample = _read(capture / "capture.json")
    if sample["schema"] != "nr-nexus-carrier-capture/1" or sample.get("ok") is not True:
        raise ValueError("No completed Carrier capture")
    binding = _read(trial / "carrier-process.json")
    header = sample["session"]
    for side, bound, pid, window in (("source", "source", "source_pid", "source_window"),
                                     ("output", "carrier", "processor_pid", "output_window")):
        owner, actual = binding[bound], sample[side]
        if (actual["pid"] != owner["pid"] or actual["created"] != owner["created"]
                or Path(actual["path"]) != Path(owner["path"]) or header[pid] != actual["pid"]
                or header[window] != actual["hwnd"]):
            raise ValueError(f"Capture {side} identity differs from the protected session")
    carrier = binding["carrier"]
    if (Path(carrier["path"]) != root / CARRIER or carrier["generation"] != header["generation"]
            or binding["source"]["hwnd"] != header["source_window"]):
        raise ValueError("Wrong Carrier image, generation or source window")
    diagnostics = (root / CARRIER).with_name("NR-Nexus-Bridge.jsonl")
    if Path(sample["diagnostics"]) != diagnostics:
        raise ValueError("Capture references another run's diagnostics")
    if not diagnostics.is_file():
        diagnostics = trial / "final-logs/NR-Nexus-Carrier" / diagnostics.name
    wire = guard._plain_path(capture / "presentmon.npm1", file=True)
    monitor = sample["presentmon"]
    if runner.sha(wire) != monitor["sha256"].lower():
        raise ValueError("PresentMon receipt hash mismatch")
    scope = {key: header[key] for key in IDENTITY}
    scope.update(start_qpc=sample["start_qpc"], end_qpc=sample["end_qpc"])
    hot = "hot_settings_sha256" in sample or (root / "bridge-hot-settings.json").exists()
    if not hot or not sample.get("output_handoffs"):
        scope["chain"] = monitor["chain"]
    if not all(type(value) is int and value > 0 for value in scope.values()):
        raise ValueError("Incomplete capture interval, identity or physical swapchain")
    diagnostics = guard._plain_path(diagnostics, file=True)
    report = reduce_bridge(diagnostics, () if hot else [wire], **scope)
    if len(report["sessions"]) != 1:
        raise ValueError("Expected exactly one matching bridge diagnostic session")
    metrics = report["sessions"][0]
    if (metrics["session"] != header or metrics["active_frames"] != sample["source_frames"]
            or not hot and any(item["display_epoch"] != sample["display_epoch"] for item in metrics["output_intervals"])):
        raise ValueError("Capture, source transfers and output epoch do not describe the same window")
    if hot:
        _hot_metrics(root, sample, metrics, diagnostics, wire, scope)
    return report


def _new_report(path, report):
    text = json.dumps(report, ensure_ascii=False, indent=2, allow_nan=False)
    with guard._plain_path(path).open("x", encoding="utf-8") as stream:
        stream.write(text + "\n")


def summarize_capture(root, runner_code):
    """Keep valid measurements even if shutdown or another acceptance step failed."""
    from bridge_summary import protected_trial

    root = guard._plain_path(root)
    if runner.ROOT / "tmp" not in root.parents:
        raise ValueError("Expected a project-owned capture directory")
    journal = _read(root / JOURNAL)
    result = dict(schema="nr-nexus-bridge-analysis/1", runId=journal["runId"], game=journal["game"],
                  runner_exit_code=runner_code, deployment=journal["phase"], passed=False,
                  metrics="unavailable", normal_exit=False, guard_verified=False)
    try:
        guard._plain_path(root / "game-test")
        trial = protected_trial(root, journal, read_receipt=_read)
        result["trial"] = str(trial.relative_to(root))

        def receipt(name):
            try:
                value = _read(trial / name)
                if not isinstance(value, dict):
                    raise ValueError(f"Invalid {name}")
                return value
            except (OSError, ValueError) as error:
                result.setdefault("receipt_errors", {})[name] = str(error)
                return {}

        status = receipt("result.json")
        result.update(runner_result=status.get("result"), safe_exit=status.get("safe_exit"),
                      normal_exit=status.get("safe_exit") in ("normal_exit_confirmed", "benchmark_self_exit_confirmed"))
        result["guard"] = receipt("guard-complete.json")
        result["guard_verified"] = (status.get("guard") == "verified_original_hashes_and_released"
                                    and all(result["guard"].get(key) is True for key in
                                            ("verified", "owned_process_exited", "collectors_stopped")))
        capture_exit = receipt("capture-script-result.json")
        result["capture_exit_code"] = capture_exit.get("exit_code")
        report = capture_metrics(root, trial)
        metrics = report["sessions"][0]
        _new_report(root / "bridge-metrics.json", report)
        display = metrics["display"]
        verified = display["available"]
        if metrics.get("sample_kind") == "hot_transitions":
            verified = metrics["segments_verified"]
            result.update(sample_kind="hot_transitions", steady_state=False, segments_verified=verified,
                          metrics="segmented" if verified else "partial", aggregate_display_available=False)
        else:
            result["metrics"] = "available" if verified else "partial"
        if not verified:
            result["metrics_reason"] = display["reason"]
        result["capture_verified"] = (capture_exit.get("pid") == metrics["session"]["source_pid"]
                                      and capture_exit.get("exit_code") == 0)
        result["passed"] = (runner_code == 0 and status.get("result") == "passed" and result["normal_exit"]
                            and result["guard_verified"] and journal["phase"] == "restored"
                            and result["capture_verified"] and verified)
    except (OSError, KeyError, TypeError, ValueError) as error:
        result["error"] = str(error)
    _new_report(root / "bridge-analysis.json", result)
    return result


if __name__ == "__main__":
    import argparse

    parser = argparse.ArgumentParser(description="Summarize a protected Carrier capture offline")
    parser.add_argument("--summarize", type=Path, required=True)
    parser.add_argument("--runner-exit-code", type=int, required=True)
    args = parser.parse_args()
    analysis = summarize_capture(args.summarize, args.runner_exit_code)
    print(json.dumps(analysis, ensure_ascii=True))
    raise SystemExit(0 if analysis["passed"] else 1)
