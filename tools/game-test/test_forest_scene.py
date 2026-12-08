from pathlib import Path
import sys
import unittest

import numpy as np
from PIL import Image

import forest_scene as f

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from project_temp import project_temporary_directory


def sample(seed):
    return Image.fromarray(np.random.default_rng(seed).integers(0, 256, f.PREVIEW[::-1], dtype=np.uint8))


class ForestDay00Tests(unittest.TestCase):
    def test_world_requires_ordered_post_click_log(self):
        def log(*lines):
            return "\n".join(lines)
        self.assertTrue(f.loaded_since_click(log(*f.LOAD_TRACE)))
        self.assertFalse(f.loaded_since_click(log(*f.LOAD_TRACE[1:])))
        self.assertFalse(f.loaded_since_click(log(*f.LOAD_TRACE[:-1])))
        self.assertFalse(f.loaded_since_click(log(*f.LOAD_TRACE[3:], *f.LOAD_TRACE[:3])))
        self.assertFalse(f.loaded_since_click(log(*f.LOAD_TRACE[:-1], f.LOAD_TRACE[0], f.LOAD_TRACE[-1])))

    def test_main_bar_cannot_match_the_single_player_submenu(self):
        refs = {name: sample(i) for i, name in enumerate(f.REGIONS)}
        seen = refs["main"].copy()
        for box, _ in f.REGIONS["single"]:
            seen.paste(refs["single"].crop(box), box)
        self.assertFalse(f.observe_stage("main", seen, refs)[0])
        self.assertTrue(f.observe_stage("single", seen, refs)[0])

    def test_proven_three_clicks_and_final_visual_plus_log(self):
        refs = {name: sample(i) for i, name in enumerate(f.REGIONS)}
        frames = iter(stage for stage in refs for _ in range(2))
        result = []
        receipt = f.navigate(refs, lambda: refs[next(frames)].copy(),
                             lambda state, x, y: result.append((state, x, y)),
                             lambda state, frame, scores: result.append(state),
                             lambda: True, 90., tick=lambda: 0., sleep=lambda _: None)
        self.assertIsNone(next(frames, None))
        self.assertEqual(receipt["scene"], "day-00")
        self.assertEqual(result, ["main", ("main", 568, 1966), "single", ("single", 576, 1620),
                                  "saves", ("saves", 1421, 568), "world"])

    def test_wrong_scene_times_out_without_input(self):
        now, clicks = [0.], []
        refs = {name: sample(i) for i, name in enumerate(f.REGIONS)}
        with self.assertRaisesRegex(TimeoutError, "main state"):
            f.navigate(refs, lambda: refs["world"].copy(), lambda *args: clicks.append(args),
                       self.fail, self.fail, .5, tick=lambda: now[0],
                       sleep=lambda s: now.__setitem__(0, now[0]+s))
        self.assertFalse(clicks)

    def test_verified_save_requires_exact_unique_marker_and_existing_archive(self):
        with project_temporary_directory() as temporary:
            root = Path(temporary)
            slot = root / "account" / "SinglePlayer" / "save-10"
            slot.mkdir(parents=True)
            wanted = (slot / f.MARKER, slot / "SaveData.zip", slot / "SaveDataThumbnail.png")
            for p in wanted:
                p.touch()
            self.assertEqual(f.save_inputs(root), wanted)
            changed = slot.parent / "another-save"
            changed.mkdir()
            (changed / f.MARKER).touch()
            with self.assertRaisesRegex(ValueError, "unique"):
                f.save_inputs(root)


if __name__ == "__main__":
    unittest.main()
