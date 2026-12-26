"""One read-only DDA client crop inside a live protected runner.

Before starting the game call prepare(runner.ROOT, dll_path) with the return
value of tests/cross_api/hdr_region.ps1 and store it as cfg["hdr_region"].
The worker passes that value to capture(out, window, settings, label=...).
The PNG is a local sRGB viewing copy of the desktop composition. It is not a
game backbuffer capture, a measured panel luminance or a visual acceptance.
"""
import ctypes as ct
from ctypes import wintypes as wt
import hashlib
import importlib.util
import io
import json
import math
from pathlib import Path
import re

import guard


class _Identity(ct.Structure):
    _fields_ = [("pid", wt.DWORD), ("created", ct.c_uint64), ("window", wt.HWND), ("path", wt.LPCWSTR)]


class _Request(ct.Structure):
    _fields_ = [("bytes", wt.UINT), ("source", _Identity), ("carrier", _Identity),
                ("client", wt.RECT), ("region", wt.RECT)]


def _digest(path):
    with guard._plain_path(path, file=True).open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def _read(path):
    return json.loads(guard._plain_path(path, file=True).read_text(encoding="utf-8-sig"))


def prepare(root, dll_path):
    """Bind the exact helper and tested C++ inputs, also for the copied worker."""
    root = guard._plain_path(root)
    if root.drive.upper() != "D:" or ct.sizeof(_Request) != 104 or not importlib.util.find_spec("numpy"):
        raise ValueError("HDR capture requires D: and x64 Python with NumPy")
    dll = guard._plain_path(root / dll_path, file=True)
    if (dll.parent.parent != root / "tmp/cross-api/hdr-region" or dll.name != "hdr_region.dll"
            or not re.fullmatch("[0-9a-f]{32}", dll.parent.name) or dll.stat().st_nlink != 1):
        raise ValueError("Expected an isolated project HDR reader")
    marker = _read(dll.with_name("artifact-lifecycle.json"))
    artifact = _read(dll.with_name("region.json"))
    inputs = ("tests/cross_api/hdr_region.cpp", "tests/cross_api/source_frame.hpp", "hdr/display.hpp", "hdr/config.hpp")
    digest = _digest(dll)
    if (marker["status"] != "Passed" or Path(marker["entry"]) != root / "tests/cross_api/hdr_region.ps1"
            or artifact.get("schema") != 1 or artifact.get("cpuCheck") is not True
            or artifact["dll"].lower() != digest or set(artifact["files"]) != set(inputs)
            or any(_digest(root / path) != artifact["files"][path].lower() for path in inputs)):
        raise RuntimeError("HDR reader build or source identity mismatch")
    return dict(root=str(root), dll=str(dll), sha256=digest, module_sha256=_digest(Path(__file__)))


