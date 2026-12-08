import contextlib
import io
import unittest
from unittest.mock import patch

from PIL import Image, ImageDraw

import pal7_scene as pal


def menu(*, dx=0, dy=0, omit=None):
    result = Image.new("RGB", pal.SIZE)
    draw = ImageDraw.Draw(result)
    x = pal.CONTINUE_X + dx
    for index, (y, _) in enumerate(pal.MENU_ROWS):
        if index != omit:
            draw.rectangle((x - 13, y + dy - 3, x - 10, y + dy + 7), fill="white")
            draw.rectangle((x - 4 + index, y + dy + 3, x + 5 + index, y + dy + 6), fill="white")
    return result


class MenuTests(unittest.TestCase):
    def test_exact_and_shifted_client_location(self):
        with menu() as ref, menu(dx=4, dy=-5) as seen:
            self.assertEqual(pal.locate_continue(ref, ref), (1955, 1251, [1.0] * 3))
            self.assertEqual(pal.locate_continue(seen, ref), (1959, 1246, [1.0] * 3))

    def test_require_both_neighbor_glyphs(self):
        with menu() as ref, menu(omit=1) as missing, menu(omit=2) as other:
            self.assertIsNone(pal.locate_continue(missing, ref))
            self.assertIsNone(pal.locate_continue(other, ref))

    def test_require_observed_client_geometry_and_nonempty_mask(self):
        with menu() as ref, Image.new("RGB", (1920, 1080)) as undersized:
            self.assertIsNone(pal.locate_continue(undersized, ref))
        with menu() as ref, Image.new("RGB", pal.SIZE) as blank:
            self.assertIsNone(pal.locate_continue(blank, ref))
            self.assertIsNone(pal.locate_continue(ref, blank))


class LoadedLogTests(unittest.TestCase):
    request = r"LogPal: LoadGame, Load from C:\Saved\steam\private\110.sav"
    loaded = "LogPal: Loading Done  map resoure: 1001"

    def test_only_request_then_exact_map_in_same_suffix(self):
        self.assertTrue(pal.loaded_save_110(self.request + "\r\n" + self.loaded))
        self.assertFalse(pal.loaded_save_110(self.loaded + "\n" + self.request))
        self.assertFalse(pal.loaded_save_110(self.loaded))
        self.assertFalse(pal.loaded_save_110(self.request + "\n" + self.loaded + "0"))

    def test_live_loading_done_line_with_terminal_punctuation(self):
        live = "[2026.12.05-19.28.31:803][673]Paladin_StreamingComponent: LevelLoadingDone() Change Map,  Loading Done  map resoure: 1001 . "
        self.assertTrue(pal.loaded_save_110(self.request + "\n" + live))
        self.assertFalse(pal.loaded_save_110(live))
        self.assertFalse(pal.loaded_save_110(self.request + "\n" + live.replace("1001 .", "10010 .")))

    def test_wrong_save_or_a_new_incomplete_load(self):
        with self.assertRaises(ValueError):
            pal.loaded_save_110(self.request + ".old\n" + self.loaded)
        self.assertFalse(pal.loaded_save_110("\n".join([self.request, self.loaded, self.request])))


class CliInputTests(unittest.TestCase):
    def test_unreadable_inputs_exit_2(self):
        cases = ((pal.Image, "open", ["--image", "image.png", "--reference", "ref.png"]),
                 (pal.Path, "open", ["--log", "session.log"]))
        for owner, func, argv in cases:
            with self.subTest(argv=argv):
                with patch.object(owner, func, side_effect=OSError("cannot read")), contextlib.redirect_stderr(io.StringIO()):
                    with self.assertRaises(SystemExit) as error:
                        pal.main(argv)
                self.assertEqual(error.exception.code, 2)


if __name__ == "__main__":
    unittest.main()
