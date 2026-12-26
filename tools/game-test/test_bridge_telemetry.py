# SPDX-License-Identifier: MIT
"""CPU fixtures only. No Windows process lookup, driver or physical GPU."""
import ctypes as ct
from contextlib import contextmanager
import os
from threading import Event
import unittest
from unittest.mock import Mock, patch

import bridge_summary
import bridge_telemetry as meter


SESSION = dict(source_pid=10, processor_pid=20, generation=1, session_qpc=2, frequency=1000, luid_low=7, luid_high=-1)
SOURCE, OUTPUT = dict(pid=10, created=11), dict(pid=20, created=21)


class Devices:
    def __init__(self, *addresses):
        self.addresses = addresses

    def nvmlDeviceGetCount_v2(self, count):
        count._obj.value = len(self.addresses)
        return 0

    def nvmlDeviceGetHandleByIndex_v2(self, index, out):
        out._obj.value = 500 + index
        return 0

    def nvmlDeviceGetPciInfo_v3(self, device, out):
        pci = out._obj
        row = self.addresses[device.value - 500]
        if row is None:
            return 1
        pci.domain, pci.bus, pci.device, function, pci.pci_device_id = row
        pci.bus_id = f"{pci.domain:08x}:{pci.bus:02x}:{pci.device:02x}.{function}".encode()
        return 0


