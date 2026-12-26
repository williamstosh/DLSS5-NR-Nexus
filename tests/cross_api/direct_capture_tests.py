"""CPU-only direct output attribution with synthetic NPM1 streams."""

from contextlib import ExitStack, contextmanager
from io import BytesIO, StringIO
import hashlib
import json
from pathlib import Path
import unittest
from unittest.mock import Mock, patch

import direct_capture as direct


def present(start, stamp, chain=4, hwnd=90, layer=0):
    return (f"NPM1 P {chain} {start} S 1 {hwnd} 0\n"
            f"NPM1 D {chain} {start} {stamp} B 0 2 H 3 {layer} {start}\n")


def reduce(extra="", tail=True):
    wire = ("NPM1 HELLO 1000 42\nNPM1 STATUS ready 0\n" + present(110, 115) + present(130, 135)
            + extra + (present(220, 225) if tail else "") + "NPM1 STATUS ended 0\n")
    with patch.object(Path, "open", side_effect=lambda **kw: StringIO(wire)), \
            patch.object(direct.trace.runner, "sha", return_value="synthetic"):
        return direct.physical(Path("synthetic.npm1"), dict(pid=42, hwnd=90), 1000, 100, 200)


class DirectSourceEvents(unittest.TestCase):
    notice = r"File 'D:\SDK test\模型/sl.common.dll' is signed by NVIDIA and the signature was verified."
    start = '{"event":"started","api":"dx12","bits":64,"pid":42,"hwnd":90,"hidden":0}'
    end = '{"event":"finished","api":"dx12","frames":42,"quit":0}'
    mode = '{"event":"display_mode","stage":"settled"}'

    @staticmethod
    def parse(*lines):
        with patch.object(Path, "open", return_value=StringIO("\r\n".join(lines))):
            return direct.source_events(Path("synthetic"))

    def test_sdk_messages_preserve_fixture_order(self):
        rows = [self.start, self.mode, self.mode.replace("settled", "before_exit"), self.end]
        self.assertEqual(self.parse(self.notice, *rows[:2], self.notice, *rows[2:], self.notice),
                         [json.loads(line) for line in rows])

    def test_no_other_text_or_corrupt_json_is_ignored(self):
        for bad in ("unknown", self.notice.replace("verified", "rejected"), self.notice + self.mode,
                    self.mode[:-1] + self.notice, self.mode[1:], self.mode[:-1], "[]", "null", "{}",
                    '{"event":"started","event":"display_mode"}', '{"event":"signal","qpc":NaN}',
                    '{"event":"abrupt"}', '{"event":false}'):
            with self.subTest(line=bad), self.assertRaisesRegex(ValueError, "line 2"):
                self.parse(self.start, bad, self.end)

    def test_single_complete_session(self):
        for lines in ((), (self.notice,), (self.start,), (self.end,), (self.end, self.start),
                      (self.mode, self.start, self.end), (self.start, self.end, self.mode),
                      (self.start, self.start, self.end), (self.start, self.end, self.end)):
            with self.subTest(lines=lines), self.assertRaisesRegex(ValueError, "single"):
                self.parse(*lines)

    def test_sdk_notices_do_not_mask_failed_fixture(self):
        plan = dict(route="direct", stage_only=False, arguments=["--api", "dx12"])
        for first, last in ((self.start, self.end.replace('"quit":0', '"quit":1')),
                            (self.start.replace('"hidden":0', '"hidden":1'), self.end),
                            (self.start.replace('"pid":42', '"pid":99'), self.end),
                            (self.start, self.end.replace('"frames":42', '"frames":0'))):
            log = StringIO("\n".join([first, self.notice, last, self.notice]))
            with self.subTest(first=first, last=last), patch.object(Path, "open", return_value=log), \
                    patch.object(Path, "read_text", return_value=""), \
                    patch.object(direct, "read", side_effect=[plan, dict(pid=42, hwnd=90)]), \
                    self.assertRaisesRegex(ValueError, "completed direct"):
                direct.analyze(Path("synthetic"))


