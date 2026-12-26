"""Bring only the current synthetic source window to the foreground."""

import ctypes as C
from ctypes import wintypes as W
import hashlib
import json
from pathlib import Path
import sys
import time

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/game-test"))
import desktop


def activate(exe, pid, created):
    root = ROOT / "tmp/cross-api/pipeline"
    inputs = exe.parent / "inputs.json"
    if (exe.name != "source_app.exe" or exe.parent.parent != root or exe.resolve(strict=True) != exe
            or not inputs.is_file() or inputs.resolve(strict=True) != inputs):
        raise ValueError("Expected a project source fixture")
    images = [entry["sha256"] for entry in json.loads(inputs.read_text(encoding="utf-8-sig"))
              if entry["path"] == "source_app.exe"]
    if images != [hashlib.sha256(exe.read_bytes()).hexdigest().upper()]:
        raise ValueError("Unexpected source fixture image")
    identity = dict(pid=pid, path=str(exe), created=created)
    find = desktop.u.FindWindowExW
    find.argtypes = [W.HWND, W.HWND, W.LPCWSTR, W.LPCWSTR]
    find.restype = W.HWND
    deadline = time.monotonic() + 6
    while time.monotonic() < deadline:
        if not desktop.same_process(identity):
            raise RuntimeError("Source process identity changed")
        # Match the fixture class directly. Do not enumerate process images,
        # titles or CPU times for unrelated desktop applications.
        matches = []
        hwnd = None
        while hwnd := find(None, hwnd, "NexusSourceFixture", "NR Nexus source fixture"):
            owner = W.DWORD()
            if (desktop.u.GetWindowThreadProcessId(hwnd, C.byref(owner)) and owner.value == pid
                    and desktop.u.IsWindowVisible(hwnd)):
                matches.append(dict(identity, hwnd=int(hwnd)))
            if time.monotonic() >= deadline:
                raise TimeoutError("Fixture window lookup timed out")
        if len(matches) == 1:
            verified = desktop.ensure_foreground(matches[0])
            # The shared activation diagnostics include a previous foreground.
            # Persist only the checked fixture's receipt.
            return {field: verified[field] for field in ("hwnd", "pid", "created", "elapsed_ms")}
        if len(matches) > 1:
            raise RuntimeError("Multiple matching fixture windows")
        time.sleep(.05)
    raise TimeoutError("Fixture window not found")


if __name__ == "__main__":
    print(json.dumps(activate(Path(sys.argv[1]), int(sys.argv[2]), int(sys.argv[3]))))
