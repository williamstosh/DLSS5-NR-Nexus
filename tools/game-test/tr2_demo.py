r"""Protect the original 1997 Venice demo's reviewed HKCU settings.

The exact demo creates only System/Game below Core Design\Tomb Raider II.
Do not launch it under the ordinary no-registry-writes portable profile.
"""
from contextlib import contextmanager
import json
from pathlib import Path
import winreg

EXE_SHA256 = "0811efa84bfab8c458b9e29976088152db4c14601a99ca4910c75a2d009233aa"
LEVEL = Path("game/DATA/BOAT.TR2")
LEVEL_SHA256 = "e710716fcaf039fb3462e26e33f0ead8eb45bd01c8bbfa036c455a1d19823d9e"
PARENT = r"Software\Core Design"
ROOT = PARENT + r"\Tomb Raider II"
VIEWS = {"32": winreg.KEY_WOW64_32KEY, "64": winreg.KEY_WOW64_64KEY}
VALUES = {
    "System": frozenset(x.casefold() for x in (
        "AspectMode", "BilinearFiltering", "Disable16BitTextures", "DisableFMV",
        "Dither", "DontSortPrimitives", "FlipBroken", "FullScreen", "FullScreenBPP",
        "FullScreenHeight", "FullScreenWidth", "JoystickEnabled", "LaraMic",
        "LinearAdjustment", "NearestAdjustment", "PerspectiveCorrect",
        "PreferredDisplayAdapterGUID", "PreferredJoystickGUID", "PreferredSoundAdapterGUID",
        "RenderMode", "SoundEnabled", "TexelAdjustMode", "TripleBuffering",
        "WindowHeight", "WindowWidth", "ZBuffer")),
    "Game": frozenset(x.casefold() for x in (
        "DetailLevel", "Layout", "MusicVolume", "Sizer", "SoundFXVolume")),
}


class Registry:
    def read(self, path, view):
        try:
            key = winreg.OpenKey(winreg.HKEY_CURRENT_USER, path, 0, winreg.KEY_READ | view)
        except FileNotFoundError:
            return None
        with key:
            children, values, _ = winreg.QueryInfoKey(key)
            return {
                "children": sorted(winreg.EnumKey(key, i) for i in range(children)),
                "values": sorted((winreg.EnumValue(key, i) for i in range(values)), key=lambda v: v[0].casefold()),
            }

    def delete_matching_value(self, path, view, expected):
        name, value, kind = expected
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, path, 0,
                            winreg.KEY_QUERY_VALUE | winreg.KEY_SET_VALUE | view) as key:
            if winreg.QueryValueEx(key, name) != (value, kind):
                raise RuntimeError("TR2 registry value changed after observation: " + path + "\\" + name)
            winreg.DeleteValue(key, name)

    def delete_empty(self, path, view):
        state = self.read(path, view)
        if state is None:
            return
        if state["children"] or state["values"]:
            raise RuntimeError("TR2 registry key gained unexpected content: " + path)
        winreg.DeleteKeyEx(winreg.HKEY_CURRENT_USER, path, view, 0)


def snapshot(reg):
    result = {}
    for name, view in VIEWS.items():
        root = reg.read(ROOT, view)
        result[name] = {
            "parent_exists": reg.read(PARENT, view) is not None,
            "root": root,
            "children": {child: reg.read(ROOT + "\\" + child, view)
                         for child in (root["children"] if root else ()) if child in VALUES},
        }
    return result


def validate_new(state):
    for view in state.values():
        root = view["root"]
        if root is None:
            continue
        if root["values"] or set(root["children"]) - VALUES.keys():
            raise RuntimeError("TR2 test registry has unrecognized root values or subkeys; leave them intact")
        for child, data in view["children"].items():
            if (data is None or data["children"]
                    or any(name.casefold() not in VALUES[child] for name, _, _ in data["values"])):
                raise RuntimeError("TR2 test registry has unexpected content: " + child)


