"""Synthetic PCL, host, DXGI and corrected display events. No GPU or game required."""

import json
import unittest

from reflex_timing import analyze


def trace(count=3, token=41, offset=0):
    def marker(code, qpc, tid=7, **fields):
        return dict(pid=123, tid=tid, name="PCLStatsEventV3" if code == 22 else "PCLStatsEvent",
                    qpc=offset + qpc, properties=dict(FrameID=token, Marker=code, **fields))

    pcl = [dict(pid=123, tid=4, qpc=offset + 1, name="PCLStatsInput", properties={"MsgId": 42}),
           marker(8, 4, 5), marker(0, 5, 5), marker(1, 6, 5), marker(2, 7, 6),
           marker(3, 8, 6), marker(4, 9, 6), marker(5, 12, 6), marker(9, 10), marker(22, 11, Value=count)]
    frames = []
    for i in range(count):
        q = 13 + i * 6
        pcl.extend([marker(11, q), marker(12, q + 4)])
        frames.append(dict(tid=7, swapchain=24, native=offset + q + 2, dxgi_start=offset + q + 1,
                           dxgi_end=offset + q + 3, screen_corrected=offset + 24 + i * 10,
                           screen_basis="nvidia_flip_request"))
    pcl.append(marker(10, q + 5))
    host = dict(pid=123, tid=6, name="StandaloneXeFGStreamline", qpc=offset + 13,
                properties=dict(Token=token, Epoch=2, Sequence=token + 9, EarlyReflex=1,
                                SleepBeginQpc=offset + 2, SleepEndQpc=offset + 4,
                                SubmitStartQpc=offset + 7, ProxyPresentBeginQpc=offset + 9,
                                ProxyPresentEndQpc=offset + 12))
    return frames, [host], pcl


def dual_trace():
    frames, hosts, pcl = trace()
    host = hosts[0]
    host["properties"].update(Confirmed=1, Reported=3, Result=0, Stage="present")
    # A game echo between the routed input and its private marker must not
    # consume the private input, even if the game reuses its numeric token.
    pcl.append(dict(pcl[0], qpc=2))
    pcl.append(dict(pcl[1], tid=9, properties=dict(FrameID=61, Marker=8)))
    pcl[0].update(tid=8, properties=dict(IdThread=22))
    pcl[1]["qpc"], pcl[2]["qpc"] = 5, 4
    removed = dict(pid=123, tid=9, name="StreamlineWindowInput", qpc=3,
                   properties=dict(Message=0, PingThread=22, Epoch=2, PingSource=50))
    receipt = dict(pid=123, tid=5, name="StreamlineLatencyPing", qpc=6,
                   properties=dict(Token=41, Epoch=2, Sequence=50, Result=0))
    return frames, [host, receipt, removed], pcl


CARRIER = dict(source_pid=456, source_window=56, output_pid=123, output_window=78, generation=3, display_epoch=4)


def carrier_trace():
    frames, events, pcl = dual_trace()
    events[2] = dict(pid=123, tid=5, name="StreamlineCarrierPing", qpc=4,
                     properties=dict(PingThread=22, Ticket=811, Epoch=2, Sequence=50, SourcePid=456,
                                     SourceWindow=56, OutputWindow=78, Generation=3, DisplayEpoch=4,
                                     SourceSequence=150, ForwardQpc=2, SourceQpc=3))
    return frames, events, pcl[:-2]


def unbatched(count=1, reported=2, token=42, offset=0):
    frames, events, pcl = trace(count, token, offset)
    events[0]["properties"].update(Confirmed=1, Reported=reported, Result=0, Stage="present")
    for frame in frames:
        for code, qpc, fields in ((42, frame["dxgi_start"], dict(pIDXGISwapChain=24, Flags=512)),
                                  (43, frame["dxgi_end"], dict(Result=0))):
            events.append(dict(pid=123, tid=7, provider="DXGI", name="Present", id=code,
                               qpc=qpc, properties=fields))
    return frames, events, [e for e in pcl if e["properties"].get("Marker") != 22]


PERIODS = [dict(name="turn", start=1, end=100)]


