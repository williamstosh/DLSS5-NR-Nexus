"""Temporarily request per-image VSync for a bounded bridge test.

--preview reads DRS only. --probe stages without saving. To run a test, use
--vsync on|off --image ABS_EXE [--image ABS_EXE] --run NEW_TMP_DIR -- COMMAND ...
Use --recover --run TMP_DIR to verify and retire an interrupted run's own entries.
Never updates an existing profile or any global setting.
"""

import argparse
from contextlib import contextmanager, ExitStack, nullcontext
import ctypes as ct
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import uuid

from guard import _plain_path
from receipt_json import write_json


ROOT = Path(__file__).resolve().parents[2]
TMP = ROOT / "tmp"
SCHEMA = "nr-nexus-bridge-vsync/1"
VSYNC = 0x00A879CF
VALUES = {"on": 0x47814940, "off": 0x08416747}
XONOTIC = {"xonotic-x86-wgl.exe", "xonotic-wgl.exe"}
UINT, HANDLE = ct.c_uint32, ct.c_void_p
TEXT = ct.c_wchar * 2048


class App(ct.Structure):
    _fields_ = [("version", UINT), ("predefined", UINT), ("name", TEXT), ("title", TEXT),
                ("launcher", TEXT), ("files", TEXT), ("flags", UINT), ("command", TEXT)]


class Profile(ct.Structure):
    _fields_ = [("version", UINT), ("name", TEXT), ("gpu", UINT), ("predefined", UINT),
                ("apps", UINT), ("settings", UINT)]


class Setting(ct.Structure):
    _fields_ = [("version", UINT), ("name", TEXT), ("id", UINT), ("kind", UINT),
                ("location", UINT), ("predefined", UINT), ("valid", UINT),
                ("default", UINT * 1025), ("current", UINT * 1025)]


def record(kind, **values):
    return kind(version=ct.sizeof(kind) | ((4 if kind is App else 1) << 16), **values)


def digest(value):
    return hashlib.sha256(json.dumps(value, sort_keys=True, ensure_ascii=True).encode()).hexdigest()


def key(path):
    return Path(path).as_posix().casefold()


def checked(code, operation):
    if code:
        raise RuntimeError(f"{operation} returned NVAPI status {code}")


def app_identity(app):
    # Do not persist arbitrary command lines or launchers from unrelated apps.
    return dict(name=key(app.name), predefined=bool(app.predefined),
                conditional=bool(app.flags or app.launcher or app.files or app.command),
                metadata=digest([app.title, app.launcher, app.files, app.command, app.flags]))