class DirectOutput(unittest.TestCase):
    def test_waits_for_bound_same_chain_tail(self):
        child = Mock()
        child.poll.return_value = None
        for tail in (present(220, 225, hwnd=0), present(220, 225, chain=6), present(180, 185)):
            with self.subTest(tail=tail), patch.object(direct.trace, "check_windows"), \
                    patch.object(direct.time, "monotonic", side_effect=[0., 1.]), \
                    patch.object(direct.time, "sleep"), \
                    patch.object(Path, "open", return_value=BytesIO((present(110, 115) + tail).encode())), \
                    self.assertRaisesRegex(TimeoutError, "tail"):
                direct.wait_displays(Path("wire"), child, dict(hwnd=90), 1, 1., (100, 200))
        with patch.object(direct.trace, "check_windows") as check, \
                patch.object(Path, "open", return_value=BytesIO((present(110, 115) + present(220, 225)).encode())):
            direct.wait_displays(Path("wire"), child, dict(hwnd=90), 1, direct.time.monotonic() + 1., (100, 200))
            check.assert_called_once()

    def test_single_output(self):
        receipt = reduce(present(190, 205))
        self.assertEqual(receipt["chain"], 4)
        self.assertEqual(receipt["displayed"], 2)
        self.assertEqual(receipt["hardware"], 2)
        self.assertEqual(receipt["displayed_fps"], 20)
        self.assertEqual(receipt["present_modes"], {0: 2})

    def test_os_timestamp_is_not_a_hardware_receipt(self):
        receipt = reduce(present(155, 165).replace(" H ", " O ").replace("90 0\n", "90 5\n"))
        self.assertEqual(receipt["hardware_displayed_fps"], 20)
        self.assertEqual(receipt["displayed_fps"], 30)
        self.assertEqual(receipt["os_only"], 1)
        self.assertEqual(receipt["present_modes"], {0: 2, 5: 1})

    def test_ambiguous_output(self):
        for extra in (present(150, 155, chain=7), present(150, 155, chain=7, hwnd=28),
                      present(150, 155, hwnd=0), present(150, 155, layer=2), present(150, 135),
                      present(150, 148)):
            with self.subTest(packet=extra), self.assertRaises((ValueError, RuntimeError)):
                reduce(extra)

    def test_missing_tail(self):
        with self.assertRaisesRegex(ValueError, "beyond"):
            reduce(tail=False)

    def test_no_displayed_presents(self):
        wire = "NPM1 HELLO 1000 42\nNPM1 STATUS ready 0\nNPM1 STATUS ended 0\n"
        with patch.object(Path, "open", return_value=StringIO(wire)), self.assertRaises((ValueError, RuntimeError)):
            direct.physical(Path("synthetic.npm1"), dict(pid=42, hwnd=90), 1000, 100, 200)


