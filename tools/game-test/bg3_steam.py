"""Bind the observed Steam launcher-to-Vulkan process for Baldur's Gate 3."""
import os
from pathlib import Path
import re

import desktop
import runner

APPID = "1086940"
ACTION = re.compile(r'GameAction \[AppID 1086940, ActionID (\d+)\] : LaunchApp (.+)$')
PROCESS_ROW = re.compile(r'^Game process (added|updated) : AppID 1086940 '
                         r'""([^"]+)" --skip-launcher", ProcID (\d+), IP ')
LEAF = re.compile(r'^AppID 1086940 adding PID (\d+) as a tracked process '
                  r'""\.\.\\bin\\bg3\.exe" --skip-launcher(?: [^"]*)?"$', re.I)
LOGS = ("console_log.txt", "gameprocess_log.txt")
MAX_LOG_BYTES = 1 << 20


def log_start(steam):
    result = {}
    for name in LOGS:
        path = Path(steam).parent / "logs" / name
        with path.open("rb") as stream:
            info = os.fstat(stream.fileno())
        result[name] = dict(path=str(path), id=[info.st_dev, info.st_ino], offset=info.st_size)
    return result


def log_delta(mark):
    with Path(mark["path"]).open("rb") as stream:
        info = os.fstat(stream.fileno())
        if ([info.st_dev, info.st_ino] != mark["id"]
                or not 0 <= info.st_size - mark["offset"] <= MAX_LOG_BYTES):
            raise RuntimeError("Steam BG3 ownership log rotated or exceeded its startup window")
        stream.seek(mark["offset"])
        raw = stream.read(info.st_size - mark["offset"])
    return raw[:raw.rfind(b"\n") + 1].decode("utf-8", "replace")


def messages(data):
    return [line.split("] ", 1)[1].strip() for line in data.splitlines()
            if line.startswith("[") and "] " in line]


class LauncherBinding:
    """Retain the exact Steam launcher before it can exit while the leaf is being queried."""
    def __init__(self, handles):
        self.handles = handles
        self.pid = None
        self.lifetime = None

    def observe(self, pid, path):
        if self.lifetime is None:
            self.pid = pid
            self.lifetime = desktop.retain_process_lifetime(self.handles, pid, path)


def read_receipt(console, process, steam, launcher, binding=None, *, launch_args=()):
    """An exact request, one Steam action and two logs must describe the same leaf."""
    rows = messages(console)
    args = tuple(launch_args)
    if args not in ((), ("--skip-launcher",)):
        return None
    suffix = r'\s+"?--skip-launcher"?' if args else ''
    cli_pattern = re.compile(r'^ExecCommandLine:\s+"?"?' + re.escape(str(steam))
                             + r'"?\s+-applaunch\s+1086940' + suffix + r'"?$', re.I)
    candidates = [i for i, row in enumerate(rows) if row.startswith("ExecCommandLine:") and APPID in row]
    if len(candidates) != 1 or not cli_pattern.fullmatch(rows[candidates[0]]):
        return None
    command = candidates[0]
    events = [(i, m[1], m[2]) for i, row in enumerate(rows) if (m := ACTION.fullmatch(row))]
    ids = {action for _, action, _ in events}
    if len(ids) != 1 or command >= events[0][0]:
        return None
    creating = [i for i, _, event in events if event == 'changed task to CreatingProcess with ""']
    accepted = [i for i, _, event in events if event == 'continues with user response "CreatingProcess"']
    completed = [i for i, _, event in events if event == 'changed task to Completed with ""']
    records = [(i, m[1], Path(m[2]), int(m[3])) for i, row in enumerate(rows) if (m := PROCESS_ROW.match(row))]
    added = [(i, pid) for i, action, path, pid in records if action == "added" and path == launcher]
    if not all(len(part) == 1 for part in (creating, accepted, added)):
        return None
    at, parent = added[0]
    if not command < creating[0] < accepted[0] < at:
        return None
    if binding is not None:
        binding.observe(parent, launcher)
    if len(completed) != 1 or at >= completed[0]:
        return None
    leaf = {pid for i, action, path, pid in records
            if i > completed[0] and action == "updated" and path == launcher and pid != parent}
    tracked = {int(m[1]) for row in messages(process) if (m := LEAF.fullmatch(row))}
    if len(leaf) != 1 or leaf != tracked:
        return None
    return dict(steam_action=int(next(iter(ids))), launcher_pid=parent, leaf_pid=next(iter(leaf)))


def find_owned(cfg, launch, binding):
    launcher_path, exe = Path(cfg["bg3_launcher"]), Path(cfg["executable"])
    markers = launch["bg3_broker"]
    chain = read_receipt(log_delta(markers["console_log.txt"]), log_delta(markers["gameprocess_log.txt"]),
                         Path(cfg["steam"]), launcher_path, binding,
                         launch_args=cfg.get("steam_args", ()))
    if not chain:
        return None
    parent_pid, pid = chain["launcher_pid"], chain["leaf_pid"]
    if not binding or not binding.lifetime or binding.pid != parent_pid:
        return None
    leaf, leaf_info = runner.steam_launch_parent(pid)
    if (not leaf or not leaf_info or Path(leaf.get("ExecutablePath") or "") != exe
            or leaf.get("ParentProcessId") != parent_pid):
        return None
    created, exited = binding.lifetime()
    if not launch["after"] <= created < leaf_info["created"] or (exited and exited < leaf_info["created"]):
        return None
    parent = dict(pid=parent_pid, created=created)
    if not runner.steam_candidate_proven(leaf, leaf_info, parent, runner.steam_launch_parent):
        return None
    owner = dict(pid=pid, created=leaf_info["created"], path=str(exe), hwnd=0, termination_authorized=True,
                 steam_action=chain["steam_action"], launcher_pid=parent_pid, launcher_created=parent["created"])
    return owner if desktop.same_process(owner) else None