class Database:
    """One NVAPI DRS session. Destroy without SaveSettings discards staged changes."""
    def __init__(self, stack, access):
        if ct.sizeof(HANDLE) != 8 or tuple(map(ct.sizeof, (App, Profile, Setting))) != (20492, 4116, 12320):
            raise OSError("Use 64-bit Windows Python for NVAPI DRS")
        self.module = ct.CDLL("nvapi64.dll", winmode=0x800)
        query = self.module.nvapi_QueryInterface
        query.argtypes, query.restype = [UINT], HANDLE

        def api(identifier, *args):
            address = query(identifier)
            if not address:
                raise OSError(f"NVAPI 0x{identifier:08X} unavailable")
            return ct.CFUNCTYPE(ct.c_int32, *args)(address)

        init, unload = api(0x0150E828), api(0xD22BDD7E)
        checked(init(), "Initialize")
        stack.callback(unload)
        self.session = HANDLE()
        destroy = api(0xDAD9CFF8, HANDLE)
        checked(api(0x0694D52E, HANDLE)(ct.byref(self.session)), "CreateSession")
        stack.callback(destroy, self.session)
        checked(api(0x375DBD6B, HANDLE)(self.session), "LoadSettings")
        self.find = api(0xEEE566B2, HANDLE, ct.c_wchar_p, HANDLE, HANDLE)
        self.by_name = api(0x7E4A9A0B, HANDLE, ct.c_wchar_p, HANDLE)
        self.info = api(0x61CD6FD6, HANDLE, HANDLE, HANDLE)
        self.enum_apps = api(0x7FA2173A, HANDLE, HANDLE, UINT, HANDLE, HANDLE)
        self.enum_settings = api(0xAE3039DA, HANDLE, HANDLE, UINT, HANDLE, HANDLE)
        self.read = api(0x73BF8338, HANDLE, HANDLE, UINT, HANDLE)
        self.global_handle, self.base_handle = HANDLE(), HANDLE()
        checked(api(0x617BFF9F, HANDLE, HANDLE)(self.session, ct.byref(self.global_handle)), "GetCurrentGlobalProfile")
        checked(api(0xDA8466A0, HANDLE, HANDLE)(self.session, ct.byref(self.base_handle)), "GetBaseProfile")
        self.protected = {None, self.global_handle.value, self.base_handle.value}
        if access in ("probe", "apply"):
            self.create_profile = api(0xCC176068, HANDLE, HANDLE, HANDLE)
            self.create_app = api(0x4347A9DE, HANDLE, HANDLE, HANDLE)
            self.set = api(0x577DD202, HANDLE, HANDLE, HANDLE)
        if access == "restore":
            self.delete = api(0x17093206, HANDLE, HANDLE)
        if access in ("apply", "restore"):
            self.commit = api(0xFCBC7E14, HANDLE)

    def setting(self, handle):
        field = record(Setting)
        rc = self.read(self.session, handle, VSYNC, ct.byref(field))
        if rc == -160:
            return None
        checked(rc, "GetSetting")
        if field.kind or field.id != VSYNC:
            raise RuntimeError("Unexpected VSync setting type or ID")
        return dict(value=field.current[0], location=field.location, predefined=bool(field.predefined))

    def application(self, path):
        handle, app = HANDLE(), record(App)
        rc = self.find(self.session, Path(path).as_posix(), ct.byref(handle), ct.byref(app))
        if rc == -166:
            return None
        checked(rc, "FindApplicationByName")
        profile = record(Profile)
        checked(self.info(self.session, handle, ct.byref(profile)), "GetProfileInfo")
        return dict(profile=profile.name, match=app_identity(app), vsync=self.setting(handle))

    def handle(self, name):
        handle = HANDLE()
        rc = self.by_name(self.session, name, ct.byref(handle))
        if rc == -163:
            return None
        checked(rc, "FindProfileByName")
        return handle

    def describe(self, handle):
        p = record(Profile)
        checked(self.info(self.session, handle, ct.byref(p)), "GetProfileInfo")
        apps = []
        for i in range(p.apps):
            entry, count = record(App), UINT(1)
            checked(self.enum_apps(self.session, handle, i, ct.byref(count), ct.byref(entry)), "EnumApplications")
            if count.value != 1:
                raise RuntimeError("Incomplete DRS application enumeration")
            apps.append(app_identity(entry))
        settings = []
        start = 0
        while start < p.settings:
            size = min(p.settings - start, 32)
            fields, count = (Setting * size)(), UINT(size)
            for item in fields:
                item.version = ct.sizeof(Setting) | (1 << 16)
            checked(self.enum_settings(self.session, handle, start, ct.byref(count), fields), "EnumSettings")
            if not 0 < count.value <= size:
                raise RuntimeError("Incomplete DRS setting enumeration")
            # DRS may return fewer entries than requested even on success.
            settings.extend((item.id, hashlib.sha256(bytes(item)).hexdigest()) for item in fields[:count.value])
            start += count.value
        return dict(name=p.name, gpu=p.gpu, predefined=bool(p.predefined), protected=handle.value in self.protected,
                    applications=sorted(apps, key=digest), settings=p.settings, settings_hash=digest(sorted(settings)),
                    only_vsync=[s[0] for s in settings] == [VSYNC], vsync=self.setting(handle))

    def profile(self, name):
        handle = self.handle(name)
        return self.describe(handle) if handle else None

    def globals(self):
        return dict(current=self.describe(self.global_handle), base=self.describe(self.base_handle))

    def create(self, name, image, value):
        handle, profile = HANDLE(), record(Profile, name=name)
        checked(self.create_profile(self.session, ct.byref(profile), ct.byref(handle)), "CreateProfile")
        if handle.value in self.protected:
            raise RuntimeError("Cannot write a global profile")
        checked(self.create_app(self.session, handle, ct.byref(record(App, name=Path(image).as_posix()))),
                "CreateApplication")
        before = self.describe(handle)
        if not dedicated(before, name, image) or before["settings"] != 0:
            raise RuntimeError("DRS did not retain a new, isolated absolute-path association")
        field = record(Setting, id=VSYNC)
        field.current[0] = value
        checked(self.set(self.session, handle, ct.byref(field)), "SetSetting(VSync)")

    def remove(self, target, value):
        handle = self.handle(target["name"])
        if not handle or handle.value in self.protected or not owned(self.describe(handle), target, value):
            raise RuntimeError("Cannot retire a missing, global or modified profile")
        checked(self.delete(self.session, handle), "DeleteProfile")

    def save(self):
        checked(self.commit(self.session), "SaveSettings")


