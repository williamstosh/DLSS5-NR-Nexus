import contextlib
import io
import os
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

import bg3_scene as bg

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from project_temp import project_temporary_directory


def ocr(*texts):
    return [{"text": text, "words": [{"text": text, "x": index * 10}]}
            for index, text in enumerate(texts)]


class Bg3MenuTests(unittest.TestCase):
    title = "地狱鹦鹉螺 - 0时00分"

    def test_main_peers_and_exact_load_by_default(self):
        self.assertIsNone(bg.choose(ocr("Continue", "Load Game"), "main", "Target"))
        rows = ocr("New Game", "Options", "Continue", "Load Game")
        self.assertEqual(bg.choose(rows, "main", "Target"), ("open_load", rows[3]))
        self.assertEqual(bg.choose(rows, "main", "Target", continue_target_proven=True),
                         ("continue", rows[2]))

    def test_missing_or_ambiguous_menu_control(self):
        rows = ocr("新游戏", "退出游戏", "继续")
        self.assertIsNone(bg.choose(rows, "main", self.title))
        rows = ocr("新遊戲", "選項", "載入遊戲", "載入遊戲")
        self.assertIsNone(bg.choose(rows, "main", self.title))

    def test_exact_target_and_one_confirm_button(self):
        rows = ocr("地狱鹦鹉螺", " 地 狱 鹦 鹉 螺 － 0 时 00 分 ", "载入")
        self.assertEqual(bg.choose(rows, "load", self.title), ("select_target", rows[1]))
        self.assertEqual(bg.choose(rows, "selected", self.title), ("confirm_target", rows[2]))
        self.assertIsNone(bg.choose(rows, "load", "Different slot"))
        self.assertIsNone(bg.choose(rows + ocr(self.title), "load", self.title))
        self.assertIsNone(bg.choose(rows + ocr("载入"), "selected", self.title))
        self.assertIsNone(bg.choose(rows + ocr("New Game"), "selected", self.title))

    def test_title_and_non_ocr_rows(self):
        rows = ocr("按任意鍵繼續")
        self.assertEqual(bg.choose([None, {"text": "press any key to continue"}] + rows,
                                   "title", ""), ("start", rows[0]))
        self.assertIsNone(bg.choose(rows * 2, "title", ""))


class Bg3LoadTests(unittest.TestCase):
    target = "Slot-一-42"
    request = b"Log: " + bg.REQUEST + target.encode()
    enter = b"Log: " + bg.ENTER_LEVEL

    def test_exact_request_before_the_load_transition(self):
        self.assertTrue(bg.loaded_exact_target(self.request + b"\r\n" + self.enter, self.target))
        self.assertFalse(bg.loaded_exact_target(self.enter + b"\n" + self.request, self.target))
        self.assertFalse(bg.loaded_exact_target(self.enter, self.target))

    def test_current_load_can_require_both_running_transitions_in_order(self):
        good = b"\n".join((self.request, self.enter, bg.SERVER_READY, bg.CLIENT_READY))
        self.assertTrue(bg.loaded_exact_target(good, self.target, require_running=True))
        wrong_order = b"\n".join((self.request, self.enter, bg.CLIENT_READY, bg.SERVER_READY))
        self.assertFalse(bg.loaded_exact_target(wrong_order, self.target, require_running=True))
        self.assertFalse(bg.loaded_exact_target(good + b"\n" + self.request, self.target, require_running=True))

    def test_continue_binds_the_actual_save_directory_and_rejects_a_tie(self):
        with project_temporary_directory() as temporary:
            profile = Path(temporary)
            story = profile / "Public/Savegames/Story"
            target = story / "Actor-1__Main/Main.lsv"
            older = story / "Actor-0__Autosave/Autosave.lsv"
            for path in (target, older):
                path.parent.mkdir(parents=True)
                path.touch()
            os.utime(target, ns=(3_000_000_000, 3_000_000_000))
            os.utime(older, ns=(2_000_000_000, 2_000_000_000))
            self.assertEqual(bg.latest_story_save(profile, target.parent.name)[0], target)
            with self.assertRaisesRegex(ValueError, "save directory"):
                bg.latest_story_save(profile, target.stem)
            os.utime(older, ns=(3_000_000_000, 3_000_000_000))
            with self.assertRaisesRegex(ValueError, "unique newest"):
                bg.latest_story_save(profile, target.parent.name)

    def test_wrong_or_repeated_incomplete_request(self):
        with self.assertRaises(ValueError):
            bg.loaded_exact_target(b"\n".join([self.request, self.enter, self.request + b"-other"]),
                                   self.target)
        self.assertFalse(bg.loaded_exact_target(b"\n".join([self.request, self.enter, self.request]),
                                                self.target))


class CliInputTests(unittest.TestCase):
    def test_unreadable_and_malformed_inputs_exit_2(self):
        cases = (("read_text", {"side_effect": OSError("cannot read")}, ["menu", "ocr.json", "--state", "main"]),
                 ("read_text", {"return_value": "["}, ["menu", "ocr.json", "--state", "main"]),
                 ("open", {"side_effect": OSError("cannot read")}, ["scene", "session.log", "--target-id", "slot"]))
        for func, effect, argv in cases:
            with self.subTest(argv=argv, func=func):
                with patch.object(bg.Path, func, **effect), contextlib.redirect_stderr(io.StringIO()):
                    with self.assertRaises(SystemExit) as error:
                        bg.main(argv)
                self.assertEqual(error.exception.code, 2)


if __name__ == "__main__":
    unittest.main()
