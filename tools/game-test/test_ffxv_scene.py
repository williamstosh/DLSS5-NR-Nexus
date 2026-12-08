import hashlib
import json
from pathlib import Path
import sys
import unittest
from unittest.mock import Mock, patch

from PIL import Image, ImageDraw

import ffxv_scene
import steam_game

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from project_temp import project_temporary_directory


class FfxvSceneTests(unittest.TestCase):
    def test_slot_rejects_other_focused_row_and_changed_clock(self):
        reference = Image.new("RGB", (960, 540), (28, 28, 28))
        draw = ImageDraw.Draw(reference)
        draw.rectangle((480, 423, 490, 429), fill="white")
        draw.rectangle((468, 456, 487, 464), fill="white")
        draw.rectangle((359, 401, 366, 407), fill="white")
        self.assertTrue(ffxv_scene.qualify_slot(reference, reference)[0])
        wrong_row = reference.copy()
        ImageDraw.Draw(wrong_row).rectangle(ffxv_scene.OTHER_ARROW, fill="white")
        self.assertFalse(ffxv_scene.qualify_slot(wrong_row, reference)[0])
        wrong_clock = reference.copy()
        ImageDraw.Draw(wrong_clock).rectangle(ffxv_scene.CLOCK, fill=(28, 28, 28))
        self.assertFalse(ffxv_scene.qualify_slot(wrong_clock, reference)[0])

    def test_confirm_selected_yes_not_just_a_visible_dialog(self):
        no = Image.new("RGB", (1350, 759), (24, 24, 24))
        yes = no.copy()
        ImageDraw.Draw(no).rectangle((631, 416, 717, 431), fill="white")
        ImageDraw.Draw(yes).rectangle((632, 390, 717, 404), fill="white")
        reference = {"confirm": no, "yes-picked": yes}
        self.assertTrue(ffxv_scene.qualify_menu("confirm", no, reference)[0])
        self.assertTrue(ffxv_scene.qualify_menu("yes-picked", yes, reference)[0])
        self.assertFalse(ffxv_scene.qualify_menu("yes-picked", no, reference)[0])

    def test_navigation_qualifies_each_state_and_does_not_press_in_final_world(self):
        observed = []
        controller = Mock()
        controller.attach.side_effect = lambda: observed.append("attach")
        controller.press.side_effect = observed.append

        def stage(_owner, label, *_rest):
            observed.append(label)

        with (patch.object(ffxv_scene, "next_frame", side_effect=stage),
              patch.object(ffxv_scene.time, "monotonic", return_value=1),
              patch.object(ffxv_scene.time, "sleep")):
            ffxv_scene.navigate({}, None, {}, controller, 10, None, lambda: observed.append("module"))
        self.assertEqual(observed, [
            "opening", "module", "attach", "opening", "A", "slot05", "A", "confirm", "UP",
            "yes-picked", "A", "world", "START", "pause", "B", "world"])

    def test_05_is_uniquely_pinned_with_the_graphics_profile(self):
        with project_temporary_directory() as temporary:
            root = Path(temporary)
            store = root / "Steam/fixture/savestorage"
            save = store / "gameplay/slot4/gameplay0.save"
            save.parent.mkdir(parents=True)
            save.write_bytes(b"qualified-05")
            graphics = store / "GraphicsConfig.ini"
            graphics.write_bytes(b"qualified graphics")
            sha = lambda path: hashlib.sha256(path.read_bytes()).hexdigest()
            (root / "target.json").write_text(json.dumps(dict(save_sha256=sha(save),
                                                            graphics_sha256=sha(graphics))), encoding="utf-8")
            self.assertEqual(ffxv_scene.resolve_05(root, root / "Steam", sha), (save, graphics))
            graphics.write_bytes(b"changed graphics")
            with self.assertRaisesRegex(ValueError, "graphics configuration differs"):
                ffxv_scene.resolve_05(root, root / "Steam", sha)


class FfxvLaunchTests(unittest.TestCase):
    def test_only_the_native_pid_returned_by_popen_gets_termination_authority(self):
        cfg = dict(steam=r"D:\Fixture\Steam.exe", executable=r"D:\Fixture\ffxv_s.exe",
                   app_id="637650", startup_timeout=54)
        pairs = [dict(ExecutablePath=cfg["steam"])]
        session = steam_game.SteamSession.__new__(steam_game.SteamSession)
        session.cfg, session.out, session.window = cfg, Path(r"D:\Fixture\run"), None
        session.status, session.event = {}, Mock()
        child = Mock(pid=45)
        child.poll.return_value = None
        window = dict(pid=45, path=cfg["executable"], created=100, hwnd=35, title="FINAL FANTASY XV")
        with (patch.object(steam_game.subprocess, "Popen", return_value=child) as launch,
              patch.object(steam_game.runner, "process_inventory", return_value=pairs),
              patch.object(steam_game.runner, "dump") as receipt,
              patch.object(steam_game.desktop, "process_path", return_value=cfg["executable"]),
              patch.object(steam_game.desktop, "process_metrics", return_value=dict(created=100)),
              patch.object(steam_game.desktop, "same_process", return_value=True),
              patch.object(steam_game.desktop, "window_alive", return_value=True),
              patch.object(steam_game, "bound_windows", return_value=[window])):
            session.launch_direct_steam_game()
        self.assertEqual(launch.call_args.args[0], [cfg["executable"]])
        self.assertEqual(launch.call_args.kwargs["env"]["SteamAppId"], "637650")
        receipt_rows = [(args[0].name, args[1]) for args, _ in receipt.call_args_list]
        self.assertEqual(receipt_rows[0][0], "startup-pending.json")
        self.assertEqual(receipt_rows[1][1]["pid"], 45)
        self.assertEqual(receipt_rows[1][1]["hwnd"], 0)
        self.assertEqual(receipt_rows[2][1]["hwnd"], 35)
        self.assertTrue(receipt_rows[2][1]["termination_authorized"])


if __name__ == "__main__":
    unittest.main()