class DirectVfgTrace(unittest.TestCase):
    def setUp(self):
        self.target = dict(pid=42, created=56, hwnd=90, path="source_app.exe")
        self.report = dict(self.target, frequency=1000, start_qpc=100, end_qpc=200, presentmon=dict(chain=4))
        self.receipt = dict(self.target, session="fixture", qpc_frequency=1000, stopped=True,
                            start_qpc=50, end_qpc=220, etl="work/vfg-display.etl", etl_sha256="abc")
        work = dict(pid=42, tid=2, qpc=151, fields=dict(WindowGeneration="3", InputFence="8",
                    InputFenceValue="12", Phase="1", FirstPhaseCalibration="true", OutputReadableQpc="150"))
        self.decoded = dict(valid=True, pid=42, qpc_frequency=1000, session="fixture", losses={}, dxgi=[],
                            work=[work], attempts=[self.attempt(198), self.attempt(85), self.attempt(110)])

    @staticmethod
    def attempt(start):
        return dict(pid=42, tid=3, qpc=start + 4, fields=dict(PhysicalSwapChain="4", WindowGeneration="3",
                    SourceEpoch="1", SourceSequence=str(start), PresentBeginQpc=str(start),
                    PresentEndQpc=str(start + 2), Phase="0", Multiplier="2", InputFence="8",
                    InputFenceValue="12" if start == 110 else "11", ProductPlayoutWaitUs="822"))

    def test_preheat_retained_and_exact_window(self):
        result = direct.vfg_timeline(self.decoded, self.receipt, self.report)
        self.assertEqual(result["identity"]["attempts_in_window"], 1)
        self.assertEqual(result["identity"]["base_with_work_in_window"], 1)
        attempts = result["vfg_timeline"]["attempts"]
        self.assertEqual([a["present_begin_qpc"] for a in attempts], [85, 110, 198])
        self.assertTrue(attempts[1]["worker_phases"][0]["FirstPhaseCalibration"])
        self.assertEqual(attempts[1]["playout"], {"ProductPlayoutWaitUs": "822"})
        self.assertIsNone(attempts[1]["displayed_qpc"])

    def test_incomplete_or_unrelated_evidence(self):
        for bad in (dict(pid=12), dict(session="other"), dict(qpc_frequency=1), dict(valid=False)):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                direct.vfg_timeline(dict(self.decoded, **bad), self.receipt, self.report)
        with self.assertRaisesRegex(ValueError, "physical chain"):
            direct.vfg_timeline(self.decoded, self.receipt, dict(self.report, presentmon=dict(chain=6)))
        with patch.object(direct.trace.runner, "sha", return_value="abc"), \
                patch.object(direct.trace.fg_timing, "run_vfg_export") as exporter:
            for bad in (dict(stopped=False), dict(created=99), dict(hwnd=55), dict(path="other.exe"),
                        dict(start_qpc=101), dict(end_qpc=199), dict(etl_sha256="wrong")):
                with self.subTest(bad=bad), self.assertRaises(ValueError):
                    direct.export_vfg(Path("work"), self.target, dict(self.receipt, **bad), self.report)
            exporter.assert_not_called()

    def test_only_dev_can_enable(self):
        plan = dict(route="direct", architecture="x64", dev=False, vfg_trace=True, stage_only=False,
                    capture_seconds=4, warmup_frames=30)
        lifetime = dict(status="Running", fixtureExecutable="source_app.exe")
        directory = direct.ROOT / "tmp/cross-api/pipeline/fixture"
        with patch.object(Path, "resolve", return_value=directory), \
                patch.object(direct, "read", side_effect=[plan, self.target, lifetime]), \
                self.assertRaisesRegex(ValueError, "DEV"):
            direct.inputs(directory, 42, 56)

    def test_stopped_trace_exports_bound_timeline_without_starting_another_monitor(self):
        with patch.object(Path, "is_file", return_value=True), \
                patch.object(direct.trace.runner, "sha", return_value="abc"), \
                patch.object(direct.trace, "register_private_scratch", return_value=Path("work/scratch")), \
                patch.object(direct.trace.fg_timing, "run_vfg_export", return_value=0) as exporter, \
                patch.object(direct.trace.fg_timing, "read_vfg_trace", return_value=self.decoded), \
                patch.object(direct, "write_json") as write:
            identity = direct.export_vfg(Path("work"), self.target, self.receipt, self.report)
        self.assertTrue(identity["verified"])
        self.assertEqual(exporter.call_count, 1)
        self.assertEqual(Path(exporter.call_args.args[0][0]).name, "read-vfg-etl.exe")
        self.assertEqual(exporter.call_args.args[0][2], "42")
        self.assertEqual(write.call_args.args[0], Path("vfg-timeline.json"))
        self.assertEqual(write.call_args.args[1]["identity"]["chain"], 4)

    def test_recovery_requires_confirmed_stop_before_release(self):
        directory = Path("fixture")
        work = directory / "capture/vfg"
        with patch.object(direct, "inputs", return_value=(dict(vfg_trace=True), 90)), \
                patch.object(Path, "resolve", return_value=work), patch.object(Path, "exists", return_value=True), \
                patch.object(direct.trace.vfg_capture, "ensure_trace_stopped", side_effect=RuntimeError("owner")) as stop, \
                patch.object(direct.trace, "recover_orphaned_work") as release:
            with self.assertRaisesRegex(RuntimeError, "owner"):
                direct.recover_vfg(directory, 42, 56)
            stop.assert_called_once_with(work, dict(pid=42, created=56, hwnd=90, path=str(directory / "source_app.exe")))
            release.assert_not_called()

    def test_warmup_failure_stops_each_owned_session(self):
        order = []

        @contextmanager
        def recording(name):
            order.append(name)
            try:
                yield Mock()
            finally:
                order.append("stop " + name)

        plan = dict(dev=True, vfg_trace=True, warmup_frames=30, capture_seconds=4, arguments=["--seconds", 10])
        with ExitStack() as mocks:
            for obj, name in ((Path, "mkdir"), (direct, "write_json"), (direct.trace, "initialize"),
                              (direct.trace, "check_windows"), (direct.trace, "register_disposable")):
                mocks.enter_context(patch.object(obj, name))
            mocks.enter_context(patch.object(Path, "exists", return_value=False))
            mocks.enter_context(patch.object(direct, "inputs", return_value=(plan, 90)))
            mocks.enter_context(patch.object(direct.trace, "clock", return_value=1000))
            mocks.enter_context(patch.object(direct.trace, "owner", return_value=self.target))
            mocks.enter_context(patch.object(direct.trace, "collector", return_value=recording("pm")))
            mocks.enter_context(patch.object(direct.trace.vfg_capture, "trace", return_value=recording("vfg")))
            mocks.enter_context(patch.object(direct, "wait_displays", side_effect=TimeoutError("warmup")))
            finish = mocks.enter_context(patch.object(direct.trace, "finish"))
            with self.assertRaisesRegex(TimeoutError, "warmup"):
                direct.collect(Path("fixture"), 42, 56)
            self.assertEqual(order, ["vfg", "pm", "stop pm", "stop vfg"])
            finish.assert_called_once_with(Path("fixture/capture/vfg"), "Failed")


