import contextlib
import io
import unittest
from unittest.mock import patch

import numpy as np
from PIL import Image, ImageOps

import lad8_scene as lad


def sample(seed):
    return Image.fromarray(np.random.default_rng(seed).integers(0, 256, lad.SMALL[::-1], dtype=np.uint8))


class Lad8SceneTests(unittest.TestCase):
    def test_each_reference_and_wrong_slot(self):
        refs = {state: sample(i) for i, state in enumerate(lad.REFS)}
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

    def test_focus_requires_the_opposite_to_score_lower(self):
        no = sample(3)
        yes = no.copy()
        box = lad.roi_box(lad.REFS["yes"][1][-1])
        yes.paste(ImageOps.invert(no.crop(box)), box)
        refs = {"no": no, "yes": yes}
        self.assertTrue(lad.is_ref(no, refs, "no")[0])
        self.assertTrue(lad.is_ref(yes, refs, "yes")[0])
        self.assertFalse(lad.is_ref(yes, refs, "no")[0])
        self.assertFalse(lad.is_ref(no, {"no": no, "yes": no}, "no")[0])

    def test_flat_frame_and_raw_preview_geometry(self):
        with Image.new("RGB", lad.SIZE) as full:
            preview = lad.normalize(full)
            self.assertEqual(preview.size, lad.SMALL)
            self.assertEqual(lad.normalize(preview, preview=True).size, lad.SMALL)
            with self.assertRaises(ValueError):
                lad.normalize(preview)
        self.assertEqual(lad.is_ref(preview, {"title": sample(5)}, "title"), (False, [-1.]))

    def test_unreadable_image_is_a_cli_error_not_a_nonmatch(self):
        with patch.object(lad.Image, "open", side_effect=OSError("fixture read error")), contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit) as error:
                lad.main(["--image", "image.png", "--reference-dir", "refs", "--state", "title"])
        self.assertEqual(error.exception.code, 2)


if __name__ == "__main__":
    unittest.main()