def restore(reg, before, active):
    if active():
        raise RuntimeError("TR2 process still running; preserve all settings")
    observed = snapshot(reg)
    validate_new(observed)
    for name, view in VIEWS.items():
        # HKCU\Software is usually one shared registry view. Resample before
        # changing the second view and identify any different concurrent edit.
        previous = observed[name]
        current = snapshot(reg)[name]
        if current["root"] is not None and current != previous:
            raise RuntimeError("TR2 registry changed concurrently; leave the new data")
        if current["root"]:
            for child, data in current["children"].items():
                path = ROOT + "\\" + child
                for entry in data["values"]:
                    reg.delete_matching_value(path, view, entry)
                reg.delete_empty(path, view)
            reg.delete_empty(ROOT, view)
        if not before[name]["parent_exists"]:
            parent = reg.read(PARENT, view)
            # A concurrently created unrelated Core Design sibling stays intact.
            if parent and not parent["children"] and not parent["values"]:
                reg.delete_empty(PARENT, view)
    after = snapshot(reg)
    if any(x["root"] is not None for x in after.values()):
        raise RuntimeError("TR2 test settings were not restored in both views")
    return observed, after


def verify_profile(plan):
    req = plan["request"]
    if (plan["source"]["sha256"] != EXE_SHA256 or req["legacy"] != "dx2"
            or req["adapter"].casefold() != "dgvoodoo" or req["api"] not in ("dx11", "dx12")):
        raise ValueError("Expected reviewed Tomb Raider II Venice demo and early Direct3D dgVoodoo path")
    if req.get("expected_close_status", 0) != 0:
        raise ValueError("TR2 shortcut verification requires exit status 0")
    return {"registry": ROOT, "views": ["32", "64"], "setup": "original dialog, verified hardware renderer"}


def level_input(plan):
    # Original LoadLevel uses CreateFileA(GENERIC_READ, shareMode=0).
    # Its exact Venice level needs a separate file identity; a persistent
    # GENERIC_READ handle on a hardlink blocks the game's exclusive read.
    verify_profile(plan)
    rows = [item for item in plan["links"] if Path(item["relative"]) == LEVEL]
    if (len(rows) != 1 or rows[0]["sha256"] != LEVEL_SHA256
            or rows[0]["role"] not in ("asset", "exclusive-read-asset")):
        raise ValueError("Expected the reviewed TR2 Venice level")
    return rows[0]


def verify_level_copy(item, out):
    import guard
    import runner
    source = guard._plain_path(Path(item["source"]), file=True)
    staged = guard._plain_path(out / item["relative"], file=True)
    if staged.samefile(source) or staged.stat().st_nlink != 1:
        raise ValueError("TR2 level requires an independent private file")
    source_digest, staged_digest = runner.sha(source), runner.sha(staged)
    if source_digest != item["sha256"] or staged_digest != item["sha256"]:
        raise ValueError("TR2 level contents changed")
    return dict(source_sha256=source_digest, staged_sha256=staged_digest, distinct_identity=True)


def protect_level_copy(item, out, stack):
    import guard
    handle, _ = guard._open_reader(Path(item["source"]))
    stack.callback(guard._kernel.CloseHandle, handle)
    if guard._stream(handle)[0] != item["sha256"]:
        raise ValueError("TR2 original level changed before game launch")
    # Keep the original protected; retain no open handle to the private copy.
    return verify_level_copy(item, out)


@contextmanager
def registry_guard(out, active, reg=None):
    reg = Registry() if reg is None else reg
    receipt = out / "tr2-registry.json"
    before = snapshot(reg)
    def record(*, status, **extra):
        receipt.write_text(json.dumps({"status": status, "before": before, **extra}, indent=2,
                                      default=lambda value: {"hex": value.hex()} if isinstance(value, bytes)
                                      else repr(value)), encoding="utf-8")
    if active() or any(v["root"] is not None for v in before.values()):
        # Never replace the player's existing Tomb Raider II installation settings.
        receipt.write_text(json.dumps({"status": "existing_settings_or_process",
                                       "present": {name: entry["root"] is not None
                                                   for name, entry in before.items()}}, indent=2),
                           encoding="utf-8")
        raise RuntimeError("Existing TR2 settings or process; original registry untouched")
    record(status="protected_original_absent")
    try:
        yield
    finally:
        try:
            observed, after = restore(reg, before, active)
        except Exception as error:
            record(status="preserved_unexpected_content", after=snapshot(reg), error=str(error))
            raise
        record(status="restored", created=observed, after=after)

