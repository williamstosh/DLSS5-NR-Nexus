"""Retain the qualified XInput helper protocol used by the Stray and FFXV live runs."""
import json
from pathlib import Path
import subprocess
import time

import desktop

VERIFIED_SHA256 = "36e3e4dd32e3aeee17fbfbd05584e4aeb41119f625ecfb4f01a3d8efddc9160e"
VERIFIED_PREPARE_SHA256 = "47141c489bcc0e73d9c8ee308a29ae1a01256729d3913683654d6c8e1d24dcc1"
BUTTONS = frozenset(("A", "B", "UP", "DOWN", "LEFT", "RIGHT", "START", "BACK"))


class BoundController:
    def __init__(self, owner, helper, output):
        self.owner, self.helper, self.output = owner, Path(helper), output
        self.process, self.slot, self.offset = None, None, 0
        self.log = output / "pad-events.jsonl"
        self.prepared_slot, self.prepared_session = None, None
        self.removed = False

    def rows(self):
        if not self.log.exists():
            return
        with self.log.open("rb") as stream:
            stream.seek(self.offset)
            records = stream.read(1024 * 1024).splitlines(keepends=True)
        for record in records:
            if not record.endswith(b"\n"):
                break
            self.offset += len(record)
            row = json.loads(record)
            if row.get("event") == "cleanup" and row.get("device_remove_succeeded") is True:
                self.removed = True
            yield row

    def check(self, action):
        desktop.require_foreground(self.owner, action)

    def start_helper(self, target):
        with (self.output / "pad-console.log").open("xb") as log:
            self.process = subprocess.Popen([str(self.helper), target, self.owner["path"], str(self.log)],
                stdin=subprocess.PIPE, stdout=log, stderr=subprocess.STDOUT, text=True,
                cwd=self.output, creationflags=subprocess.CREATE_NO_WINDOW)

    def prepare(self):
        self.start_helper("--prepare")
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline:
            for row in self.rows():
                if (row.get("event") == "before_connect" and row.get("client_pid") == self.process.pid
                        and row.get("target_pid") == row.get("target_hwnd") == 0
                        and type(row.get("client_session")) is int):
                    self.prepared_session = row["client_session"]
                if (row.get("event") == "prepared" and self.prepared_session is not None
                        and row.get("awaiting_bound_hwnd") is True
                        and type(row.get("slot")) is int and 0 <= row["slot"] <= 3):
                    self.prepared_slot = row["slot"]
                    return
            if self.process.poll() is not None:
                break
            time.sleep(.05)
        raise RuntimeError("No qualified XInput controller could be prepared before game launch")

    def attach(self):
        self.check("virtual controller attach")
        if self.prepared_slot is None:
            self.start_helper(str(self.owner["hwnd"]))
        else:
            self.process.stdin.write(f'BIND {self.owner["hwnd"]}\n')
            self.process.stdin.flush()
        deadline = time.monotonic() + 15
        matched = False
        while time.monotonic() < deadline:
            self.check("virtual controller qualification")
            for row in self.rows():
                if self.prepared_slot is not None and row.get("event") == "bound":
                    matched = (row.get("pid") == self.owner["pid"] and row.get("hwnd") == self.owner["hwnd"]
                               and row.get("session") == self.prepared_session)
                if self.prepared_slot is None and row.get("event") == "before_connect":
                    matched = (row.get("client_pid") == self.process.pid and row.get("target_pid") == self.owner["pid"]
                               and row.get("target_hwnd") == self.owner["hwnd"]
                               and type(row.get("client_session")) is int
                               and row["client_session"] == row.get("target_session"))
                if (row.get("event") == "ready" and matched and row.get("readback_qualified") is True
                        and type(row.get("slot")) is int and 0 <= row["slot"] <= 3
                        and (self.prepared_slot is None or row["slot"] == self.prepared_slot)):
                    self.slot = row["slot"]
                    return
            if self.process.poll() is not None:
                break
            time.sleep(.05)
        raise RuntimeError("No qualified newly connected XInput controller; no button sent")

    def press(self, button):
        if (button not in BUTTONS or self.slot is None or self.process is None
                or self.process.poll() is not None):
            raise ValueError("No qualified controller or unsupported button")
        self.check("virtual controller " + button)
        self.process.stdin.write(button + "\n")
        self.process.stdin.flush()
        end = time.monotonic() + 5
        released = False
        while time.monotonic() < end:
            self.check("virtual controller readback")
            for row in self.rows():
                if row.get("event") == "button":
                    if (row.get("button") != button or row.get("slot") != self.slot
                            or row.get("released") is not True or row.get("down_samples", 0) <= 0):
                        raise RuntimeError("Button down/release was not verified; no retry")
                    released = True
                if released and row.get("event") == "neutral" and row.get("neutral_samples", 0) > 0:
                    return
            if self.process.poll() is not None:
                break
            time.sleep(.05)
        raise RuntimeError("Controller did not return to neutral; no retry")

    def pan(self, direction):
        if (direction not in ("left", "right") or self.slot is None or self.process is None
                or self.process.poll() is not None):
            raise ValueError("No qualified controller or unsupported pan")
        command = "PAN_" + direction.upper()
        self.check("virtual controller " + command)
        self.process.stdin.write(command + "\n")
        self.process.stdin.flush()
        end = time.monotonic() + 5
        while time.monotonic() < end:
            self.check("virtual controller camera readback")
            for row in self.rows():
                # Unlike a button, a stick pulse returns its movement and neutral
                # readbacks together on the already bound helper's log.
                if row.get("event") == "camera_pan":
                    if (row.get("command") != command or row.get("neutral") is not True
                            or row.get("samples", 0) <= 0 or row.get("held_ms", 0) <= 0):
                        raise RuntimeError("Camera movement or neutral was not verified; no retry")
                    return row
            if self.process.poll() is not None:
                break
            time.sleep(.05)
        raise RuntimeError("Missing controller camera readback; no retry")

    def close(self):
        if self.process is None:
            return
        if self.process.poll() is None:
            try:
                self.process.stdin.write("QUIT\n")
                self.process.stdin.flush()
                self.process.stdin.close()
            except (OSError, BrokenPipeError):
                pass
        try:
            self.process.wait(8)
        except subprocess.TimeoutExpired:
            # Stop only our helper, never a controller/service started elsewhere.
            self.process.terminate()
            self.process.wait(5)
            raise RuntimeError("Controller helper stopped but removal was not verified")
        for _ in self.rows():
            pass
        if not self.removed:
            raise RuntimeError("Controller removal was not verified")