class TimingTests(unittest.TestCase):
    def test_unbatched_short_output_does_not_bridge_neighboring_batches(self):
        for actual, reported in ((1, 2), (2, 3), (1, 3)):
            with self.subTest(actual=actual, reported=reported):
                rows = [a + b + c for a, b, c in zip(trace(), unbatched(actual, reported, offset=50),
                                                      trace(token=43, offset=100))]
                periods = [dict(name="all", start=0, end=180), dict(name="before", start=0, end=60),
                           dict(name="middle", start=60, end=61), dict(name="after", start=61, end=180)]
                result = analyze(*(x[::-1] for x in rows), periods, 1000)
                json.dumps(result, allow_nan=False)
                self.assertEqual(result["counts"]["unbatched_oob_tokens"], 1)
                self.assertEqual([g["token"] for g in result["groups"]], [41, 43])
                self.assertEqual([s["token"] for s in result["samples"]], [41, 43])
                gap, = result["unbatched_oob"]
                self.assertEqual((gap["token"], gap["tid"], gap["start_qpc"], gap["status"]), (42, 7, 60, "displayed"))
                self.assertEqual((gap["reported"], gap["submitted"], gap["short"]), (reported, actual, True))
                self.assertEqual(gap["screens"], [74 + i * 10 for i in range(actual)])
                windows = result["periods"]
                for name in ("all", "middle"):
                    self.assertEqual(windows[name]["unbatched_oob_tokens"], [42])
                    self.assertFalse(windows[name]["group_coverage_complete"])
                    self.assertIsNone(windows[name]["base"]["fps"])
                    self.assertIsNone(windows[name]["base"]["one_percent_low"])
                for name in ("before", "after"):
                    self.assertEqual(windows[name]["unbatched_oob_tokens"], [])
                    self.assertTrue(windows[name]["group_coverage_complete"])
                self.assertEqual((windows["all"]["batches"], windows["all"]["groups"]), (2, 2))
                self.assertIsNotNone(windows["all"]["display"]["fps"])

    def test_unbatched_physical_submission_and_display_are_separate(self):
        frames, events, pcl = unbatched(2, 3)
        for evidence in (frames[:1], [frames[0], dict(frames[1], screen_corrected=21)],
                         [frames[0], dict(frames[1], screen_basis="unknown")]):
            gap, = analyze(evidence, events, pcl, PERIODS, 1000)["unbatched_oob"]
            self.assertEqual((gap["status"], gap["submitted"], gap["short"]), ("submitted", 2, True))
            self.assertIsNone(gap["screens"])
        for hosts in (events[1:], events + [events[0]]):
            gap, = analyze(frames, hosts, pcl, PERIODS, 1000)["unbatched_oob"]
            self.assertEqual((gap["status"], gap["submitted"]), ("displayed", 2))
            self.assertIsNone(gap["reported"])
            self.assertIsNone(gap["short"])

    def test_unbatched_rejects_capture_edges_foreign_or_reused_presents(self):
        frames, events, pcl = unbatched()
        for bad in (pcl[:-1], [e for e in pcl if e["properties"].get("Marker") != 9], pcl[:-2] + pcl[-1:],
                    pcl + [pcl[-1]], pcl[:-1] + [dict(pcl[-1], tid=4)]):
            gap, = analyze(frames, events, bad, PERIODS, 1000)["unbatched_oob"]
            self.assertEqual(gap["status"], "incomplete")
            self.assertIsNone(gap["submitted"])
        for bad in (events[:1], events + events[1:], events[:-1], [events[0], dict(events[1], tid=6), events[2]],
                    [events[0], dict(events[1], qpc=12), events[2]],
                    [events[0], dict(events[1], properties=dict(pIDXGISwapChain=24, Flags=1)), events[2]],
                    [events[0], dict(events[1], properties=dict(pIDXGISwapChain=25)), events[2]],
                    events[:-1] + [dict(events[-1], properties=dict(Result=1))]):
            gap, = analyze(frames, bad, pcl, PERIODS, 1000)["unbatched_oob"]
            self.assertEqual(gap["status"], "unmatched")
            self.assertIsNone(gap["short"])
        other = trace(1)[2]
        mixed = analyze(frames, events, pcl + other, PERIODS, 1000)
        self.assertEqual([g["token"] for g in mixed["groups"]], [41])
        self.assertEqual(mixed["unbatched_oob"][0]["status"], "unmatched")
        with self.assertRaises(ValueError):
            analyze(frames, [events[0], dict(events[1], pid=456), events[2]], pcl, PERIODS, 1000)

    def test_multiple_rates_and_threads_with_overlapping_present(self):
        for count in range(2, 7):
            with self.subTest(count=count):
                frames, hosts, pcl = trace(count)
                result = analyze(frames[::-1], hosts, pcl[::-1], PERIODS, 1000, multiplier=count)
                json.dumps(result, allow_nan=False)
                self.assertEqual(result["rejected"], {})
                window = result["periods"]["turn"]
                self.assertEqual(window["input_to_ping"]["mean_ms"], 3)
                self.assertEqual(window["input_to_outputs"][str(count)][0]["p50_ms"], 23)
                self.assertEqual(window["input_to_base"]["mean_ms"], 23 + 10 * (count - 1))
                self.assertEqual(window["simulation_to_base"]["mean_ms"], 19 + 10 * (count - 1))
                self.assertEqual(window["sleep"]["p95_ms"], 2)
                self.assertEqual(window["proxy_present"]["mean_ms"], 3)
                self.assertEqual(window["oob_submit"]["n"], 1)
                self.assertEqual(window["display"]["fps"], 100)
                self.assertIsNone(window["base"]["fps"])

    def test_no_ping_retains_output_and_does_not_fake_zero(self):
        frames, _, pcl = trace()
        window = analyze(frames, [], pcl[:1] + pcl[2:], PERIODS, 1000)["periods"]["turn"]
        self.assertEqual((window["groups"], window["inputs"], window["pings"]), (1, 1, 0))
        self.assertEqual(window["input_to_base"]["n"], 0)
        self.assertIsNone(window["input_to_base"]["mean_ms"])
        self.assertIsNone(window["sleep"]["mean_ms"])
        self.assertEqual(window["simulation_to_base"]["n"], 1)

    def test_independent_present_start_requires_the_exact_pcl_phase(self):
        frames, events, pcl = trace()
        frames[0].update(native=13, dxgi_start=15)
        self.assertEqual(analyze(frames, events, pcl, PERIODS, 1000)["groups"], [])
        for key in ((42, 1, 3), (41, 2, 3), (41, 1, 4)):
            frames[0]["pcl_phase"] = key
            self.assertEqual(analyze(frames, events, pcl, PERIODS, 1000)["groups"], [])
        frames[0]["pcl_phase"] = (41, 1, 3)
        self.assertEqual(len(analyze(frames, events, pcl, PERIODS, 1000)["groups"]), 1)
        for change in (dict(native=12), dict(dxgi_start=12), dict(dxgi_end=18), dict(native=16)):
            bad = [dict(frames[0], **change), *frames[1:]]
            self.assertEqual(analyze(bad, events, pcl, PERIODS, 1000)["groups"], [])

    def test_ping_and_batch_window_boundaries_are_independent(self):
        first = trace()
        second = trace(token=42, offset=30)
        rows = [a + b for a, b in zip(first, second)]
        periods = [dict(name="ping", start=4, end=11), dict(name="output", start=11, end=60)]
        windows = analyze(*rows, periods, 2000)["periods"]
        self.assertEqual(windows["ping"]["linked"], 1)
        self.assertEqual(windows["ping"]["groups"], 0)
        self.assertEqual(windows["ping"]["input_to_base"]["mean_ms"], 21.5)
        self.assertEqual(windows["output"]["groups"], 2)
        self.assertAlmostEqual(windows["output"]["base"]["fps"], 2000 / 30)

    def test_refuse_ambiguous_input_ping_and_wrong_token(self):
        frames, hosts, pcl = trace()
        for evidence in ([pcl[0]] + pcl, pcl + [pcl[1]], pcl[1:]):
            result = analyze(frames, hosts, evidence, PERIODS, 1000)
            self.assertEqual(result["samples"], [])
            self.assertEqual(result["counts"]["groups"], 1)
        pcl[1]["properties"]["FrameID"] += 1
        self.assertEqual(analyze(frames, hosts, pcl, PERIODS, 1000)["samples"], [])

    def test_refuse_ambiguous_native_output_and_unknown_or_reversed_scan(self):
        for failure in ("duplicate", "unbounded", "uncorrected", "inverted", "other_chain", "thread", "count"):
            with self.subTest(failure=failure):
                frames, hosts, pcl = trace()
                if failure == "duplicate":
                    frames.append(frames[0])
                elif failure == "unbounded":
                    frames[0]["dxgi_end"] = None
                elif failure == "uncorrected":
                    frames[0]["screen_basis"] = "unknown"
                elif failure == "inverted":
                    frames[1]["screen_corrected"] = 22
                elif failure == "other_chain":
                    frames[1]["swapchain"] += 1
                elif failure == "thread":
                    pcl[-2]["tid"] = 99
                elif failure == "count":
                    pcl[9]["properties"]["Value"] = 2
                result = analyze(frames, hosts, pcl, PERIODS, 1000)
                self.assertEqual(result["groups"], [])
                self.assertEqual(result["samples"], [])
                if failure in ("uncorrected", "inverted"):
                    self.assertIsNone(result["periods"]["turn"]["display"]["fps"])

    def test_one_output_cannot_serve_two_tokens(self):
        frames, hosts, pcl = trace()
        other = trace(token=42)[2]
        result = analyze(frames, hosts, pcl + other, PERIODS, 1000)
        self.assertEqual(result["rejected"]["reused_output"], 2)
        self.assertEqual(result["groups"], [])

    def test_overlapping_streamline_sessions_have_no_unambiguous_sender(self):
        frames, hosts, pcl = trace()
        pcl.append(dict(pcl[0], tid=99, qpc=55))
        result = analyze(frames, hosts, pcl, PERIODS, 1000)
        self.assertEqual(result["rejected"], dict(multiple_input_senders=1))
        self.assertEqual((result["counts"]["groups"], result["counts"]["linked"]), (1, 0))

    def test_only_proven_thread_delivery_links_in_dual_session(self):
        frames, events, pcl = dual_trace()
        result = analyze(frames, events, pcl[::-1], PERIODS, 1000)
        window = result["periods"]["turn"]
        self.assertEqual((window["inputs"], window["pings"], window["linked"]), (2, 2, 1))
        self.assertEqual(result["rejected"], {"multiple_input_senders": 1})
        sample, = result["samples"]
        self.assertEqual((sample["token"], sample["input_qpc"], sample["removed_qpc"], sample["ping_qpc"]),
                         (41, 1, 3, 5))
        self.assertEqual(sample["ping_thread"], 22)
        self.assertEqual(sample["input_to_outputs"], [23, 33, 43])
        self.assertEqual(analyze(frames, [], pcl, PERIODS, 1000)["samples"], [])

    def test_carrier_binds_game_capture_to_private_marker_and_complete_output(self):
        frames, events, pcl = carrier_trace()
        result = analyze(frames, events[::-1], pcl[::-1], PERIODS, 1000, carrier=CARRIER)
        sample, = result["samples"]
        self.assertEqual(sample["carrier"], CARRIER)
        self.assertEqual((sample["ticket"], sample["source_sequence"], sample["token"]), (811, 150, 41))
        self.assertEqual((sample["input_qpc"], sample["forward_qpc"], sample["source_qpc"], sample["ping_qpc"]),
                         (1, 2, 3, 5))
        self.assertEqual(sample["input_to_base"], 43)
        self.assertNotIn("removed_qpc", sample)
        self.assertNotIn("intervening_game_inputs", sample)
        incomplete = analyze(frames[:-1], events, pcl, PERIODS, 1000, carrier=CARRIER)
        self.assertEqual(incomplete["samples"], [])
        self.assertEqual(incomplete["rejected_probes"], [dict(token=41, ping_qpc=5, reason="incomplete_carrier_output")])
        warmup = analyze(frames, events, [e for e in pcl if e["properties"].get("Marker") != 22],
                         PERIODS, 1000, carrier=CARRIER)
        self.assertEqual(warmup["rejected_probes"], [dict(token=41, ping_qpc=5, reason="no_carrier_batch")])

    def test_carrier_rejects_unverified_identity_lost_receipt_and_wrong_source(self):
        frames, events, pcl = carrier_trace()
        for identity in [None, {}] + [dict(CARRIER, **{k: v + 1}) for k, v in CARRIER.items()]:
            with self.subTest(identity=identity):
                result = analyze(frames, events, pcl, PERIODS, 1000, carrier=identity)
                self.assertEqual(result["rejected"], {"unverified_carrier_input": 1})
                self.assertEqual((result["counts"]["linked"], result["counts"]["groups"]), (0, 1))
        host, echo, receipt = events
        for bad in ([echo, receipt], [host, echo], [host, receipt], events + [receipt], events + [echo],
                    [host, echo, dict(receipt, tid=7)], [host, echo, dict(receipt, qpc=3)], dual_trace()[1]):
            with self.subTest(evidence=bad):
                self.assertEqual(analyze(frames, bad, pcl, PERIODS, 1000, carrier=CARRIER)["samples"], [])
        for index, key, value in ((0, "Confirmed", 0), (0, "Reported", 2), (1, "Result", 1),
                                  (2, "Epoch", 3), (2, "Sequence", 51), (2, "PingThread", 23), (2, "Ticket", 0),
                                  (2, "SourceSequence", 0), (2, "SourceQpc", 2), (2, "SourceQpc", 5),
                                  (2, "ForwardQpc", 0), (2, "ForwardQpc", 3)):
            with self.subTest(field=key, value=value):
                frames, events, pcl = carrier_trace()
                events[index]["properties"][key] = value
                self.assertEqual(analyze(frames, events, pcl, PERIODS, 1000, carrier=CARRIER)["samples"], [])

    def test_carrier_rejects_duplicate_tickets_or_replayed_game_frames(self):
        for field in ("Ticket", "SourceSequence"):
            with self.subTest(duplicate=field):
                frames, events, pcl = carrier_trace()
                duplicate = dict(events[2], qpc=35, properties=dict(Ticket=910, SourceSequence=208, Generation=3))
                duplicate["properties"][field] = events[2]["properties"][field]
                result = analyze(frames, events + [duplicate], pcl, PERIODS, 1000, carrier=CARRIER)
                self.assertEqual(result["samples"], [])

    def test_intervening_game_send_never_changes_the_private_probe(self):
        frames, events, pcl = dual_trace()
        for times, count, delta in [([2], 1, .5), ([1, 5], 0, None), ([2, 4], 2, None)]:
            evidence = pcl[:-2] + [pcl[-1]] + [dict(pcl[-2], qpc=q) for q in times]
            result = analyze(frames, events, evidence, PERIODS, 2000)
            sample, = result["samples"]
            self.assertEqual((sample["intervening_game_inputs"], sample["game_input_delta_ms"]), (count, delta))
            self.assertEqual((sample["input_qpc"], sample["input_to_base"], result["counts"]["linked"]), (1, 21.5, 1))
        single, = analyze(*trace(), PERIODS, 2000)["samples"]
        self.assertNotIn("intervening_game_inputs", single)
        self.assertNotIn("game_input_delta_ms", single)

    def test_routed_input_must_match_thread_removal_echo_and_confirmed_source(self):
        for index, field, bad in ((2, "Message", 42), (2, "PingThread", 23), (2, "Epoch", 1),
                                  (2, "PingSource", 51), (1, "Result", 1), (1, "Token", 61),
                                  (1, "Sequence", 51), (1, "Epoch", 1), (0, "Confirmed", 0),
                                  (0, "Result", -1), (0, "Reported", 2)):
            with self.subTest(index=index, field=field):
                frames, events, pcl = dual_trace()
                events[index]["properties"][field] = bad
                self.assertEqual(analyze(frames, events, pcl, PERIODS, 1000)["samples"], [])
        frames, events, pcl = dual_trace()
        host, echo, removed = events
        for evidence in ([host, echo], [host, removed], [echo, removed],
                         [host, echo, dict(removed, qpc=1)], [host, echo, dict(removed, qpc=5)],
                         [host, removed, dict(echo, tid=9)], [host, removed, dict(echo, qpc=4)],
                         [host, removed, dict(echo, qpc=7)], events + [removed], events + [echo], events + [host]):
            with self.subTest(events=evidence):
                self.assertEqual(analyze(frames, evidence, pcl, PERIODS, 1000)["samples"], [])
        with self.assertRaises(ValueError):
            analyze(frames, [host, echo, dict(removed, pid=456)], pcl, PERIODS, 1000)

    def test_routed_input_rejects_crowded_queue_or_duplicate_token(self):
        frames, events, pcl = dual_trace()
        for extra in (dict(pcl[0], qpc=2), dict(pcl[0], tid=17), dict(pcl[0], properties={"IdThread": 33}),
                      dict(pcl[1], tid=9), dict(pcl[2], tid=9)):
            with self.subTest(extra=extra):
                self.assertEqual(analyze(frames, events, pcl + [extra], PERIODS, 1000)["samples"], [])

    def test_missing_or_mixed_stage_does_not_invalidate_other_evidence(self):
        frames, hosts, pcl = trace()
        pcl[3]["qpc"] = 3
        result = analyze(frames, hosts + hosts, pcl, PERIODS, 1000)
        window = result["periods"]["turn"]
        self.assertEqual(window["linked"], 1)
        self.assertEqual(window["simulation"]["n"], 0)
        self.assertEqual(window["sleep"]["n"], 0)
        self.assertEqual(result["rejected"], dict(ambiguous_host=1, reversed_stages=1))
        hosts[0]["pid"] += 1
        with self.assertRaises(ValueError):
            analyze(frames, hosts, pcl, PERIODS, 1000)


if __name__ == "__main__":
    unittest.main()