def dialog_action(title, controls):
    """Classify only the verified demo's original controls, no guesses."""
    def matching(id, kind, text=None):
        hits = [row for row in controls if row["id"] == id
                and row["kind"].casefold() == kind.casefold()
                and (text is None or row["text"].replace("&", "").casefold() == text.casefold())]
        return hits[0] if len(hits) == 1 else None
    if any("please insert the tomb raider 2 cd" in row["text"].casefold()
           for row in controls):
        return "original_cd_required"
    # The property sheet supplies the system-localized IDOK label. Confirm
    # the unique ID and one of the labels actually observed with this demo.
    ok = matching(1, "Button")
    if ok and ok["text"].replace("&", "").casefold() not in ("ok", "确定"):
        ok = None
    # Resource 129 contains only IDOK and the custom control displaying
    # the original DEMO "Available Now" bitmap. It is not the CD error (165).
    advert = matching(1096, "Dude:TombRaiderII:DWWndClass")
    if (title == "Tomb Raider II Demo" and len(controls) == 2 and ok and ok["enabled"]
            and advert and advert["enabled"]):
        return "demo_notice"
    hardware = matching(1047, "Button", "Hardware 3D Acceleration")
    windowed = matching(1031, "Button", "Windowed")
    adapter = matching(1025, "ComboBox")
    if (hardware and hardware["enabled"] and windowed and ok
            and adapter and "dgvoodoo" in adapter["text"].casefold()):
        return "graphics_setup"
    return "manual_setup"


def setup_controls(window):
    """Read only relevant visible controls of the already verified owned HWND."""
    import ctypes as c
    import time
    import desktop
    if not desktop.window_alive(window):
        return []
    u, w = desktop.u, desktop.W
    u.GetDlgCtrlID.argtypes = [w.HWND]
    u.GetDlgCtrlID.restype = c.c_int
    u.GetClassNameW.argtypes = [w.HWND, w.LPWSTR, c.c_int]
    u.IsChild.argtypes = [w.HWND, w.HWND]
    u.IsWindowEnabled.argtypes = [w.HWND]
    send = u.SendMessageTimeoutW
    send.argtypes = [w.HWND, w.UINT, w.WPARAM, w.LPARAM, w.UINT, w.UINT, c.POINTER(c.c_size_t)]
    send.restype = w.LPARAM
    result = []
    deadline = time.monotonic() + .8

    def owns(hwnd):
        pid = w.DWORD()
        return (u.GetWindowThreadProcessId(hwnd, c.byref(pid)) and pid.value == window["pid"]
                and u.IsChild(window["hwnd"], hwnd) and u.IsWindowVisible(hwnd))

    @c.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)
    def collect(hwnd, _):
        if len(result) >= 50 or time.monotonic() >= deadline:
            return False
        if not owns(hwnd):
            return True
        klass = c.create_unicode_buffer(128)
        if not u.GetClassNameW(hwnd, klass, len(klass)):
            return True
        id = u.GetDlgCtrlID(hwnd)
        if klass.value.casefold() not in ("button", "static", "combobox", "dude:tombraiderii:dwwndclass"):
            return True
        text, count = c.create_unicode_buffer(256), c.c_size_t()
        if klass.value.casefold() != "dude:tombraiderii:dwwndclass":
            if not send(hwnd, 0x000D, len(text), c.addressof(text), 2, 100, c.byref(count)):
                return True
            if count.value >= len(text):
                return True
        checked = c.c_size_t()
        value = None
        if klass.value.casefold() == "button" and id in (1047, 1031):
            if send(hwnd, 0x00F0, 0, 0, 2, 100, c.byref(checked)):
                value = checked.value
        if owns(hwnd):
            result.append(dict(hwnd=int(hwnd), id=id, kind=klass.value, text=text.value,
                               enabled=bool(u.IsWindowEnabled(hwnd)), checked=value))
        return True

    u.EnumChildWindows(window["hwnd"], collect, 0)
    return result if desktop.window_alive(window) else []


