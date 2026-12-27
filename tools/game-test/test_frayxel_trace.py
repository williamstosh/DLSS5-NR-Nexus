"""Synthetic DEV event checks. No ETW session, DLL loading or graphics device."""
import unittest

import frayxel_trace as fx


def event(name, qpc, **fields):
    return dict(name=name, qpc=qpc, pid=42, provider="nexus", properties=fields)


def batch(producer=7, seq=11, frame=5, stamp=120, hud=1, *, native=False):
    source = dict(Producer=producer, Epoch=3, Sequence=seq)
    key = dict(source, FrameId=frame, RequestedPhases=2, ValidMask=3, Quality=0)
    record = event("FrayxelSourceBatch", stamp+1, **key, SdkResult=0, SdkVersion=0x00080004, SdkCaps=fx.HUD_CAP,
                   HudRequested=hud, HudSupported=1, HudApplied=hud, Reset=0, SeparatedUi=0,
                   PreviousId=frame-1, ExpectedPrevious=frame-1, CurrentId=frame)
    retire = event("FrayxelGpuBatch", stamp+60, **key, Accepted=1, RecordQpc=stamp,
                   GpuBegin=1030, GpuEnd=1040, Frequency=1000)
    if native:
        owner = event("FrayxelNativeGroup", stamp+2, **source, FrameId=123456, RequestedPhases=2, SubmittedPhases=2,
                      Generated=1, Accepted=1, HistoryAccepted=1, Reset=0, SeparatedGameUi=1)
    else:
        owner = event("StandaloneXeFGStreamline", stamp+2, Epoch=3, Sequence=seq, Token=seq+100,
                      RequestedPhases=2, Reported=3, Confirmed=1, NativeDLSSG=0, ColorOnly=1, OnDemand=1, Result=0)
    return [record, owner, retire]


def analyze(events, **options):
    return fx.analyze(events, pid=42, provider="nexus", start=100, end=200, **options)