class DirectInputs(unittest.TestCase):
    def test_mapped_modules(self):
        base = Path("synthetic")
        digest = hashlib.sha256(b"fixture").hexdigest().upper()
        name = "VulkanWSI/x64/nexus-vulkan-wsi64.dll"
        files = [dict(path=key, sha256=digest)
                 for key in ("dxgi.dll", "layer/ReShade64.dll", "renodx-dlss5.addon64", name)]
        plan = dict(arguments=["--api", "vk"], hosts=dict(x64=dict(dllSha256=digest)),
                    vulkan_wsi=dict(directory="VulkanWSI/x64", dll=Path(name).name, files={name: digest}))
        loaded = [base / item["path"] for item in files[1:]]
        with patch.object(direct, "read", return_value=files), \
                patch.object(Path, "resolve", autospec=True, side_effect=lambda p, **kw: p), \
                patch.object(Path, "read_bytes", return_value=b"fixture"), \
                patch.object(direct.trace.desktop, "modules", return_value=loaded):
            self.assertEqual(direct.mapped_images(base, plan, {})[name], digest)
            plan["vulkan_wsi"]["files"][name] = "stale"
            with self.assertRaisesRegex(ValueError, "Wrong direct image"):
                direct.mapped_images(base, plan, {})
            del plan["vulkan_wsi"]
            with self.assertRaisesRegex(ValueError, "Conflicting"):
                direct.mapped_images(base, plan, {})
            plan["arguments"][1] = "dx12"
            loaded[:] = [base / "dxgi.dll", Path("system/dxgi.dll"), base / "renodx-dlss5.addon64"]
            self.assertEqual(len(direct.mapped_images(base, plan, {})), 2)
            loaded.append(base / "renodx-dlss5-bridge.addon64")
            with self.assertRaisesRegex(ValueError, "Conflicting"):
                direct.mapped_images(base, plan, {})

    def test_dxgi_readback_separates_window_coverage_and_api_state(self):
        plan = dict(arguments=[], fullscreen_mode="Borderless")
        mode = dict(event="display_mode", stage="created", hwnd=90, has_chain=1, frame=0, hr=0,
                    desc_hr=0, fullscreen_state_hr=0, fullscreen_desc_hr=0, desc_hwnd=90, requested_exclusive=1,
                    fullscreen_state=1, desc_windowed=0, fullscreen_desc_windowed=0, desktop_matches_initial=1)
        view = dict(mode, stage="settled", monitor_filled=1, client_rect=[0, 0, 3840, 2160],
                    monitor_rect=[0, 0, 3840, 2160], foreground=1, focus=1, hit_client_mask=31, round_trip_mask=31)
        events = [dict(event="started", api="dx12", hwnd=90), mode, view]
        log = "NR-BRIDGE source_hwnd=90 NRFullscreenMode=1 native_windowed=1 virtual_exclusive=1 hr=00000000"
        out = direct.display_readback(plan, events, log)
        self.assertTrue(out["covered"] and out["coordinates"])
        self.assertEqual(out["dxgi_transitions"][0]["api_exclusive"], 1)
        self.assertEqual(out["dxgi_host"][0]["native_windowed"], 1)
        self.assertIsNone(out["physical_exclusive"])
        self.assertTrue(out["host_windowed_matched"])
        self.assertFalse(direct.display_readback(plan, events, "")["windowed_observed"])
        more = events + [dict(mode, stage="leave", frame=120, requested_exclusive=0,
                              fullscreen_state=0, desc_windowed=1, fullscreen_desc_windowed=1),
                         dict(mode, stage="enter", frame=240)]
        self.assertFalse(direct.display_readback(plan, more, log)["host_windowed_matched"])
        full = "\n".join((log, log.replace("virtual_exclusive=1", "virtual_exclusive=0"), log))
        self.assertTrue(direct.display_readback(plan, more, full)["host_windowed_matched"])
        view["client_rect"][2] -= 1
        self.assertFalse(direct.display_readback(plan, events, log)["covered"])
        view["fullscreen_desc_windowed"] = 1
        with self.assertRaisesRegex(ValueError, "Inconsistent DXGI"):
            direct.display_readback(plan, events, log)

    def test_wsi_requires_same_hwnd_and_requested_mode(self):
        plan = dict(arguments=["--vk-fse", "allowed"], fullscreen_mode="Borderless",
                    vulkan_wsi=dict(directory="VulkanWSI/x64"))
        events = [dict(event="started", api="vk", hwnd=90), dict(event="finished", vk_fse_fallback=1)]
        log = ("NR-BRIDGE source_hwnd=90 VulkanFullscreen available=1 requested=1 effective=2 "
               "applied=1 acquired=0 blocked=0 result=0")
        self.assertTrue(direct.display_readback(plan, events, log)["wsi_override_observed"])
        mixed = log + "\n" + log.replace("acquired=0", "acquired=1")
        self.assertFalse(direct.display_readback(plan, events, mixed)["wsi_override_observed"])
        for bad in ("source_hwnd=90", "requested=1", "applied=1", "effective=2", "acquired=0"):
            with self.subTest(field=bad):
                self.assertFalse(direct.display_readback(plan, events, log.replace(bad, bad[:-1] + "8"))
                                 ["wsi_override_observed"])

    def test_application_acquire_denial_is_independent_of_final_wsi_log(self):
        plan = dict(arguments=["--vk-fse", "application"], fullscreen_mode="Borderless",
                    vulkan_wsi=dict(directory="VulkanWSI/x64"))
        state = dict(generation=12, requested=3, effective=3, applied=0, acquired=0, blocked=0, result=0)
        create = dict(event="vk_fse", operation="create", requested="application", attempt="application",
                      hwnd=90, swapchain=91, old_swapchain=0, vk_swapchain_generation=1, qpc=11,
                      api_acquired=0, vk_result=0, wsi=state)
        acquire = dict(create, operation="acquire", qpc=12, vk_result=-3, wsi=dict(state, applied=1, blocked=1, result=-3))
        fallback = dict(create, attempt="disallowed", swapchain=92, old_swapchain=91, vk_swapchain_generation=2,
                        wsi=None, qpc=13)
        events = [dict(event="started", api="vk", hwnd=90), create, acquire, fallback,
                  dict(event="finished", vk_fse_fallback=1)]
        log = ("NR-BRIDGE source_hwnd=90 VulkanFullscreen available=1 requested=2 effective=2 "
               "applied=0 acquired=0 blocked=0 result=0")
        self.assertTrue(direct.display_readback(plan, events, log)["wsi_override_observed"])
        for bad in (None, dict(acquire["wsi"], generation=1), dict(state, result=-3), state):
            with self.subTest(wsi=bad), patch.dict(acquire, wsi=bad):
                result = direct.display_readback(plan, events, log)
                self.assertFalse(result["wsi_override_observed"])
                self.assertEqual(result["application_fallback"]["acquire_result"], -3)
        fallback["old_swapchain"] = 7
        self.assertIsNone(direct.display_readback(plan, events, log)["application_fallback"])

    def test_application_capability_fallback_is_not_an_acquire(self):
        plan = dict(arguments=["--vk-fse", "application"], fullscreen_mode="Borderless",
                    vulkan_wsi=dict(directory="VulkanWSI/x64"))
        probe = dict(event="vk_fse", operation="capabilities", requested="application", attempt="application",
                     hwnd=90, swapchain=0, old_swapchain=0, vk_swapchain_generation=0, qpc=10,
                     supported=0, api_acquired=0, vk_result=0, wsi=None)
        followup = dict(probe, attempt="disallowed", qpc=11)
        state = dict(generation=42, requested=2, effective=2, applied=0, acquired=0, blocked=0, result=0)
        created = dict(followup, operation="create", qpc=12, swapchain=100, vk_swapchain_generation=1, wsi=state)
        events = [dict(event="started", api="vk", hwnd=90), probe, followup, created,
                  dict(event="finished", vk_fse_fallback=1)]
        result = direct.display_readback(plan, events, "")
        self.assertTrue(result["application_fallback_verified"])
        self.assertFalse(result["wsi_override_observed"])
        self.assertEqual(result["application_fallback"]["reason"], "capabilities_unsupported")
        self.assertIsNone(result["application_fallback"]["acquire_result"])
        for changes in (dict(wsi=None), dict(vk_swapchain_generation=2), dict(old_swapchain=5),
                        dict(vk_result=-3), dict(operation="acquire")):
            with self.subTest(changes=changes), patch.dict(created, changes):
                self.assertFalse(direct.display_readback(plan, events, "")["application_fallback_verified"])
        with patch.dict(created, hwnd=120), self.assertRaisesRegex(ValueError, "window"):
            direct.display_readback(plan, events, "")

    @staticmethod
    def dxgi_sample():
        plan = dict(arguments=["--signal", "hdr10", "--exclusive", "--windowed-at", 1, "--exclusive-at", 3,
                               "--metadata-change-at", 2, "--metadata-clear-at", 4])
        events = [dict(event="started", api="dx11", hwnd=90, metadata_requested=1)]
        rows = ["frame,width,height,begin_qpc,present_qpc,return_qpc,status"]
        for frame, stage in enumerate(("created", "leave", None, "enter", None)):
            begin = 100 * (frame + 1)
            rows.append(f"{frame},1920,1080,{begin},{begin + 60},{begin + 70},0")
            if stage:
                start = begin + 1 if frame else 1
                events.append(dict(event="display_mode", stage=stage, frame=frame, hwnd=90, hr=0, last_resize_hr=0,
                                   has_chain=1, requested_exclusive=int(stage != "leave"),
                                   desc_hr=0, desc_format=24, desc_hwnd=90, desc_width=1920, desc_height=1080,
                                   call_qpc=start, return_qpc=start + 1, qpc=start + 2))
                events.append(dict(event="signal", frame=frame, hwnd=90, qpc=begin + 10, return_qpc=begin + 20,
                                   format=24, color=12, query_hr=0, support_hr=0, support_flags=3, set_hr=0))
            update = dict(event="metadata", frame=frame, hwnd=90, qpc=begin + 30, return_qpc=begin + 40,
                          new_buffers=int(bool(stage)), query_hr=0, hr=0)
            if frame < 4:
                update.update(stage="initial" if frame < 2 else "change", type=1, bytes=28,
                              red=[35400, 14600], green=[8500, 39850], blue=[6550, 2300], white=[15635, 16450],
                              mastering_max_nits=1000 if frame < 2 else 4000, mastering_min_0001_nits=1 if frame < 2 else 50,
                              max_cll=1000, max_fall=400)
            else:
                update.update(stage="clear", type=0, bytes=0)
            events.append(update)
            if stage:
                events.append(dict(event="display_mode", stage="presented", frame=frame, hwnd=90,
                                   call_qpc=begin + 60, return_qpc=begin + 70, qpc=begin + 71, hr=0))
        events.append(dict(event="finished", frames=5))
        return plan, events, "\n".join(rows)

    @staticmethod
    def dxgi_check(plan, events, csv):
        with patch.object(Path, "open", return_value=StringIO(csv)):
            return direct.hdr_inputs(plan, events, Path("synthetic"))

    def test_dxgi_hdr_support_and_clear(self):
        plan, events, csv = self.dxgi_sample()
        result = self.dxgi_check(plan, events, csv)
        self.assertIsNone(result["physical_hdr"])
        self.assertEqual([e["stage"] for e in result["dxgi_bindings"]], ["initial", "initial", "change", "change", "clear"])
        for i, bad in ((2, dict(set_hr=-1)), (2, dict(support_flags=2)), (6, dict(set_hr=None)),
                       (7, dict(new_buffers=0)), (7, dict(stage="change")), (7, dict(mastering_max_nits=4000)),
                       (9, dict(new_buffers=1)), (12, dict(red=[1, 2])), (12, dict(mastering_min_0001_nits=1)),
                       (12, dict(max_cll=99)), (12, dict(frame=4)), (14, dict(type=1)), (14, dict(hr=-1)),
                       (14, dict(max_fall=400))):
            with self.subTest(i=i, bad=bad), patch.dict(events[i], bad), self.assertRaises(ValueError):
                self.dxgi_check(plan, events, csv)

    def test_dxgi_rebuild_requires_ordered_source_and_present_receipts(self):
        plan, events, csv = self.dxgi_sample()
        for i, bad in ((5, dict(last_resize_hr=-1)), (5, dict(frame=2)), (5, dict(qpc=211)),
                       (5, dict(requested_exclusive=1)), (5, dict(has_chain=0)),
                       (6, dict(hwnd=91)), (7, dict(qpc=219)), (8, dict(call_qpc=259)), (8, dict(qpc=262)),
                       (9, dict(qpc=299)), (10, dict(hr=1)), (12, dict(return_qpc=461))):
            with self.subTest(i=i, bad=bad), patch.dict(events[i], bad), self.assertRaises(ValueError):
                self.dxgi_check(plan, events, csv)
        for i in (5, 6, 7, 8, 9, 11, 12, 14):
            for sequence in (events[:i] + events[i + 1:], events[:i + 1] + events[i:]):
                with self.subTest(i=i), self.assertRaises(ValueError):
                    self.dxgi_check(plan, sequence, csv)
        for bad in (csv.replace("300,360", "300,335"), csv.replace("270,0", "270,1"),
                    csv.replace("3,1920", "2,1920"), csv.rsplit("\n", 1)[0]):
            with self.assertRaises(ValueError):
                self.dxgi_check(plan, events, bad)

    def test_dxgi_rebuild_on_change_and_after_clear(self):
        plan, events, csv = self.dxgi_sample()
        plan["arguments"] = ["--signal", "hdr10", "--metadata-change-at", 1, "--metadata-clear-at", 2,
                             "--resize-at", 1, "--resize-width", 1920, "--resize-height", 1080]
        change = dict(events[9], frame=1, qpc=230, return_qpc=240, new_buffers=1)
        clear = dict(events[14], frame=2, qpc=330, return_qpc=340)
        calls = [events[0], events[2], events[3], events[6], change, clear, events[-1]]
        self.assertEqual(len(self.dxgi_check(plan, calls, csv)["updates"]), 3)
        plan["arguments"][7] = 3
        change["new_buffers"] = 0
        reapplied = dict(clear, frame=3, qpc=430, return_qpc=440, new_buffers=1)
        calls = [events[0], events[2], events[3], change, clear, events[11], reapplied, events[-1]]
        self.assertEqual(self.dxgi_check(plan, calls, csv)["updates"][-1]["stage"], "clear")
        with patch.dict(reapplied, stage="change"), self.assertRaises(ValueError):
            self.dxgi_check(plan, calls, csv)

    def test_vulkan_hdr_clear_needs_new_generation(self):
        plan = dict(arguments=["--signal", "hdr10", "--metadata-clear-at", 90])
        first = dict(event="signal", frame=0, hwnd=90, qpc=1, return_qpc=2, vk_result=0, vk_format=64,
                     vk_color_space=1000104008, vk_swapchain_generation=1, vk_ext_swapchain_colorspace=1,
                     vk_ext_hdr_metadata=1)
        initial = dict(event="metadata", stage="initial", frame=0, hwnd=90, qpc=3, return_qpc=4,
                       vk_swapchain_generation=1, api="vkSetHdrMetadataEXT", proc="vkGetDeviceProcAddr",
                       mastering_max_nits=1000, mastering_min_0001_nits=1, max_cll=1000, max_fall=400)
        second = dict(first, frame=90, qpc=11, return_qpc=12, vk_swapchain_generation=2)
        reset = dict(event="metadata_reset", stage="recreate_without_metadata", frame=90, hwnd=90,
                     qpc=10, return_qpc=12, vk_swapchain_generation=2, setter_called=False)
        events = [dict(event="started", api="vk", hwnd=90), first, initial, second, reset]
        self.assertEqual(len(direct.hdr_inputs(plan, events)["updates"]), 2)
        for item, bad in ((reset, dict(vk_swapchain_generation=1)), (reset, dict(setter_called=True)),
                          (initial, dict(proc="unknown")), (second, dict(vk_color_space=0)),
                          (first, dict(vk_ext_hdr_metadata=0))):
            with self.subTest(bad=bad), patch.dict(item, bad), self.assertRaises(ValueError):
                direct.hdr_inputs(plan, events)
        plan["arguments"] = ["--signal", "hdr10", "--no-metadata"]
        self.assertFalse(direct.hdr_inputs(plan, events[:2])["updates"])
        with self.assertRaises(ValueError):
            direct.hdr_inputs(plan, events[:3])


if __name__ == "__main__":
    unittest.main()