def configure_dialog(window, action):
    """Confirm only a matched setup; leave unknown or disabled controls to owner."""
    import ctypes as c
    import desktop
    u, w = desktop.u, desktop.W
    desktop.ensure_foreground(window)

    def click(id):
        desktop.require_foreground(window, "TR2 setup")
        controls = setup_controls(window)
        if dialog_action(window["title"], controls) != action:
            raise RuntimeError("TR2 dialog changed before input")
        matches = [x for x in controls if x["id"] == id and x["kind"].casefold() == "button" and x["enabled"]]
        if len(matches) != 1:
            raise RuntimeError("TR2 setup control cannot be uniquely verified")
        hwnd = matches[0]["hwnd"]
        pid = w.DWORD()
        if (not u.GetWindowThreadProcessId(hwnd, c.byref(pid)) or pid.value != window["pid"]
                or not u.IsChild(window["hwnd"], hwnd) or not u.IsWindowVisible(hwnd)
                or not u.IsWindowEnabled(hwnd)):
            raise RuntimeError("TR2 setup control lost identity")
        desktop.require_foreground(window, "TR2 setup button")
        result = c.c_size_t()
        if not u.SendMessageTimeoutW(hwnd, 0x00F5, 0, 0, 2, 1000, c.byref(result)):
            raise RuntimeError("TR2 setup button did not return")

    if action == "demo_notice":
        click(1)
        return action
    if action != "graphics_setup":
        raise ValueError("Only reviewed TR2 setup controls are actionable")
    def checked(id):
        rows = [x for x in setup_controls(window) if x["id"] == id and x["kind"].casefold() == "button"]
        return len(rows) == 1 and rows[0]["checked"] == 1
    if not checked(1047):
        click(1047)
    if not checked(1031):
        click(1031)
    if not checked(1047) or not checked(1031):
        raise RuntimeError("TR2 hardware/windowed selection did not take effect")
    click(1)
    return action


def quit_shortcut(window, receipt):
    """Use the original demo readme's Alt-F4 shortcut on the verified source."""
    import ctypes as c
    import desktop
    # One SendInput batch preserves the chord and releases both keys without
    # sending a second close request to a subsequently foreground window.
    def event(key, up=False):
        flags = 8 | (1 if key in desktop.EXTENDED_KEYS else 0) | (2 if up else 0)
        return desktop.INPUT(type=1, ki=desktop.KEYBDINPUT(0, desktop.KEYS[key], flags, 0, 0))

    actions = (event("LALT"), event("F4"), event("F4", True), event("LALT", True))
    events = (desktop.INPUT * len(actions))(*actions)
    desktop.require_foreground(window, "TR2 Alt-F4")
    inserted = desktop.u.SendInput(len(events), events, c.sizeof(desktop.INPUT))
    receipt["events_inserted"] = inserted
    if inserted == len(events):
        return
    # Only release the potentially still pressed keys; do not re-send a down
    # event after partial input or deliver a second quit request.
    releases = actions[2:] if inserted == 2 else actions[3:] if inserted in (1, 3) else ()
    if releases:
        ups = (desktop.INPUT * len(releases))(*releases)
        receipt["release_events_inserted"] = desktop.u.SendInput(len(ups), ups, c.sizeof(desktop.INPUT))
        if receipt["release_events_inserted"] != len(ups):
            raise RuntimeError("TR2 Alt-F4 key release failed")
    raise RuntimeError("TR2 Alt-F4 input was incomplete")
