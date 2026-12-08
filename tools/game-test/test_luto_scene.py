import contextlib
import io
import unittest
from unittest.mock import Mock, patch

import luto_scene as luto


def ocr(*labels):
    return {"lines": [{"text": label, "words": [{"text": label}]} for label in labels]}


class LutoTitleTests(unittest.TestCase):
    def test_complete_title_groups_in_english_and_chinese(self):
        self.assertTrue(luto.in_main_title(ocr("New Game", " OPTIONS ", "Credits", "Exit to Desktop")))
        self.assertTrue(luto.in_main_title(ocr("新 游 戏", "选项", "制作团队", "退出到桌面", "继续")))

    def test_partial_or_mixed_group_and_wordless_rows_do_not_match(self):
        self.assertFalse(luto.in_main_title(ocr("New Game", "Options", "Credits")))
        self.assertFalse(luto.in_main_title(ocr("New Game", "Options", "制作团队", "退出到桌面")))
        self.assertFalse(luto.in_main_title(ocr("Not New Game", "Options", "Credits", "Exit to Desktop")))
        incomplete = ocr("New Game", "Options", "Exit to Desktop")
        incomplete["lines"].append({"text": "Credits", "words": []})
        self.assertFalse(luto.in_main_title(incomplete))

    def test_both_capture_boundaries_must_match_when_given(self):
        args = ["--before", "before.json", "--after", "after.json"]
        for result, code in (([True, True], 0), ([True, False], 1)):
            with self.subTest(result=result):
                with patch.object(luto, "read_title", side_effect=result), contextlib.redirect_stdout(io.StringIO()):
                    self.assertEqual(luto.main(args), code)

    def test_owned_title_recaptures_until_the_real_state_and_writes_one_receipt(self):
        import desktop
        import runner

        session = Mock()
        session.window = {"pid": 2, "hwnd": 3, "created": 4, "termination_authorized": True,
                          "path": r"F:\Game\Luto-Win64-Shipping.exe", "title": "Luto "}
        session.out = luto.Path(".")
        session.observe.side_effect = [ocr("New Game"), ocr("New Game", "Options", "Credits", "Exit to Desktop")]
        with patch.object(desktop, "require_foreground") as checked, patch.object(runner, "dump") as writer:
            result = luto.confirm_owned_title(session, 5., phase="after", tick=lambda: 0., sleep=lambda _s: None)
        self.assertEqual(result["scene"], "main-title")
        self.assertEqual(result["phase"], "after")
        self.assertEqual(checked.call_count, 4)
        session.evidence.assert_called_once_with("luto-title-after")
        writer.assert_called_once_with(session.out / "luto-title-after-receipt.json", result)

    def test_live_adapter_never_adopts_a_player_window(self):
        session = Mock()
        session.window = {"pid": 2, "hwnd": 3, "created": 4, "termination_authorized": False,
                          "path": r"F:\Game\Luto-Win64-Shipping.exe", "title": "Luto "}
        with self.assertRaisesRegex(ValueError, "independently owned"):
            luto.confirm_owned_title(session, 5.)
        session.observe.assert_not_called()

    def test_missing_or_malformed_input_has_error_exit(self):
        for fixture in ("[", "{}", "{\"lines\": true}"):
            with self.subTest(fixture=fixture):
                with patch.object(luto.Path, "read_text", return_value=fixture), contextlib.redirect_stderr(io.StringIO()):
                    with self.assertRaises(SystemExit) as error:
                        luto.main(["--before", "invalid.json"])
                self.assertEqual(error.exception.code, 2)
        with patch.object(luto.Path, "read_text", side_effect=OSError("missing")), contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit) as error:
                luto.main(["--before", "missing.json"])
        self.assertEqual(error.exception.code, 2)


if __name__ == "__main__":
    unittest.main()
