import contextlib
import io
import unittest
from unittest.mock import patch

import numpy as np
from PIL import Image, ImageOps

import lad8_scene as lad


def sample(seed):
    return Image.fromarray(np.random.default_rng(seed).integers(0, 256, lad.SMALL[::-1], dtype=np.uint8))


def paint_focus(image, y, color=(211, 169, 42)):
    image.paste(color, (376, y - 5, 506, y + 6))


def modal_references():
    base = sample(11).convert("RGB")
    yes, no = base.copy(), base.copy()
    paint_focus(yes, 322)
    paint_focus(no, 351)
    return {"no": no, "yes": yes}


class Lad8SceneTests(unittest.TestCase):
    def test_each_reference_and_wrong_slot(self):
        refs = {state: sample(i) for i, state in enumerate(lad.REFS)}
        refs.update(modal_references())
        for state, image in refs.items():
            with self.subTest(state=state):
                self.assertTrue(lad.is_ref(image, refs, state)[0])
                if state != "slot":
                    self.assertFalse(lad.is_ref(image, refs, "slot")[0])

    def test_slot_requires_the_third_region_even_when_the_other_two_match(self):
        original = sample(8)
        changed = original.copy()
        left, top, right, bottom = lad.roi_box(lad.REFS["slot"][1][2])
        narrow = (left, top, left + (right - left) // 6, bottom)
        changed.paste(ImageOps.invert(original.crop(narrow)), narrow)
        matched, scores = lad.is_ref(changed, {"slot": original}, "slot")
        self.assertFalse(matched)
        self.assertGreaterEqual(scores[0], .84)
        self.assertGreaterEqual(scores[1], .90)
        self.assertLess(scores[2], .75)

    def test_focus_requires_one_gold_choice_and_actual_question(self):
        refs = modal_references()
        self.assertTrue(lad.is_ref(refs["no"], refs, "no")[0])
        self.assertTrue(lad.is_ref(refs["yes"], refs, "yes")[0])
        self.assertFalse(lad.is_ref(refs["yes"], refs, "no")[0])
        self.assertFalse(lad.is_ref(refs["no"], refs, "yes")[0])
        both_gold = refs["no"].copy()
        paint_focus(both_gold, 322)
        self.assertFalse(lad.is_ref(both_gold, refs, "no")[0])
        self.assertFalse(lad.is_ref(both_gold, refs, "yes")[0])
        no_question = refs["no"].copy()
        no_question.paste((0, 0, 0), (376, 264, 502, 289))
        self.assertFalse(lad.is_ref(no_question, refs, "no")[0])

    def test_narrow_check_retains_the_same_modal_when_the_wide_area_changes(self):
        refs = modal_references()
        variant = refs["no"].copy()
        irrelevant = (378, 369, 502, 401)
        variant.paste(ImageOps.invert(variant.crop(irrelevant)), irrelevant)
        self.assertLess(lad.corr(variant, refs["no"], (.430, .530, .570, .810)), .80)
        matched, scores = lad.is_ref(variant, refs, "no")
        self.assertTrue(matched)
        self.assertEqual(scores, [1., 1., 0., 1.])

    def test_small_question_shift_is_allowed_but_cool_pixels_do_not_count_as_gold(self):
        refs = modal_references()
        shifted = refs["no"].copy()
        question = shifted.crop((378, 266, 500, 287))
        shifted.paste(question, (380, 264))
        self.assertTrue(lad.is_ref(shifted, refs, "no")[0])
        paint_focus(shifted, 351, (140, 120, 235))
        matched, scores = lad.is_ref(shifted, refs, "no")
        self.assertFalse(matched)
        self.assertEqual(scores[-1], 0.)

    def test_flat_frame_and_raw_preview_geometry(self):
        with Image.new("RGB", lad.SIZE) as full:
            preview = lad.normalize(full)
            self.assertEqual(preview.size, lad.SMALL)
            self.assertEqual(lad.normalize(preview, preview=True).size, lad.SMALL)
            with self.assertRaises(ValueError):
                lad.normalize(preview)
        self.assertEqual(lad.is_ref(preview, {"title": sample(5)}, "title"), (False, [-1.]))

    def test_navigation_commits_the_five_observed_keys_only_after_predicates(self):
        refs = {state: sample(i) for i, state in enumerate(lad.REFS)}
        refs.update(modal_references())
        order = []
        result = lad.navigate_manual_02(refs, lambda state: refs[state].copy(), order.append,
                                        lambda state, frame, scores: order.append(state), 200.,
                                        before_title_action=lambda: order.append("check_module"),
                                        tick=lambda: 0.)
        self.assertEqual(result, {"scene": "manual-02", "slot": 2})
        self.assertEqual(order, ["title", "check_module", "ENTER", "main", "E", "slot", "E",
                                 "no", "UP", "yes", "E", "world"])

    def test_wrong_slot_refuses_to_open_the_modal_or_send_later_keys(self):
        refs = {state: sample(i) for i, state in enumerate(lad.REFS)}
        refs.update(modal_references())
        now, keys = [0.], []
        def observe(state):
            return refs["main" if state == "slot" else state].copy()
        with self.assertRaisesRegex(TimeoutError, "slot state"):
            lad.navigate_manual_02(refs, observe, keys.append, lambda *args: None, 185.,
                                  tick=lambda: now[0], sleep=lambda s: now.__setitem__(0, now[0]+s))
        self.assertEqual(keys, ["ENTER", "E"])

    def test_owner_gate_rejects_a_player_window_before_capture(self):
        with self.assertRaisesRegex(ValueError, "independently owned"):
            lad.run_manual_02({"pid": 7, "hwnd": 15, "path": "LikeADragon8.exe",
                               "title": "Like a Dragon: Infinite Wealth", "termination_authorized": False},
                              ".", 0.)

    def test_unreadable_image_is_a_cli_error_not_a_nonmatch(self):
        with patch.object(lad.Image, "open", side_effect=OSError("fixture read error")), contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit) as error:
                lad.main(["--image", "image.png", "--reference-dir", "refs", "--state", "title"])
        self.assertEqual(error.exception.code, 2)


if __name__ == "__main__":
    unittest.main()
