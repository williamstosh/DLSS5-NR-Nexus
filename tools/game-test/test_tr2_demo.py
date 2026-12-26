from contextlib import ExitStack
import copy
import ctypes
import hashlib
import os
import tempfile
import unittest
from pathlib import Path
import tr2_demo as t

class FakeRegistry:
    def __init__(self):
        # Alias 32 and 64 in the same dict, like HKCU\Software.
        self.keys={}
    def make(self,path,values=()):
        self.keys[path]={"values":list(values),"children":[]}
        if "\\" in path:
            parent, child=path.rsplit("\\",1)
            if parent in self.keys:
                self.keys[parent]["children"].append(child)
    def read(self,path,view):
        return copy.deepcopy(self.keys.get(path))
    def delete_matching_value(self,path,view,expected):
        self.keys[path]["values"].remove(expected)
    def delete_empty(self,path,view):
        data=self.keys[path]
        assert not data["values"] and not data["children"]
        del self.keys[path]
        parent,child=path.rsplit("\\",1)
        if parent in self.keys:self.keys[parent]["children"].remove(child)

class RegistryTests(unittest.TestCase):
    def test_generated_settings_only(self):
        reg=FakeRegistry()
        before=t.snapshot(reg)
        reg.make(t.PARENT)
        reg.make(t.ROOT)
        reg.make(t.ROOT+"\\System",[("RenderMode",1,4),("ZBuffer",1,4)])
        reg.make(t.ROOT+"\\Game",[("Layout",b"x",3)])
        observed,after=t.restore(reg,before,lambda:False)
        self.assertFalse(reg.keys)
        self.assertIsNotNone(observed["32"]["root"])
        self.assertIsNone(after["32"]["root"])
        self.assertIsNone(after["64"]["root"])

    def test_existing_other_game_unchanged(self):
        reg=FakeRegistry();reg.make(t.PARENT);reg.make(t.PARENT+"\\Other")
        before=t.snapshot(reg)
        reg.make(t.ROOT);reg.make(t.ROOT+"\\Game",[("Layout",b"x",3)])
        t.restore(reg,before,lambda:False)
        self.assertEqual(set(reg.keys),{t.PARENT,t.PARENT+"\\Other"})

    def test_unknown_value_preserved(self):
        reg=FakeRegistry();before=t.snapshot(reg);reg.make(t.PARENT);reg.make(t.ROOT)
        reg.make(t.ROOT+"\\System",[("OtherValue",123,4)])
        snapshot=copy.deepcopy(reg.keys)
        with self.assertRaisesRegex(RuntimeError,"unexpected content"):
            t.restore(reg,before,lambda:False)
        self.assertEqual(reg.keys,snapshot)

    def test_active_process_preserves_all(self):
        reg=FakeRegistry();before=t.snapshot(reg);reg.make(t.PARENT);reg.make(t.ROOT)
        with self.assertRaisesRegex(RuntimeError,"still running"):
            t.restore(reg,before,lambda:True)
        self.assertIn(t.ROOT,reg.keys)

    def test_existing_TR2_settings_stop(self):
        reg=FakeRegistry();reg.make(t.PARENT);reg.make(t.ROOT)
        snapshot=copy.deepcopy(reg.keys)
        with tempfile.TemporaryDirectory() as out:
            with self.assertRaisesRegex(RuntimeError,"Existing TR2"):
                with t.registry_guard(Path(out),lambda:False,reg): self.fail("must not launch")
        self.assertEqual(reg.keys,snapshot)

    def test_exact_reviewed_image(self):
        plan={"source":{"sha256":t.EXE_SHA256},
              "request":{"legacy":"dx2","adapter":"dgVoodoo","api":"dx11"}}
        self.assertEqual(t.verify_profile(plan)["registry"],t.ROOT)
        plan["source"]["sha256"]="wrong"
        with self.assertRaises(ValueError): t.verify_profile(plan)

