"""Reviewed Steam 1999 Tomb Raider IV original, Direct3D 3 / DirectX 6.1."""
from pathlib import Path
import tr2_demo as core

EXE_SHA256 = "1ae1e16a111598f087c661323b5e920ef8e23d922b6abf5168682e9a6ad986d1"
TITLE = Path("game/data/title.tr4")
TITLE_SHA256 = "5c6cd8aafa50dad419ad8b6affcca6a2d5a9df3210c3934b1032fbaa5b188434"
ROOT = core.PARENT + r"\Tomb Raider IV"
# The reviewed image holds this finite settings catalog adjacent to its
# System/Game key names. Permit only these names under the test's absent root;
# their precise placement may differ across the game's setup and save paths.
SETTINGS = frozenset(x.casefold() for x in (
    "Setup", "DD", "D3D", "DS", "VMode", "TFormat", "Filter", "BumpMap", "HardWare",
    "DisableSound", "TextLow", "BumpLow", "Window", "Volumetric", "NoFMV",
    "ControlMethod", "MusicVolume", "SFXVolume", "SoundQuality", "AutoTarget",
    "WindowX", "WindowY", *(f"Key{i}" for i in range(18))))
VALUES = {"System": SETTINGS, "Game": SETTINGS}

def verify_profile(plan):
    req = plan["request"]
    if (plan["source"]["sha256"] != EXE_SHA256 or req["legacy"] != "dx6"
            or req["adapter"].casefold() != "dgvoodoo" or req["api"] not in ("dx11", "dx12")
            or req.get("expected_close_status", 0) != 0):
        raise ValueError("Expected the reviewed original TR4 DirectX 6.1 image and dgVoodoo path")
    title = [row for row in plan["links"] if Path(row["relative"]) == TITLE]
    if len(title) != 1 or title[0]["sha256"] != TITLE_SHA256 or title[0]["role"] != "asset":
        raise ValueError("Expected the reviewed original TR4 title level")
    return dict(registry=ROOT, views=["32", "64"], title_level=title[0],
                setup_resource=109, api="IDirect3D3 / DirectX 6.1")

def registry_guard(out, active, reg=None):
    return core.registry_guard(out, active, reg, root_path=ROOT, values=VALUES, label="TR4")

def setup_controls(window):
    return core.setup_controls(window, check_ids=(1010, 1025))

def dialog_action(title, controls):
    # Resource 109's labels are localized dynamically; IDs/roles and the
    # selected dgVoodoo card are the stable facts for the locked executable.
    def unique(id, kind):
        rows = [row for row in controls if row["id"] == id and row["kind"].casefold() == kind]
        return rows[0] if len(rows) == 1 else None
    adapter = unique(1000, "combobox")
    hardware = unique(1010, "button")
    software = unique(1011, "button")
    windowed = unique(1025, "button")
    ok = unique(1, "button")
    if (title == "Tomb Raider - The Last Revelation" and adapter
            and "dgvoodoo" in adapter["text"].casefold()
            and hardware and hardware["enabled"] and software
            and windowed and windowed["enabled"] and ok and ok["enabled"]
            and ok["text"].replace("&", "").casefold() in ("ok", "确定")):
        return "graphics_setup"
    return "manual_setup"

def configure_dialog(window, action):
    return core.configure_dialog(window, action, classify=dialog_action, read_controls=setup_controls,
                                 hardware_id=1010, windowed_id=1025, label="TR4")
