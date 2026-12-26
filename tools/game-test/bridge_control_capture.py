"""Capture a protected native or ReShade-only reference without game input."""
from pathlib import Path
import sys
import time

from static_capture import context, read


def capture(directory):
    import carrier_guard
    import desktop
    import guard
    import hdr_region
    import runner

    run, window, settings, remaining = context(guard._plain_path(directory), __file__, static_budget=False)
    runner.output_lifecycle.require_open_game_capture(run)
    target = read(run / "target.json")
    policy = target.get("bridge_control", {})
    mode = policy.get("mode")
    if (mode not in ("native", "reshade-only") or target.get("carrier") or target.get("preview_proxy_input")
            or bool(policy.get("source_host")) != (mode == "reshade-only")
            or policy.get("api") not in ("dx9", "dx10", "dx11")
            or carrier_guard.SOURCE_APIS.get(target.get("game")) != policy["api"]
            or not target.get("hdr_region")):
        raise ValueError("Expected a protected Direct3D control run with an HDR region reader")
    modules = read(run / "control-modules.json")
    if (modules["mode"] != mode or modules["game_sha256"] != policy["game_sha256"]
            or modules["unexpected"] != [] or modules["source"] != window):
        raise RuntimeError("Control startup evidence does not match the capture window")

    deadline = time.monotonic() + remaining

    def check():
        if (time.monotonic() >= deadline or any((run / name).exists() for name in
                ("capture-cancel.json", "capture-failed.json", "capture-complete.json", "capture-script-result.json"))):
            raise RuntimeError("Control capture is no longer active")
        desktop.require_foreground(window, "control capture")

    check()
    # Match the steady part of the bridge sample. The fresh module check itself
    # observes three seconds of stability before the single DDA observation.
    sample = deadline - max(5, settings["hold_seconds"] - 10)
    while time.monotonic() < sample:
        check()
        time.sleep(max(0, min(.25, sample - time.monotonic())))
    check()
    directory = guard._plain_path(run / "control-capture")
    directory.mkdir()
    verified = carrier_guard.verify_control(target, window, directory)
    if verified != mode + "_graphics_modules_confirmed":
        raise RuntimeError("Control modules changed")
    check()
    bounds = desktop.client_screen_rect(window)
    size = bounds[2] - bounds[0], bounds[3] - bounds[1]
    label = "control-client"
    receipt = hdr_region.capture(run, window, target["hdr_region"], label=label, roi=(0, 0, *size))
    check()
    image = run / runner.output_lifecycle.CAPTURE_REVIEW / (label + ".png")
    if (desktop.client_screen_rect(window) != bounds or (receipt["width"], receipt["height"]) != size
            or receipt["uniform"] or read(image.with_suffix(".json")) != receipt
            or runner.sha(image) != receipt["sha256"]
            or any(receipt[k] != window[k] or receipt["output_" + k] != window[k]
                   for k in ("pid", "created", "hwnd"))):
        raise RuntimeError("Control client image is invalid or changed")
    _, current, _, _ = context(run, __file__, static_budget=False)
    if current != window or read(run / "target.json") != target:
        raise RuntimeError("Control capture identity changed")
    runner.dump(directory / "capture.json", dict(mode=mode, source=window, modules=verified,
                evidence=receipt["evidence"], image=image.name, sha256=receipt["sha256"],
                desktop_qpc=receipt["desktop_qpc"], frequency=receipt["frequency"]))
    check()
    runner.dump(run / "capture-complete.json", dict(pid=window["pid"], completed=True))


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit("Expected one protected runner output directory")
    capture(Path(sys.argv[1]))
