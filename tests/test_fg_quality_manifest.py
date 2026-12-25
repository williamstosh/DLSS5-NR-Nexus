import sys
import unittest
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
from fg_quality_manifest import validate_manifest, select_uniform_groups, group_keys


def manifest(frames=11, factor=3):
    return [{"left":str(l),"right":str(l+factor),"target":str(l+j),"phase":f"{j/factor:.6f}"}
            for l in range(0,((frames-1)//factor)*factor,factor)
            for j in range(1,factor)]


class ManifestTests(unittest.TestCase):
    def test_complete_all_factors_and_partial_tail(self):
        for factor in range(2,7):
            rows=manifest(31,factor)
            groups=validate_manifest(rows,31,factor,len(rows))
            self.assertEqual(len(groups),30//factor)
            self.assertEqual(len(group_keys(groups)),len(rows))
        self.assertEqual(len(validate_manifest(manifest(),11,3)),3)

    def test_missing_entire_first_middle_last_group(self):
        rows=manifest()
        for start in (0,2,4):
            with self.subTest(start=start), self.assertRaises(ValueError):
                validate_manifest(rows[:start]+rows[start+2:],11,3)

    def test_missing_phase_duplicate_order_overlap_and_wrong_factor(self):
        rows=manifest()
        for bad in (rows[:-1], rows[:2]+rows[:2]+rows[4:],
                    rows[1:2]+rows[:1]+rows[2:],
                    rows[2:4]+rows[:2]+rows[4:],
                    [{**rows[0],"right":"4"}]+rows[1:]):
            with self.assertRaises(ValueError):
                validate_manifest(bad,11,3)
        with self.assertRaises(ValueError):
            validate_manifest(rows,11,2)
        with self.assertRaises(ValueError):
            validate_manifest(rows,11,3,len(rows)-1)

    def test_wrong_nan_inf_phase(self):
        for phase in ("0.5","nan","inf","0.333335",""):
            rows=manifest()
            rows[0]["phase"]=phase
            with self.subTest(phase=phase), self.assertRaises(ValueError):
                validate_manifest(rows,11,3)

    def test_timestamps_after_coverage(self):
        class MemoryCSV:
            def open(self,**kwargs):
                from io import StringIO
                return StringIO("index,qpc\n"+"".join(
                    f"{i},{1000*i+(250 if i>=4 else 0)}\n" for i in range(11)))
        groups=validate_manifest(manifest(),11,3)
        accepted,excluded=select_uniform_groups(groups,11,MemoryCSV(),.15)
        self.assertEqual([pair for pair,_ in accepted],[(0,3),(6,9)])
        self.assertEqual(excluded,[{"left":3,"right":6,"intervals_qpc":[1250,1000,1000]}])

if __name__=="__main__":
    unittest.main()
