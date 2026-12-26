# SPDX-License-Identifier: MIT
"""Optional read-only CPU and whole-adapter telemetry for one Carrier capture.

GetProcessTimes counts kernel + user work. One saturated logical processor is
100%, so a multithreaded process can exceed 100%. NVML power is board-wide,
including other applications. On Ampere (except GA100) and newer hardware
nvmlDeviceGetPowerUsage reports a trailing one-second average. Multiple polls
can therefore observe overlapping driver windows. No energy attribution.
"""
from contextlib import contextmanager
import ctypes as ct
from math import ceil
import os
import re
from threading import Event, Thread


INTERVAL = 0.25
GPU_FIELDS = ("power_w", "gpu_percent", "graphics_mhz", "memory_mhz")
CPU_FIELDS = ("source", "processor")
SYSTEM32 = 0x00000800
UINT = ct.c_uint32


class AdapterQuery(ct.Structure):
    _fields_ = [("adapter", UINT), ("kind", UINT), ("data", ct.c_void_p), ("size", UINT)]


def adapter_address(low, high):
    # Same LUID -> kernel physical-device identity as adapter_identity.hpp.
    # KMTQAITYPE_ADAPTERADDRESS lacks the PCI domain, so the NVML match must
    # be unique across all domains. Linked adapters are never guessed.
    if (type(low) is not int or type(high) is not int or not 0 <= low < 2**32
            or not -(2**31) <= high < 2**31 or not (low or high)):
        raise ValueError("missing_luid")
    gdi = ct.WinDLL("gdi32.dll", winmode=SYSTEM32)
    opened = (UINT * 3)(low, high, 0)
    close = gdi.D3DKMTCloseAdapter
    if gdi.D3DKMTOpenAdapterFromLuid(ct.byref(opened)) != 0 or not opened[2]:
        raise ValueError("adapter_unavailable")

    def query(kind, count):
        values = (UINT * count)()
        info = AdapterQuery(opened[2], kind, ct.addressof(values), ct.sizeof(values))
        if gdi.D3DKMTQueryAdapterInfo(ct.byref(info)) != 0:
            raise ValueError("adapter_query_failed")
        return list(values)

    try:
        if query(30, 1) != [1]:
            raise ValueError("linked_adapter")
        _, vendor, device, *_ = query(31, 7)
        if vendor != 0x10DE:
            raise ValueError("not_nvidia")
        bus, slot, function = query(6, 3)
        return bus, slot, function, (device << 16) | vendor
    finally:
        close(ct.byref(UINT(opened[2])))


class PciInfo(ct.Structure):
    # nvmlPciInfo_t, nvmlDeviceGetPciInfo_v3
    _fields_ = [("legacy", ct.c_char * 16), ("domain", UINT), ("bus", UINT), ("device", UINT),
                ("pci_device_id", UINT), ("subsystem", UINT), ("bus_id", ct.c_char * 32)]


def match_device(lib, target):
    count = UINT()
    if lib.nvmlDeviceGetCount_v2(ct.byref(count)) or not 0 < count.value <= 128:
        raise ValueError("inventory_unavailable")
    matches = []
    for index in range(count.value):
        device, pci = ct.c_void_p(), PciInfo()
        if (lib.nvmlDeviceGetHandleByIndex_v2(index, ct.byref(device)) or not device
                or lib.nvmlDeviceGetPciInfo_v3(device, ct.byref(pci))):
            raise ValueError("incomplete_inventory")
        fields = re.fullmatch(rb"([\da-fA-F]+):([\da-fA-F]+):([\da-fA-F]+)\.([0-7])", pci.bus_id)
        if not fields:
            raise ValueError("invalid_pci")
        domain, bus, slot, function = (int(v, 16) for v in fields.groups())
        if (domain, bus, slot) != (pci.domain, pci.bus, pci.device):
            raise ValueError("inconsistent_pci")
        if (bus, slot, function, pci.pci_device_id) == target:
            matches.append(device)
    if len(matches) != 1:
        raise ValueError("no_unique_gpu")
    return matches[0]


def nvml_sample(lib, device):
    def scalar(name, *extra):
        fn = getattr(lib, name, None)
        value = UINT()
        if fn and fn(device, *extra, ct.byref(value)) == 0 and value.value != 0xffffffff:
            return value.value
        return None

    power = scalar("nvmlDeviceGetPowerUsage")
    utilization = (UINT * 2)()
    fn = getattr(lib, "nvmlDeviceGetUtilizationRates", None)
    busy = utilization[0] if fn and fn(device, ct.byref(utilization)) == 0 and utilization[0] <= 100 else None
    return dict(power_w=power / 1000 if power is not None else None, gpu_percent=busy,
                graphics_mhz=scalar("nvmlDeviceGetClockInfo", 0), memory_mhz=scalar("nvmlDeviceGetClockInfo", 2))