@contextmanager
def session(access="read"):
    with ExitStack() as stack:
        yield Database(stack, access)


def dedicated(profile, name, image):
    if (not profile or profile["name"] != name or profile["protected"] or profile["predefined"]
            or len(profile["applications"]) != 1):
        return False
    app, = profile["applications"]
    return app["name"] == key(image) and not app["conditional"] and not app["predefined"]


def owned(profile, target, value):
    return (dedicated(profile, target["name"], target["image"]) and profile["only_vsync"]
            and profile["settings"] == 1 and profile["vsync"] == dict(value=value, location=0, predefined=False)
            and ("gpu" not in target or profile["gpu"] == target["gpu"])
            and ("identity" not in target or profile["applications"][0]["metadata"] == target["identity"]))


def profile_name(run_id, image):
    return f"NRNexus.VSync.{run_id}.{digest(key(image))[:16]}"


def guards(db, state):
    return dict(global_profiles=db.globals(),
                profiles={name: db.profile(name) for name in state["guards"]["profiles"]},
                probes={path: db.application(path) for path in state["guards"]["probes"]})


def prepare(db, images, vsync, run_id):
    value = VALUES[vsync]
    before = dict(global_profiles=db.globals(), profiles={}, probes={})
    targets = []
    for image in images:
        old = db.application(image)
        original = None
        if old:
            original = db.profile(old["profile"])
            if not original or old["match"] not in original["applications"]:
                raise RuntimeError("DRS lookup and association list disagree")
            before["profiles"][old["profile"]] = original
        effective = old["vsync"] if old else before["global_profiles"]["current"]["vsync"]
        shadow = (old and image.name.lower() in XONOTIC and old["profile"] == "Metrologic X4Metrolog"
                  and old["match"]["name"] == "x*metrolog.exe"
                  and old["match"]["predefined"] and not old["match"]["conditional"] and original["predefined"])
        action = ("unchanged" if effective and effective["value"] == value else
                  "create" if not old else "shadow" if shadow else "blocked")
        name = profile_name(run_id, image)
        if db.profile(name) is not None:
            raise RuntimeError("Temporary profile name already exists")
        probes = [TMP / ("vsync-sibling-" + run_id) / image.name]
        if action == "shadow":
            # Exercise the wildcard on a different name as well as its two
            # sibling associations. Never detach or edit the original profile.
            probes.extend(image.parent / name for name in ("x4metrolog.exe", "x4.exe", "x4viewer.exe"))
        for path in probes:
            if path in images:
                raise RuntimeError("A control application was also selected for mutation")
            before["probes"][str(path)] = db.application(path)
        targets.append(dict(image=str(image), name=name, action=action, original=old))
    return dict(schema=SCHEMA, run_id=run_id, vsync=vsync, targets=targets, guards=before, phase="planned")


def verify(db, state):
    if guards(db, state) != state["guards"]:
        raise RuntimeError("A global, original profile or other-path application changed")
    for target in state["targets"]:
        actual = db.application(target["image"])
        if target["action"] == "unchanged":
            if actual != target["original"]:
                raise RuntimeError("A read-only application association changed")
            continue
        profile = db.profile(target["name"])
        if (not owned(profile, target, VALUES[state["vsync"]]) or not actual or actual["profile"] != target["name"]
                or actual["match"] != profile["applications"][0] or actual["vsync"] != profile["vsync"]):
            raise RuntimeError("Temporary VSync profile is not the unique effective application match")


