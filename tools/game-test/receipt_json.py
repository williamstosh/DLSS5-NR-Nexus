"""Atomically publish small run receipts even while a Windows reader polls."""
import json
import os
from pathlib import Path
import time


def write_json(path, value, *, suffix=".tmp", newline=False):
    temporary = Path(str(path) + suffix)
    serialized = json.dumps(value, ensure_ascii=False, indent=2)
    temporary.write_text(serialized + ("\n" if newline else ""), encoding="utf-8")
    deadline = None
    while True:
        try:
            os.replace(temporary, path)
            return
        except PermissionError as error:
            # Windows readers without FILE_SHARE_DELETE can briefly block replacement.
            if getattr(error, "winerror", None) not in (5, 32):
                raise
            now = time.monotonic()
            if deadline is None:
                deadline = now + .5
            remaining = deadline - now
            if remaining <= 0:
                raise
            time.sleep(min(.025, remaining))