@contextmanager
def gpu_reader(session):
    target = adapter_address(session.get("luid_low"), session.get("luid_high"))
    # Never search the game folder, PATH or the current working directory.
    lib = ct.CDLL("nvml.dll", winmode=SYSTEM32)
    shutdown = lib.nvmlShutdown
    if lib.nvmlInit_v2() != 0:
        raise ValueError("nvml_init_failed")
    try:
        device = match_device(lib, target)
        yield lambda: nvml_sample(lib, device)
    finally:
        shutdown()


def cpu_sample(targets, metrics):
    result = {}
    for key, target in zip(CPU_FIELDS, targets):
        try:
            value = metrics(target["pid"])
        except OSError:
            value = None
        if value and value["created"] == target["created"]:
            result[key] = value["cpu_seconds"]
    return result


def aggregate(rows, field, start, end, hz, *, cpu=False):
    points = [(t, sample[field]) for t, sample in rows if start <= t < end and sample.get(field) is not None]
    if not points or (cpu and len(points) < 2):
        return None
    span = points[-1][0] - points[0][0]
    intervals = [b[0] - a[0] for a, b in zip(points, points[1:])]
    if intervals and min(intervals) <= 0:
        return None
    if cpu:
        values = [(b - a) * 100 * hz / (tb - ta) for (ta, a), (tb, b) in zip(points, points[1:])]
        if min(values) < 0:
            return None
        mean = (points[-1][1] - points[0][1]) * 100 * hz / span
    else:
        values = [v for _, v in points]
        mean = sum(values) / len(values)
    values.sort()
    return dict(samples=len(points), span_seconds=span / hz, span_fraction=span / (end - start),
                max_gap_seconds=max(intervals) / hz if intervals else None, mean=mean,
                p50=values[ceil(len(values) * .5) - 1], p95=values[ceil(len(values) * .95) - 1], peak=values[-1])


class Sampler:
    """Two independent readers. Capture never waits for a driver call."""

    def __init__(self, source, output, session, epoch, clock, metrics):
        self.clock, self.metrics = clock, metrics
        self.targets, self.session, self.epoch = (source, output), session, epoch
        self.stop = Event()
        self.ready = Event()
        self.cpu, self.gpu = [], []
        self.gpu_status = "pending"
        self.enabled = (os.getenv("NR_NEXUS_BRIDGE_TELEMETRY") != "0"
                        and "luid_low" in session and "luid_high" in session)
        self.hz = session["frequency"]

    def prepare(self):
        if self.enabled:
            for fn in (self._cpu, self._gpu):
                try:
                    Thread(target=fn, daemon=True).start()
                except RuntimeError:
                    self.close()
                    self.enabled = False
                    break

    def begin(self, start, end):
        self.start, self.end = start, end
        self.ready.set()

    def close(self):
        self.stop.set()
        self.ready.set()

    def _poll(self, rows, read):
        self.ready.wait()
        while not self.stop.is_set():
            t = self.clock()
            if t >= self.end:
                break
            sample = read()
            done = self.clock()
            if self.start <= t <= done < self.end:
                rows.append(((t + done) // 2, sample))
            self.stop.wait(max(.01, INTERVAL - (done - t) / self.hz))

    def _cpu(self):
        try:
            self._poll(self.cpu, lambda: cpu_sample(self.targets, self.metrics))
        except OSError:
            return

    def _gpu(self):
        try:
            with gpu_reader(self.session) as read:
                self.gpu_status = "matched"
                self._poll(self.gpu, read)
        except ValueError as error:
            self.gpu_status = str(error) if re.fullmatch("[a-z_]+", str(error)) else "unavailable"
        except (OSError, AttributeError, ct.ArgumentError):
            self.gpu_status = "unavailable"

    def result(self):
        if not self.enabled:
            return None
        cpu, gpu = self.cpu.copy(), self.gpu.copy()
        fields = ("source_pid", "processor_pid", "generation", "session_qpc", "frequency", "luid_low", "luid_high")
        identity = {key: self.session.get(key) for key in fields}
        identity.update(start_qpc=self.start, end_qpc=self.end, display_epoch=self.epoch,
                        source_created=self.targets[0]["created"], processor_created=self.targets[1]["created"])
        return dict(schema="nr-nexus-bridge-telemetry/1", identity=identity, poll_seconds=INTERVAL,
                    cpu_percent_one_logical={k: aggregate(cpu, k, self.start, self.end, self.hz, cpu=True)
                                             for k in CPU_FIELDS},
                    gpu_status=self.gpu_status, gpu_scope="whole_adapter_nvml",
                    gpu={k: aggregate(gpu, k, self.start, self.end, self.hz) for k in GPU_FIELDS})