def stage(db, state):
    if any(t["action"] == "blocked" for t in state["targets"]):
        raise RuntimeError("An existing DRS application match is not eligible for this run")
    for target in state["targets"]:
        if target["action"] in ("create", "shadow"):
            db.create(target["name"], target["image"], VALUES[state["vsync"]])
    verify(db, state)
    for target in state["targets"]:
        if target["action"] != "unchanged":
            profile = db.profile(target["name"])
            target.update(identity=profile["applications"][0]["metadata"], gpu=profile["gpu"])


def verify_original(db, state):
    if guards(db, state) != state["guards"]:
        raise RuntimeError("Baseline profile or guard changed")
    for target in state["targets"]:
        if db.profile(target["name"]) or db.application(target["image"]) != target["original"]:
            raise RuntimeError("Original application association changed")


def executable(raw, *, recovering=False):
    path = Path(raw)
    if (not path.is_absolute() or not re.fullmatch("[A-Za-z]:", path.drive) or path.suffix.lower() != ".exe"
            or any(c in str(path)[2:] for c in ":*?") or ".." in path.parts
            or len(path.as_posix().encode("utf-16-le")) >= 4096):
        raise ValueError("Expected a single absolute local EXE path")
    image = _plain_path(path)
    # The protected test runner creates its own launch directory after this
    # wrapper starts. No game executable is copied, renamed or modified here.
    pending = image.is_relative_to(TMP) and image.name.lower() in {"source_app.exe", "nexus-carrier.exe"}
    if not recovering and not image.is_file() and (not pending or image.exists()):
        raise ValueError("Only the project fixture or Carrier may be staged after preflight")
    return image


@contextmanager
def exclusive():
    kernel = ct.WinDLL("kernel32", use_last_error=True)
    kernel.CreateMutexW.argtypes, kernel.CreateMutexW.restype = [HANDLE, UINT, ct.c_wchar_p], HANDLE
    kernel.WaitForSingleObject.argtypes, kernel.WaitForSingleObject.restype = [HANDLE, UINT], UINT
    kernel.CloseHandle.argtypes = kernel.ReleaseMutex.argtypes = [HANDLE]
    mutex = kernel.CreateMutexW(None, 0, r"Local\NRNexus.BridgeVSync")
    if not mutex:
        raise ct.WinError(ct.get_last_error())
    try:
        if kernel.WaitForSingleObject(mutex, 0) not in (0, 0x80):
            raise RuntimeError("Another bridge VSync wrapper is still running")
        try:
            yield
        finally:
            kernel.ReleaseMutex(mutex)
    finally:
        kernel.CloseHandle(mutex)


def require_idle(images):
    # Query paths only for the selected names; do not collect command lines.
    for image in images:
        if not re.fullmatch(r"[\w .-]+", image.name):
            raise ValueError("Cannot verify target process name")
        command = ("$ErrorActionPreference='Stop'; "
                   "$items=@(Get-CimInstance Win32_Process -Filter \"Name='$env:NEXUS_IMAGE'\" "
                   "-Property ExecutablePath | Where-Object { !$_.ExecutablePath -or $_.ExecutablePath -ieq $env:NEXUS_PATH }); "
                   "if ($items.Count) { exit 2 }")
        result = subprocess.run(["pwsh.exe", "-NoProfile", "-NonInteractive", "-Command", command],
                                env=os.environ | dict(NEXUS_IMAGE=image.name, NEXUS_PATH=str(image)),
                                creationflags=subprocess.CREATE_NO_WINDOW, timeout=15, check=False)
        if result.returncode:
            raise RuntimeError(f"Target active or process identity unavailable: {image.name}")