class Telemetry(unittest.TestCase):
    def setUp(self):
        env = patch.dict(os.environ, NR_NEXUS_BRIDGE_TELEMETRY="1")
        env.start()
        self.addCleanup(env.stop)

    def test_luid_adapter_and_linked_rejection(self):
        gdi = Mock()

        def open_adapter(pointer):
            self.assertEqual(list(pointer._obj), [7, 0xffffffff, 0])
            pointer._obj[2] = 8
            return 0

        def query(pointer):
            info = pointer._obj
            self.assertEqual(info.adapter, 8)
            result = {30: [count], 31: [0, vendor, 0x1111, 0, 0, 0, 0], 6: [10, 1, 0]}[info.kind]
            self.assertEqual(info.size, 4 * len(result))
            ct.memmove(info.data, (meter.UINT * len(result))(*result), info.size)
            return 0

        gdi.D3DKMTOpenAdapterFromLuid.side_effect = open_adapter
        gdi.D3DKMTQueryAdapterInfo.side_effect = query
        count, vendor = 1, 0x10de
        with patch.object(ct, "WinDLL", return_value=gdi, create=True):
            self.assertEqual(meter.adapter_address(7, -1), (10, 1, 0, 0x111110de))
            count = 2
            with self.assertRaisesRegex(ValueError, "linked_adapter"):
                meter.adapter_address(7, -1)
            count, vendor = 1, 0x1002
            with self.assertRaisesRegex(ValueError, "not_nvidia"):
                meter.adapter_address(7, -1)
            with self.assertRaisesRegex(ValueError, "missing_luid"):
                meter.adapter_address(0, 0)
        self.assertEqual(gdi.D3DKMTCloseAdapter.call_count, 3)

    def test_unique_pci_match_and_balanced_shutdown(self):
        target = (10, 1, 0, 0x111110de)
        good, other = (0, *target), (0, 10, 1, 1, target[-1])
        self.assertEqual(meter.match_device(Devices(other, good), target).value, 501)
        for rows in ([other], [good, (1, *target)], [good, None], [(0, 10, 1, 0, 0x222210de)]):
            with self.assertRaises(ValueError):
                meter.match_device(Devices(*rows), target)
        lib = Devices(other)
        lib.nvmlInit_v2, lib.nvmlShutdown = Mock(return_value=0), Mock()
        with patch.object(meter, "adapter_address", return_value=target), patch.object(ct, "CDLL", return_value=lib) as dll:
            with self.assertRaises(ValueError), meter.gpu_reader(SESSION):
                self.fail("unverified board")
            dll.assert_called_once_with("nvml.dll", winmode=meter.SYSTEM32)
        lib.nvmlShutdown.assert_called_once()

    def test_units_and_unsupported_telemetry(self):
        lib = Devices()
        self.assertEqual(meter.nvml_sample(lib, None), dict.fromkeys(meter.GPU_FIELDS))
        lib.nvmlDeviceGetPowerUsage = lambda _, value: setattr(value._obj, "value", 123500) or 0
        lib.nvmlDeviceGetClockInfo = lambda _, kind, value: setattr(value._obj, "value", 2200) or kind
        lib.nvmlDeviceGetUtilizationRates = lambda _, values: values._obj.__setitem__(0, 64) or 0
        self.assertEqual(meter.nvml_sample(lib, None),
                         dict(power_w=123.5, gpu_percent=64, graphics_mhz=2200, memory_mhz=None))

    def test_pid_reuse_gaps_and_decaying_counter(self):
        times = Mock(side_effect=[dict(created=99, cpu_seconds=5), dict(created=21, cpu_seconds=1.5)])
        self.assertEqual(meter.cpu_sample([SOURCE, OUTPUT], times), {"processor": 1.5})
        rows = [(0, {"source": 99}), (100, {"source": 1}), (200, {"source": 1.25}), (300, {}),
                (500, {"source": 1.75}), (600, {"source": 0})]
        cpu = meter.aggregate(rows, "source", 100, 600, 1000, cpu=True)
        self.assertEqual(cpu["samples"], 3)
        self.assertEqual(cpu["mean"], 187.5)
        self.assertEqual(cpu["p95"], 250)
        self.assertEqual(cpu["span_fraction"], .8)
        self.assertEqual(cpu["max_gap_seconds"], .3)
        self.assertIsNone(meter.aggregate(rows, "source", 100, 601, 1000, cpu=True))
        self.assertIsNone(meter.aggregate(rows, "source", 100, 200, 1000, cpu=True))

    def test_gpu_stall_does_not_block_capture(self):
        blocked, release, done = Event(), Event(), Event()

        @contextmanager
        def stall(_):
            blocked.set()
            release.wait(2)
            try:
                yield lambda: {}
            finally:
                done.set()

        sampler = meter.Sampler(SOURCE, OUTPUT, SESSION, 3, lambda: 100, Mock(return_value=None))
        with patch.object(meter, "gpu_reader", stall):
            sampler.prepare()
            try:
                self.assertTrue(blocked.wait(1))
                sampler.begin(100, 600)
                sampler.close()
                self.assertEqual(sampler.result()["gpu_status"], "pending")
            finally:
                release.set()
                self.assertTrue(done.wait(1))

    def test_summary_requires_matching_identity_and_board(self):
        sampler = meter.Sampler(SOURCE, OUTPUT, SESSION, 3, Mock(), Mock())
        sampler.begin(100, 600)
        sampler.cpu = [(100, dict(source=1)), (350, dict(source=1.25))]
        sampler.gpu = [(100, dict(power_w=120)), (350, dict(power_w=160))]
        sampler.gpu_status = "matched"
        capture = dict(session=SESSION, source=SOURCE, output=OUTPUT, start_qpc=100, end_qpc=600, display_epoch=3)
        self.assertIsNone(bridge_summary.telemetry(capture))
        capture["telemetry"] = sampler.result()
        report = bridge_summary.telemetry(capture)
        self.assertEqual(report["cpu_percent_one_logical"]["source"]["mean"], 100)
        self.assertEqual(report["whole_adapter"]["power_w"]["mean"], 140)
        self.assertNotIn("identity", report)
        capture["telemetry"]["gpu_status"] = "unavailable"
        self.assertFalse(bridge_summary.telemetry(capture)["whole_adapter"])
        for field in capture["telemetry"]["identity"]:
            with self.subTest(field=field), patch.dict(capture["telemetry"]["identity"], {field: -88}):
                self.assertIsNone(bridge_summary.telemetry(capture))

    def test_disabled(self):
        with patch.dict(os.environ, NR_NEXUS_BRIDGE_TELEMETRY="0"), patch.object(meter, "Thread") as worker:
            sampler = meter.Sampler(SOURCE, OUTPUT, SESSION, 3, Mock(), Mock())
            sampler.prepare()
            sampler.begin(100, 600)
            sampler.close()
            self.assertIsNone(sampler.result())
            worker.assert_not_called()


if __name__ == "__main__":
    unittest.main()
