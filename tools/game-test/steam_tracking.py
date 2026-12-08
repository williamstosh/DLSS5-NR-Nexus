"""Read fresh Steam AppID ownership records without changing app options."""
import os
from pathlib import Path
import re


def log_start(steam_exe):
    logfile = Path(steam_exe).parent / "logs/gameprocess_log.txt"
    with logfile.open("rb") as stream:
        identity = os.fstat(stream.fileno())
    return dict(path=str(logfile), file_id=[identity.st_dev, identity.st_ino],
                offset=identity.st_size)


def new_tracking_record(marker, app_id, pid, required_argument):
    """Only a complete row appended to the same log after this request counts."""
    with Path(marker["path"]).open("rb") as stream:
        identity = os.fstat(stream.fileno())
        if ([identity.st_dev, identity.st_ino] != marker["file_id"]
                or identity.st_size < marker["offset"]):
            raise RuntimeError("Steam process log rotated during the startup window")
        stream.seek(marker["offset"])
        records = stream.read(1024 * 1024).splitlines(keepends=True)
    exact = re.compile(r"\bAppID " + re.escape(app_id) + r" adding PID " + str(pid)
                       + r" as a tracked process(?:\s|$)")
    argument = re.compile(r'(?<![^\s"])' + re.escape(required_argument) + r'(?=[\s"]|$)',
                          re.IGNORECASE)
    for block in records:
        if not block.endswith(b"\n"):
            break
        line = block.decode("utf-8", errors="replace").rstrip("\r\n")
        if exact.search(line) and argument.search(line):
            return line
    return None