class LevelTests(unittest.TestCase):
    def test_only_reviewed_venice_asset(self):
        row = {"relative": str(t.LEVEL), "sha256": t.LEVEL_SHA256, "role": "asset"}
        plan = {"source": {"sha256": t.EXE_SHA256}, "links": [row],
                "request": {"legacy": "dx2", "adapter": "dgVoodoo", "api": "dx11"}}
        self.assertIs(t.level_input(plan), row)
        for key, invalid in (("sha256", "wrong"), ("relative", "game/DATA/OTHER.TR2"),
                             ("role", "config")):
            with self.subTest(key=key):
                bad = dict(plan, links=[dict(row, **{key: invalid})])
                with self.assertRaises(ValueError):
                    t.level_input(bad)
        with self.assertRaises(ValueError):
            t.level_input(dict(plan, links=[row, row.copy()]))

    def test_exclusive_read_private_copy_keeps_original_protected(self):
        import guard
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory)
            data = b"fixture level"
            source, staged = out / "original.TR2", out / "private.TR2"
            source.write_bytes(data)
            staged.write_bytes(data)
            row = {"source": str(source), "relative": staged.name,
                   "sha256": hashlib.sha256(data).hexdigest()}

            def original_loader_open(path):
                ctypes.set_last_error(0)
                handle = guard._kernel.CreateFileW(str(path), 0x80000000, 0, None, 3, 0x08000080, None)
                if handle == guard.INVALID_HANDLE_VALUE:
                    return ctypes.get_last_error()
                try:
                    return 0
                finally:
                    guard._kernel.CloseHandle(handle)

            self.assertEqual(original_loader_open(source), 0)
            with ExitStack() as stack:
                before = t.protect_level_copy(row, out, stack)
                self.assertEqual(original_loader_open(source), 32)
                self.assertEqual(original_loader_open(staged), 0)
                self.assertEqual(t.verify_level_copy(row, out), before)
            self.assertEqual(original_loader_open(source), 0)
            self.assertEqual(source.read_bytes(), data)
            alias = out / "alias.TR2"
            os.link(source, alias)
            with self.assertRaisesRegex(ValueError, "independent"):
                t.verify_level_copy(dict(row, relative=alias.name), out)
            staged.write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError, "contents changed"):
                t.verify_level_copy(row, out)


class SetupTests(unittest.TestCase):
    def controls(self):
        return [{"id": id, "kind": kind, "text": text, "enabled": enabled}
                for id, kind, text, enabled in (
                    (1047, "Button", "&Hardware 3D Acceleration", True),
                    (1031, "Button", "&Windowed", True),
                    (1025, "ComboBox", "dgVoodoo Virtual 3D Accelerated Card", True),
                    (1, "Button", "OK", True))]
    def test_confirmed_hardware_card(self):
        rows=self.controls()
        self.assertEqual(t.dialog_action("Setup", rows),"graphics_setup")
        rows[2]["text"]="Primary Display Driver"
        self.assertEqual(t.dialog_action("Setup", rows),"manual_setup")
    def test_system_localized_idok(self):
        rows=self.controls()
        rows[3]["text"]="确定"
        self.assertEqual(t.dialog_action("Tomb Raider II",rows),"graphics_setup")
        rows[3]["id"]=2
        self.assertEqual(t.dialog_action("Tomb Raider II",rows),"manual_setup")
        rows=self.controls()
        rows.append(dict(rows[-1],text="确定"))
        self.assertEqual(t.dialog_action("Tomb Raider II",rows),"manual_setup")
        rows=self.controls()
        rows[-1]["text"]="取消"
        self.assertEqual(t.dialog_action("Tomb Raider II",rows),"manual_setup")
    def test_disabled_or_ambiguous_hardware(self):
        rows=self.controls()
        rows[0]["enabled"]=False
        self.assertEqual(t.dialog_action("Setup", rows),"manual_setup")
        rows=self.controls()
        rows.append(rows[0].copy())
        self.assertEqual(t.dialog_action("Setup",rows),"manual_setup")
    def test_original_demo_notice_and_cd(self):
        ok={"id":1,"kind":"Button","text":"OK","enabled":True}
        image={"id":1096,"kind":"Dude:TombRaiderII:DWWndClass","text":"","enabled":True}
        self.assertEqual(t.dialog_action("Tomb Raider II Demo",[ok,image]),"demo_notice")
        self.assertEqual(t.dialog_action("Tomb Raider II Demo",[ok]),"manual_setup")
        self.assertEqual(t.dialog_action("Tomb Raider II",
          [{"id":65535,"kind":"Static","text":"Please insert the Tomb Raider 2 CD","enabled":True}]),
          "original_cd_required")
    def test_new_unknown_value_keeps_original_state(self):
        reg=FakeRegistry()
        before=t.snapshot(reg)
        reg.make(t.PARENT);reg.make(t.ROOT);reg.make(t.ROOT+r"\System",[("ZBuffer",1,4),("UserDifferent",2,4)])
        state=copy.deepcopy(reg.keys)
        with self.assertRaises(RuntimeError):t.restore(reg,before,lambda:False)
        self.assertEqual(state,reg.keys)

if __name__ == "__main__":
    unittest.main()