def _region(client, roi):
    left, top, right, bottom = client
    cw, ch = right - left, bottom - top
    # Keep the default away from rounded corners and common corner HUDs.
    if roi is None:
        roi = (cw // 8, ch // 8, cw - 2 * (cw // 8), ch - 2 * (ch // 8))
    if len(roi) != 4 or any(type(v) is not int for v in roi):
        raise ValueError("Expected an integer client x/y/width/height")
    x, y, width, height = roi
    if (x < 0 or y < 0 or x + width > cw or y + height > ch or not 1 <= width <= 8192
            or not 1 <= height <= 8192 or width * height > 33554432):
        raise ValueError("Invalid client capture region")
    return left + x, top + y, left + x + width, top + y + height


def _preview(raw, width, height, meta):
    """Interpret the duplication texture, independently of the game signal."""
    import numpy as np
    from PIL import Image
    from PIL.PngImagePlugin import PngInfo

    fmt, color = meta["format"], meta["output_color"]
    # An 8-bit duplicate on an HDR desktop may already have clipped. A packed
    # surface alone cannot establish PQ, so require matching output evidence.
    encoding = {
        (87, 0): "bgra8_srgb", (28, 0): "rgba8_srgb", (24, 0): "rgb10_sdr",
        (24, 12): "rgb10_pq_bt2020", (10, 12): "scrgb", (10, 1): "scrgb", (10, 0): "rgba16f_linear_sdr",
    }.get((fmt, color))
    if not encoding:
        raise ValueError("Unsupported or ambiguous DDA format/output color pair")
    hdr = color in (1, 12)
    white = meta["sdr_white_nits"]
    if not math.isfinite(white) or not 0 <= white <= 10000:
        raise ValueError("Invalid output SDR white")
    reference = (white or 203.) if hdr else 80.
    pixels = np.empty((height, width, 3), dtype=np.uint8)
    peak = 0.
    negative = 0
    if fmt in (28, 87):
        rgba = np.frombuffer(raw, dtype=np.uint8).reshape(height, width, 4)
        pixels[:] = rgba[:, :, 2::-1] if fmt == 87 else rgba[:, :, :3]
    else:
        if fmt == 24:
            packed = np.frombuffer(raw, dtype="<u4").reshape(height, width)
            if hdr:
                # ST.2084 full range, then linear BT.2020 -> BT.709 D65.
                code = (np.arange(1024, dtype=np.float64) / 1023.) ** (32. / 2523.)
                nits = 10000. * (np.maximum(code - 3424. / 4096., 0.) /
                                 (2413. / 128. - 2392. / 128. * code)) ** (16384. / 2610.)
                table = nits.astype(np.float32)
                to709 = np.array([[1.660491, -.587641, -.072850], [-.124550, 1.132900, -.008350],
                                  [-.018151, -.100579, 1.118730]], dtype=np.float32)
        else:
            floats = np.frombuffer(raw, dtype="<f2").reshape(height, width, 4)
        # Bound scratch space for 4K and larger desktops. Do not normalize
        # each frame by its maximum, which would hide exposure differences.
        for y in range(0, height, 96):
            rows = slice(y, y + 96)
            if fmt == 10:
                linear = floats[rows, :, :3].astype(np.float32) * 80.
                if not np.isfinite(linear).all():
                    raise ValueError("Nonfinite FP16 display samples")
            else:
                rgb = np.stack([(packed[rows] >> shift) & 1023 for shift in (0, 10, 20)], axis=-1)
                if not hdr:
                    pixels[rows] = (rgb * 255 + 511) // 1023
                    continue
                linear = table[rgb] @ to709.T
            negative += int((linear < 0).sum())
            np.maximum(linear, 0., out=linear)
            peak = max(peak, float(linear.max()))
            linear /= reference
            if hdr:
                # Preserve low tones and ratios. A smooth shoulder starts at
                # 75% of the display SDR white and asymptotically reaches 1.
                maximum = linear.max(axis=2, keepdims=True)
                shoulder = 1. - .25 / (1. + 4. * np.maximum(maximum - .75, 0.))
                linear *= np.where(maximum > .75, shoulder / np.maximum(maximum, .75), 1.)
            encoded = np.where(linear <= .0031308, linear * 12.92, 1.055 * linear ** (1. / 2.4) - .055)
            pixels[rows] = np.rint(np.clip(encoded, 0., 1.) * 255.)
    png = io.BytesIO()
    tags = PngInfo()
    tags.add(b"sRGB", b"\x00")
    with Image.fromarray(pixels) as image:
        image.save(png, format="PNG", pnginfo=tags, compress_level=2)
    return png.getvalue(), dict(encoding=encoding, preview="sRGB",
        operator="max_rgb_shoulder_0.75" if hdr else "sdr",
        reference_white_nits=reference if hdr else None, reference_fallback=bool(hdr and not white),
        max_pre_map_channel_nits=peak if hdr else None, negative_channels=negative,
        uniform=bool(np.all(pixels == pixels[0, 0])), white_fraction=float(np.all(pixels == 255, axis=2).mean()))


def _verify(run, source, settings, carrier):
    from runner import output_lifecycle
    root = Path(settings["root"])
    run = output_lifecycle.require_open_game_capture(run)
    if root.drive.upper() != "D:" or not root.is_absolute() or root / "tmp" not in run.parents:
        raise ValueError("Expected a protected run in the D: project tmp tree")
    target = _read(run / "target.json")
    manifest = _read(run / "source-manifest.json")
    owned = _read(run / "owned-process.json")
    keys = ("pid", "created", "hwnd", "path")
    reader = [item["sha256"] for item in manifest["files"] if item["name"] == "hdr_region.py"]
    if (reader != [settings["module_sha256"]] or manifest.get("target_sha256") != _digest(run / "target.json")
            or target.get("hdr_region") != settings
            or any(type(source[k]) is not int or source[k] <= 0 for k in keys[:3])
            or any(source[k] != owned[k] for k in keys) or Path(source["path"]) != Path(target["executable"])
            or bool(target.get("carrier")) != (carrier is not None)
            or (run / "capture-cancel.json").exists() or (run / "capture-failed.json").exists()):
        raise RuntimeError("Protected source or region settings changed")
    if carrier is not None:
        mapped = _read(run / "carrier-process.json")
        policy = target["carrier"]
        if (any(mapped["source"][k] != source[k] for k in keys) or mapped["carrier"] != carrier
                or carrier["source_pid"] != source["pid"] or carrier["source_hwnd"] != source["hwnd"]
                or carrier["pid"] == source["pid"] or carrier["created"] < source["created"]
                or carrier["path"] != policy["executable"]
                or mapped["carrier_modules"].get(carrier["path"]) != policy["hashes"][carrier["path"]]):
            raise RuntimeError("Protected Carrier identity changed")
    return guard._plain_path(run / output_lifecycle.CAPTURE_REVIEW)


def _output_window(ident):
    import desktop
    find = desktop.u.FindWindowExW
    find.argtypes, find.restype = [wt.HWND, wt.HWND, wt.LPCWSTR, wt.LPCWSTR], wt.HWND
    current, match = None, None
    for _ in range(128):
        current = find(None, current, "NRNexusCarrierOutput", None)
        if not current:
            break
        pid = wt.DWORD()
        if desktop.u.GetWindowThreadProcessId(current, ct.byref(pid)) and pid.value == ident["pid"]:
            if match:
                raise RuntimeError("Multiple Carrier output windows")
            match = current
    else:
        raise RuntimeError("Unstable Carrier output enumeration")
    if not match or not desktop.window_alive(dict(ident, hwnd=match)):
        raise RuntimeError("Bound Carrier output unavailable")
    return match


def _read_region(source, output, settings, client, region):
    def identity(target):
        return _Identity(target["pid"], target["created"], target["hwnd"], target["path"]) if target else _Identity()
    request = _Request(ct.sizeof(_Request), identity(source), identity(output), wt.RECT(*client), wt.RECT(*region))
    capacity = (region[2] - region[0]) * (region[3] - region[1]) * 8
    pixels = bytearray(capacity)
    receipt = ct.create_string_buffer(2048)
    handle, _ = guard._open_reader(Path(settings["dll"]))
    try:
        if guard._stream(handle)[0] != settings["sha256"]:
            raise RuntimeError("HDR reader changed at launch")
        dll = ct.WinDLL(settings["dll"], winmode=0x800)
        read = dll.ReadHdrRegion
        read.argtypes = [ct.POINTER(_Request), ct.c_void_p, ct.c_size_t, ct.c_char_p, ct.c_size_t]
        read.restype = ct.c_int
        if read(ct.byref(request), (ct.c_ubyte * capacity).from_buffer(pixels), capacity, receipt, len(receipt)):
            raise RuntimeError(receipt.value.decode("ascii", errors="replace"))
    finally:
        guard._kernel.CloseHandle(handle)
    meta = json.loads(receipt.value)
    if (not 0 < meta["begin_qpc"] < meta["desktop_qpc"] <= meta["acquired_qpc"]
            or meta["frequency"] <= 0 or meta["accumulated"] < 1):
        raise RuntimeError("Invalid desktop timing receipt")
    return memoryview(pixels)[:capacity if meta["format"] == 10 else capacity // 2], meta


def capture(out, window, settings, *, label, carrier=None, roi=None):
    """Read one fresh, unobscured client crop. The runner owns all input and activation."""
    import desktop
    if not re.fullmatch(r"[a-zA-Z0-9][a-zA-Z0-9_-]{0,63}", label):
        raise ValueError("Invalid local review label")
    run = guard._plain_path(out)
    review = _verify(run, window, settings, carrier)
    if prepare(Path(settings["root"]), settings["dll"]) != settings:
        raise RuntimeError("Stale region reader or worker")
    desktop.require_foreground(window, "HDR client observation")
    client = desktop.client_screen_rect(window)
    region = _region(client, roi)
    output = dict(carrier, hwnd=_output_window(carrier)) if carrier else None
    width, height = region[2] - region[0], region[3] - region[1]
    png_path, info_path = review / (label + ".png"), review / (label + ".json")
    if png_path.exists() or info_path.exists():
        raise FileExistsError("Observation label already used")
    raw, meta = _read_region(window, output, settings, client, region)
    png, mapping = _preview(raw, width, height, meta)
    desktop.require_foreground(window, "HDR observation publication")
    if (desktop.client_screen_rect(window) != client or (output and _output_window(carrier) != output["hwnd"])
            or _verify(run, window, settings, carrier) != review):
        raise RuntimeError("Protected capture target changed")
    review.mkdir(exist_ok=True)
    guard._plain_path(review)
    receipt = dict(schema=1, evidence="desktop_duplication_client_preview", visual_acceptance=False,
                   pid=window["pid"], created=window["created"], hwnd=window["hwnd"],
                   output_pid=output["pid"] if output else window["pid"],
                   output_created=output["created"] if output else window["created"],
                   output_hwnd=output["hwnd"] if output else window["hwnd"],
                   generation=carrier["generation"] if carrier else None,
                   client_width=client[2] - client[0], client_height=client[3] - client[1],
                   x=region[0] - client[0], y=region[1] - client[1], width=width, height=height,
                   reader_sha256=settings["sha256"], raw_sha256=hashlib.sha256(raw).hexdigest(),
                   sha256=hashlib.sha256(png).hexdigest(), **mapping, **meta)
    with png_path.open("xb") as stream:
        stream.write(png)
    with info_path.open("x", encoding="utf-8") as stream:
        json.dump(receipt, stream, indent=2, allow_nan=False)
    return receipt