def runner_birth(pid):
    """Recovery may start while an orphaned runner is still preparing the game."""
    kernel = ct.WinDLL("kernel32", use_last_error=True)
    kernel.OpenProcess.argtypes, kernel.OpenProcess.restype = [UINT, UINT, UINT], HANDLE
    kernel.GetProcessTimes.argtypes = [HANDLE] * 5
    kernel.WaitForSingleObject.argtypes, kernel.WaitForSingleObject.restype = [HANDLE, UINT], UINT
    kernel.CloseHandle.argtypes = [HANDLE]
    process = kernel.OpenProcess(0x1000 | 0x100000, False, pid)
    if not process:
        if ct.get_last_error() == 87:
            return None
        raise ct.WinError(ct.get_last_error())
    try:
        times = [ct.c_uint64() for _ in range(4)]
        if not kernel.GetProcessTimes(process, *(ct.byref(t) for t in times)):
            raise ct.WinError(ct.get_last_error())
        status = kernel.WaitForSingleObject(process, 0)
        if status not in (0, 258):
            raise ct.WinError(ct.get_last_error())
        return times[0].value if status == 258 else None
    finally:
        kernel.CloseHandle(process)


def publish(path, state, phase):
    state["phase"] = phase
    write_json(path, state, suffix="." + uuid.uuid4().hex + ".tmp")


def plan_digest(state):
    return digest({k: state[k] for k in ("schema", "run_id", "directory", "vsync", "targets", "guards")})


def restore(path, state):
    """Fresh session, fresh guards. Do not reconstruct or import a DRS database."""
    if state["phase"] == "active" and state.get("command_pid"):
        birth = runner_birth(state["command_pid"])
        if birth and birth == state.get("command_created"):
            raise RuntimeError("The protected test command is still running")
    images = [executable(t["image"], recovering=True) for t in state["targets"]]
    require_idle(images)
    conflicts, retire = [], []
    with session("restore") as db:
        baseline = guards(db, state)
        profiles = {t["name"]: db.profile(t["name"]) for t in state["targets"]}
        for target in state["targets"]:
            if target["action"] == "unchanged":
                continue
            name = target["name"]
            profile = profiles[name]
            if profile is None:
                continue
            # A concurrent edit, association or extra setting makes the
            # profile no longer exclusively ours. Never delete in that case.
            if not owned(profile, target, VALUES[state["vsync"]]):
                conflicts.append(name)
                continue
            db.remove(target, VALUES[state["vsync"]])
            retire.append(name)
        if guards(db, state) != baseline or any(db.profile(name) for name in retire):
            raise RuntimeError("Cannot isolate removal to temporary profiles")
        if retire:
            with session() as fresh:
                if guards(fresh, state) != baseline or any(fresh.profile(n) != p for n, p in profiles.items()):
                    raise RuntimeError("DRS changed during cleanup. Retry this run's recovery")
            db.save()
    with session() as db:
        after = guards(db, state)
        for target in state["targets"]:
            if db.profile(target["name"]) and target["name"] not in conflicts:
                conflicts.append(target["name"])
        matches = {t["image"]: db.application(t["image"]) for t in state["targets"]}

    def association(route):
        return (route["profile"], route["match"]) if route else None

    same = all(association(matches[t["image"]]) == association(t["original"]) for t in state["targets"])
    state["restoration"] = dict(retired=retire, conflicts=conflicts, other_changes_preserved=after == baseline,
                                original_guards=after == state["guards"], routes=matches, original_associations=same,
                                original_routes=all(matches[t["image"]] == t["original"] for t in state["targets"]))
    if conflicts or after != baseline or not same:
        publish(path, state, "conflict")
        raise RuntimeError("Concurrent DRS changes or incomplete cleanup. Inspect the restoration receipt")
    publish(path, state, "restored")