class FrayxelTrace(unittest.TestCase):
    def test_sdk_default_and_late_retirement_are_not_setter_calls(self):
        frames = batch(stamp=190)
        marker = dict(epoch=3, sequence=11, token=111, screens=[193, 195, 197])
        report = analyze(frames, display_groups=[marker])
        self.assertFalse(report["setter_calls"])
        self.assertEqual(report["verified_groups"], 1)
        state, = report["states"]
        self.assertEqual((state["requested"], state["supported"], state["applied"]), (1, True, 1))
        self.assertEqual((state["gpu_accepted"], state["standalone_groups"], state["display_groups"]), (1, 1, 1))
        self.assertEqual(state["first_group_qpc"], 190)
        self.assertEqual(analyze(batch(stamp=99))["states"], [])
        for receipts in ([marker, marker], [dict(marker, sequence=7)], [dict(marker, token=811)],
                         [dict(marker, screens=[197])], [dict(token=111, screens=[197])]):
            self.assertEqual(analyze(frames, display_groups=receipts)["states"][0]["display_groups"], 0)

    def test_no_feature_old_sdk_missing_export_and_unknown_fields(self):
        self.assertFalse(analyze([])["available"])
        self.assertFalse(analyze(batch()[1:])["available"])
        for patch in (dict(SdkCaps=0), dict(HudSupported=0, HudApplied=-1), dict(HudSupported=None)):
            records = batch()
            records[0]["properties"].update(patch)
            report = analyze(records)
            self.assertFalse(report["available"])
            self.assertIsNone(report["states"][0]["applied"])
        records = batch()
        records[0]["properties"].update(HudApplied=0, SeparatedUi=1)
        self.assertFalse(analyze(records)["available"])

    def test_version_scopes_historical_hud_bit(self):
        for version, caps, expected in ((0x00080003, fx.HUD_CAP_083, True),
                                        (0x00080004, fx.HUD_CAP_083, False),
                                        (0x00080004, fx.HUD_CAP_083 | fx.HUD_CAP, True)):
            records = batch()
            records[0]["properties"].update(SdkVersion=version, SdkCaps=caps)
            self.assertEqual(analyze(records)["states"][0]["supported"], expected)

    def test_refuse_incomplete_or_cross_boundaries(self):
        for index, fields in (
                (0, dict(Reset=1)), (0, dict(RequestedPhases=0)), (0, dict(SdkResult=2)),
                (0, dict(SdkResult=1)), (0, dict(SdkResult=-2)), (0, dict(PreviousId=2)),
                (0, dict(CurrentId=10)), (0, dict(ValidMask=1)), (0, dict(Producer=0)),
                (1, dict(NativeDLSSG=1)), (1, dict(OnDemand=0)), (1, dict(Confirmed=0)),
                (1, dict(Reported=1)), (1, dict(Result=1)), (1, dict(Epoch=12)),
                (2, dict(Accepted=0)), (2, dict(Producer=8)), (2, dict(FrameId=9)),
                (2, dict(ValidMask=0)), (2, dict(RecordQpc=124)), (2, dict(Frequency=0)),
                (2, dict(GpuEnd=1030)), (2, dict(Quality=1))):
            with self.subTest(index=index, fields=fields):
                records = batch()
                records[index]["properties"].update(fields)
                self.assertFalse(analyze(records)["available"])
        for i in range(3):
            records = batch()
            self.assertFalse(analyze(records + [records[i]])["available"])
            self.assertFalse(analyze(records[:i] + records[i+1:])["available"])
            for wrong in (dict(pid=12), dict(provider="other")):
                changed = records.copy()
                changed[i] = dict(records[i], **wrong)
                self.assertFalse(analyze(changed)["available"])

    def test_native_game_id_is_not_the_sdk_serial(self):
        first = batch(native=True)
        second = batch(producer=15, native=True, hud=0)
        report = analyze(first + second)
        self.assertEqual([s["native_groups"] for s in report["states"]], [1, 1])
        self.assertEqual([s["applied"] for s in report["states"]], [1, 0])
        self.assertEqual(len({s["producer"] for s in report["states"]}), 2)
        first[1]["properties"].update(Generated=0)
        self.assertFalse(analyze(first)["available"])
        colliding = analyze(batch() + batch(producer=15)[::2])
        self.assertFalse(colliding["available"])

    def test_setter_failure_and_history_retry_remain_visible(self):
        failed = event("FrayxelHudApply", 111, Producer=7, Epoch=3, Sequence=11,
                       HudRequested=0, HudApplied=1, SdkResult=3)
        retried = event("FrayxelHudApply", 116, Producer=7, Epoch=3, Sequence=11,
                        HudRequested=0, HudApplied=0, SdkResult=0)
        history = batch(hud=0)[0]
        history["properties"].update(RequestedPhases=0, ValidMask=0, SdkResult=2)
        result = analyze([failed, retried, history])
        self.assertEqual([edit["applied"] for edit in result["setter_calls"]], [1, 0])
        self.assertEqual(result["excluded"], {"setter_rejected": 1, "history_or_reset": 1})
        self.assertFalse(result["available"])

    def test_hot_setting_requires_a_later_group_from_the_requested_model(self):
        toggle = dict(key=fx.HUD_KEY, runtime=dict(streamline=dict(installed_model=3)))
        edits = [dict(toggle, sent_qpc=122, receipt_qpc=125, value=0),
                 dict(toggle, sent_qpc=153, receipt_qpc=155, value=1)]
        # Retirements from the earlier graph can arrive during either new state.
        events = (batch(stamp=121) + batch(seq=12, frame=6, stamp=130, hud=0)
                  + batch(seq=13, frame=7, stamp=154) + batch(seq=14, frame=8, stamp=171))
        def observed(changes):
            return [e["observed_groups"] for e in analyze(events, hot_settings=changes)["hot_settings"]]
        self.assertEqual(observed(edits), [1, 1])
        self.assertEqual(observed([dict(edits[0], receipt_qpc=131), edits[1]]), [0, 1])
        self.assertEqual(observed([dict(e, runtime=dict(streamline=dict(installed_model=2))) for e in edits]), [0, 0])


if __name__ == "__main__":
    unittest.main()
