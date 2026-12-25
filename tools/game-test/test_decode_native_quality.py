"""Focused tests for the offline native-quality ETL reduction."""
import importlib.util
from pathlib import Path
import tempfile
import unittest

MODULE = Path(__file__).with_name("decode-native-quality.py")
SPEC = importlib.util.spec_from_file_location("decode_native_quality", MODULE)
decoder = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(decoder)


def app_events():
    # Application DXGI bracket belongs to a different thread than the target
    # kernel submit. The physical proof is still the PID/HWND/submit chain.
    return [
        dict(id=42, tid=8, qpc=5, properties=dict(Flags=0, pIDXGISwapChain=91)),
        dict(id=43, tid=8, qpc=18, properties=dict(Result=0)),
    ]


class NativeQuality(unittest.TestCase):
    def test_native_worker_and_app_receipts_are_distinct(self):
        frames, counts = decoder.associate(
            {7: [(10, 1), (40, 2)]},
            {7: [(12, 99, 0, 0, 0), (42, 99, 0, 0, 0)]},
            {(1, 0): [(20, 382)], (2, 0): [(50, 273)]},
            app_events(), 99)
        self.assertEqual([z["screen"] for z in frames], [20, 50])
        self.assertEqual([z["screen_basis"] for z in frames], ["sync_dpc", "sync_dpc"])
        self.assertEqual(counts["successful_dxgi_calls"], 1)
        self.assertEqual(counts["dxgi_bracketed"], 0)

    def test_mmio_not_promoted_to_a_later_sync(self):
        frames, counts = decoder.associate(
            {7: [(10, 1), (40, 2)]},
            {7: [(12, 99, 0, 0, 0), (42, 99, 0, 0, 0)]},
            {(1, 0): [(20, 259), (25, 382)], (2, 0): [(50, 273)]},
            app_events(), 99)
        self.assertEqual(frames[0]["screen"], 20)
        self.assertEqual(frames[0]["screen_basis"], "unknown")
        self.assertIsNone(frames[0]["screen_corrected"])
        self.assertEqual(counts["sync_dpc"], 1)

    def test_ambiguous_duplicate_submit_not_counted(self):
        frames, counts = decoder.associate(
            {7: [(10, 1), (40, 1), (70, 2)]},
            {7: [(12, 99, 0, 0, 0), (42, 99, 0, 0, 0), (72, 99, 0, 0, 0)]},
            {(1, 0): [(50, 273)], (2, 0): [(80, 382)]},
            app_events(), 99)
        self.assertEqual([z["submit"] for z in frames], [2])
        self.assertEqual(counts["duplicate_submit"], 2)

    def test_feature_marker_invalidates_native_only_trace(self):
        # The reader emits every feature marker identity in native-quality
        # mode. A trace with such an event must not be promoted as native.
        root = decoder.ROOT
        with tempfile.TemporaryDirectory(dir=root / "tmp", prefix="test-native-decode-") as directory:
            path = Path(directory) / "fixture.xml"
            path.write_text('''<Events xmlns="http://schemas.microsoft.com/win/2004/08/events/event">
<Event><System><Provider Guid="{9e814aad-3204-11d2-9a82-006008a86939}"/><EventID>0</EventID><Opcode>0</Opcode>
<TimeCreated RawTime="1"/><Execution ProcessID="0" ThreadID="0"/></System>
<EventData><Data Name="PerfFreq">10000000</Data><Data Name="EventsLost">0</Data><Data Name="BuffersLost">0</Data></EventData></Event>
<Event><System><Provider Guid="{c00e8f13-a380-4f1c-b763-765f852b4e1f}"/><EventID>0</EventID><Opcode>0</Opcode>
<TimeCreated RawTime="20"/><Execution ProcessID="123" ThreadID="7"/></System><RenderingInfo><Task>FrayxelSourceBatch</Task></RenderingInfo>
<EventData/></Event></Events>''', encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "nonnative feature markers"):
                decoder.parse_trace(path, 123, 10_000_000)


if __name__ == "__main__":
    unittest.main()