def recover(path):
    document = _plain_path(path, file=True)
    if document.stat().st_nlink != 1:
        raise ValueError("Recovery receipt is not a private file")
    state = json.loads(document.read_text(encoding="utf-8"))
    token = state["run_id"]
    if (state["schema"] != SCHEMA or not re.fullmatch("[0-9a-f]{32}", token)
            or Path(state["directory"]) != path.parent or state["vsync"] not in VALUES or not state["targets"]
            or state["plan_sha256"] != plan_digest(state)
            or len({key(t["image"]) for t in state["targets"]}) != len(state["targets"])
            or state["phase"] not in ("prepared", "active", "finished", "conflict", "restored")):
        raise ValueError("Unrecognized VSync recovery transaction")
    for target in state["targets"]:
        image = executable(target["image"], recovering=True)
        if (target["name"] != profile_name(token, image) or target["action"] not in ("create", "shadow", "unchanged")
                or target["action"] != "unchanged" and not re.fullmatch("[0-9a-f]{64}", target["identity"])):
            raise ValueError("Recovery target differs from this run")
    if state["phase"] != "restored":
        restore(path, state)
    return state


def run_test(path, images, vsync, command):
    require_idle(images)
    state = None
    try:
        with session("apply") as db:
            staged = prepare(db, images, vsync, uuid.uuid4().hex)
            staged["directory"] = str(path.parent)
            stage(db, staged)
            staged["plan_sha256"] = plan_digest(staged)
            # Write-ahead receipt also covers interruption during SaveSettings.
            publish(path, staged, "prepared")
            state = staged
            if any(t["action"] != "unchanged" for t in state["targets"]):
                with session() as fresh:
                    verify_original(fresh, state)
                db.save()
        with session() as fresh:
            verify(fresh, state)
        publish(path, state, "active")
        process = subprocess.Popen(command, creationflags=subprocess.CREATE_NO_WINDOW)
        state["command_pid"] = process.pid
        try:
            state["command_created"] = runner_birth(process.pid)
            publish(path, state, "active")
        finally:
            interrupted = False
            while True:
                try:
                    result = process.wait()
                    break
                except KeyboardInterrupt:
                    # The wrapped game runner owns its own protected shutdown.
                    interrupted = True
        state["exit_code"] = result
        publish(path, state, "finished")
        if interrupted:
            raise KeyboardInterrupt
        return result
    finally:
        if state is not None:
            restore(path, state)


def main(argv):
    split = argv.index("--") if "--" in argv else len(argv)
    command = argv[split + 1:]
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--preview", action="store_true", help="Inspect existing profiles only")
    mode.add_argument("--probe", action="store_true", help="Stage and discard changes without SaveSettings")
    mode.add_argument("--recover", action="store_true", help="Retire only this run's temporary profiles")
    parser.add_argument("--vsync", choices=VALUES)
    parser.add_argument("--image", action="append", default=[])
    parser.add_argument("--run", type=Path)
    args = parser.parse_args(argv[:split])
    if args.recover:
        if not args.run or args.image or args.vsync or command:
            parser.error("Use --recover --run DIR only")
    elif not args.vsync or not args.image:
        parser.error("Specify --vsync and one or more --image targets")
    elif args.preview or args.probe:
        if command or args.run:
            parser.error("Inspection cannot run a command or create a recovery journal")
    elif not args.run or not command:
        parser.error("Specify --run NEW_TMP_DIR -- COMMAND ...")
    images = [executable(value) for value in args.image]
    if len(set(images)) != len(images):
        parser.error("Do not repeat an EXE path")
    if args.preview or args.probe:
        with exclusive() if args.probe else nullcontext():
            state = None
            try:
                with session("probe" if args.probe else "read") as db:
                    state = prepare(db, images, args.vsync, uuid.uuid4().hex)
                    if args.probe:
                        stage(db, state)
                        with session() as fresh:
                            verify_original(fresh, state)
            finally:
                if args.probe and state:
                    with session() as fresh:
                        verify_original(fresh, state)
                    state["phase"] = "discarded"
        print(json.dumps(state, indent=2))
        return 0
    directory = _plain_path(args.run)
    if TMP not in directory.parents or ":" in str(directory)[2:]:
        parser.error("VSync journals must stay in a dedicated project tmp subdirectory")
    path = directory / "vsync.json"
    with exclusive():
        if args.recover:
            result = recover(path)
            print(json.dumps(result["restoration"], indent=2))
            return 0
        directory.mkdir(parents=True)
        print(f"VSync recovery receipt: {path}", flush=True)
        return run_test(path, images, args.vsync, command)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
