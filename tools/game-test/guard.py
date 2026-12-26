"""Windows protection and restoration for explicitly enumerated game files.

Only listed files are protected. Callers must keep their parent directories
stable and stop game processes before leaving either context. ProtectedFiles
preserves immutable input; restorable_settings permits ordinary game writes
and restores the original configuration. Partial backups survive failures.
"""

import ctypes
from contextlib import contextmanager
from ctypes import wintypes
import hashlib
import json
import os
from pathlib import Path
import stat

from receipt_json import write_json


GENERIC_READ = 0x80000000
GENERIC_WRITE = 0x40000000
DELETE = 0x00010000
CREATE_NEW = 1
FILE_SHARE_READ = 0x00000001
FILE_SHARE_WRITE = 0x00000002
FILE_SHARE_DELETE = 0x00000004
OPEN_EXISTING = 3
FILE_FLAG_OPEN_REPARSE_POINT = 0x00200000
FILE_ATTRIBUTE_REPARSE_POINT = 0x400
FILE_ATTRIBUTE_DIRECTORY = 0x10
INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value


class _FileInfo(ctypes.Structure):
    _fields_ = [
        ("attributes", wintypes.DWORD),
        ("created", wintypes.FILETIME),
        ("accessed", wintypes.FILETIME),
        ("written", wintypes.FILETIME),
        ("volume", wintypes.DWORD),
        ("size_high", wintypes.DWORD),
        ("size_low", wintypes.DWORD),
        ("links", wintypes.DWORD),
        ("index_high", wintypes.DWORD),
        ("index_low", wintypes.DWORD),
    ]


if os.name == "nt":
    _kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    _kernel.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD,
                                   wintypes.DWORD, ctypes.c_void_p,
                                   wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
    _kernel.CreateFileW.restype = wintypes.HANDLE
    _kernel.CloseHandle.argtypes = [wintypes.HANDLE]
    _kernel.CloseHandle.restype = wintypes.BOOL
    _kernel.GetFileInformationByHandle.argtypes = [
        wintypes.HANDLE, ctypes.POINTER(_FileInfo)]
    _kernel.GetFileInformationByHandle.restype = wintypes.BOOL
    _kernel.SetFilePointerEx.argtypes = [wintypes.HANDLE, ctypes.c_longlong,
                                        ctypes.c_void_p, wintypes.DWORD]
    _kernel.SetFilePointerEx.restype = wintypes.BOOL
    _kernel.ReadFile.argtypes = [wintypes.HANDLE, ctypes.c_void_p,
                                wintypes.DWORD, ctypes.POINTER(wintypes.DWORD),
                                ctypes.c_void_p]
    _kernel.ReadFile.restype = wintypes.BOOL
    _kernel.WriteFile.argtypes = _kernel.ReadFile.argtypes
    _kernel.WriteFile.restype = wintypes.BOOL
    _kernel.SetEndOfFile.argtypes = [wintypes.HANDLE]
    _kernel.SetEndOfFile.restype = wintypes.BOOL
    _kernel.FlushFileBuffers.argtypes = [wintypes.HANDLE]
    _kernel.FlushFileBuffers.restype = wintypes.BOOL
    _kernel.SetFileTime.argtypes = [wintypes.HANDLE, ctypes.c_void_p, ctypes.c_void_p,
                                   ctypes.POINTER(wintypes.FILETIME)]
    _kernel.SetFileTime.restype = wintypes.BOOL
    _kernel.SetFileInformationByHandle.argtypes = [wintypes.HANDLE, ctypes.c_int,
                                                  ctypes.c_void_p, wintypes.DWORD]
    _kernel.SetFileInformationByHandle.restype = wintypes.BOOL


def _plain_path(path, *, file=False):
    # Do not resolve(): doing so would hide symlinks/junctions from inspection.
    path = Path(os.path.abspath(os.fspath(path)))
    for part in (*reversed(path.parents), path):
        try:
            info = part.lstat()
        except FileNotFoundError:
            if file:
                raise
            continue
        if stat.S_ISLNK(info.st_mode) or (
                getattr(info, "st_file_attributes", 0) & FILE_ATTRIBUTE_REPARSE_POINT):
            raise ValueError("Reparse points are forbidden: {}".format(part))
    if file and not stat.S_ISREG(path.stat().st_mode):
        raise ValueError("Expected an existing regular file: {}".format(path))
    return path


def _open_reader(path, share=FILE_SHARE_READ):
    _plain_path(path, file=True)
    handle = _kernel.CreateFileW(str(path), GENERIC_READ, share,
                                 None, OPEN_EXISTING,
                                 FILE_FLAG_OPEN_REPARSE_POINT, None)
    if handle == INVALID_HANDLE_VALUE:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        info = _FileInfo()
        if not _kernel.GetFileInformationByHandle(handle, ctypes.byref(info)):
            raise ctypes.WinError(ctypes.get_last_error())
        if info.attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY):
            raise ValueError("Expected a plain file: {}".format(path))
        _plain_path(path, file=True)
        return handle, (info.volume, info.index_high, info.index_low)
    except BaseException:
        _kernel.CloseHandle(handle)
        raise


def _stream(handle, destination=None):
    if not _kernel.SetFilePointerEx(handle, 0, None, 0):
        raise ctypes.WinError(ctypes.get_last_error())
    digest = hashlib.sha256()
    size = 0
    buffer = ctypes.create_string_buffer(1024 * 1024)
    count = wintypes.DWORD()
    while True:
        if not _kernel.ReadFile(handle, buffer, len(buffer), ctypes.byref(count), None):
            raise ctypes.WinError(ctypes.get_last_error())
        if not count.value:
            return digest.hexdigest(), size
        chunk = buffer.raw[:count.value]
        digest.update(chunk)
        size += len(chunk)
        if destination is not None:
            destination.write(chunk)


def _backup_hash(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def _read_mutable(path, output=None):
    handle, _ = _open_reader(path, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE)
    try:
        return _stream(handle, output)
    finally:
        _kernel.CloseHandle(handle)


@contextmanager
def snapshot_updates(paths, directory):
    """Back up existing live metadata, then observe it without restoring stale state."""
    if not paths:
        yield
        return
    directory = _plain_path(directory)
    directory.mkdir(parents=True, exist_ok=False)
    before = []
    for index, raw in enumerate(paths):
        path = Path(raw)
        backup = directory / f'{index:06d}.bin'
        with backup.open('xb') as output:
            digest, size = _read_mutable(path, output)
        if _backup_hash(backup) != digest or _read_mutable(path) != (digest, size):
            raise RuntimeError(f'Mutable file changed while backing up: {path}')
        before.append(dict(path=str(path), backup_path=str(backup), sha256=digest, size=size))
    (directory / 'before.json').write_text(json.dumps(before, indent=2), encoding='utf-8')
    try:
        yield
    finally:
        after = []
        for entry in before:
            try:
                digest, size = _read_mutable(Path(entry['path']))
                status = 'unchanged' if digest == entry['sha256'] else 'updated'
            except FileNotFoundError:
                digest, size, status = None, None, 'removed'
            after.append(dict(path=entry['path'], status=status, sha256=digest, size=size))
        (directory / 'after.json').write_text(json.dumps(after, indent=2), encoding='utf-8')


class ProtectedFiles:
    """Hold read-only sharing locks, verified backups, and exit hash checks.

    ``manifest`` is a list of dictionaries with path, backup_path, sha256,
    size, and verified fields. manifest.json is written only after all backup
    files have been independently hashed. Instances are single-use.
    """

    def __init__(self, paths, backup_dir):
        if os.name != "nt":
            raise OSError("ProtectedFiles requires Windows")
        self._paths = list(paths)
        self._backup_dir = backup_dir
        self._handles = []
        self._manifest = []
        self._used = False

    @property
    def manifest(self):
        return [dict(entry) for entry in self._manifest]

    def _empty_destination(self):
        directory = _plain_path(self._backup_dir)
        if directory.exists() and (not directory.is_dir() or any(directory.iterdir())):
            raise FileExistsError("Backup directory must be absent or empty: {}".format(directory))
        return directory

    def _release(self):
        errors = []
        while self._handles:
            _, handle, _ = self._handles.pop()
            if not _kernel.CloseHandle(handle):
                errors.append(ctypes.WinError(ctypes.get_last_error()))
        if errors:
            raise errors[0]

    def __enter__(self):
        if self._used:
            raise RuntimeError("ProtectedFiles instances are single-use")
        self._used = True
        try:
            self._empty_destination()
            for raw_path in self._paths:
                path = _plain_path(raw_path, file=True)
                handle, identity = _open_reader(path)
                self._handles.append((path, handle, identity))
            directory = self._empty_destination()
            directory.mkdir(parents=True, exist_ok=True)
            _plain_path(directory)
            entries = []
            for index, (path, handle, _) in enumerate(self._handles):
                backup = directory / ("{:06d}.bin".format(index))
                with backup.open("xb") as output:
                    digest, size = _stream(handle, output)
                    output.flush()
                    os.fsync(output.fileno())
                if _backup_hash(backup) != digest or backup.stat().st_size != size:
                    raise RuntimeError("Backup verification failed: {}".format(backup))
                entries.append(dict(path=str(path), backup_path=str(backup),
                                    sha256=digest, size=size, verified=True))
            with (directory / "manifest.json").open("x", encoding="utf-8") as output:
                json.dump(entries, output, indent=2, ensure_ascii=True)
                output.write("\n")
                output.flush()
                os.fsync(output.fileno())
            self._manifest = entries
            return self
        except BaseException:
            self._release()
            raise

    def __exit__(self, exc_type, exc_value, traceback):
        try:
            for (path, handle, identity), entry in zip(self._handles, self._manifest):
                current, current_identity = _open_reader(path)
                try:
                    if (current_identity != identity or
                            _stream(handle) != (entry["sha256"], entry["size"]) or
                            _stream(current) != (entry["sha256"], entry["size"])):
                        raise RuntimeError("Protected file changed: {}".format(path))
                finally:
                    _kernel.CloseHandle(current)
        finally:
            self._release()
        return False

def _config_handle(path, access, disposition):
    # Restoration is performed through the verified, exclusive file handle,
    # never through a path reopened after an independent hash check.
    _plain_path(path)
    handle = _kernel.CreateFileW(str(path), access, 0, None, disposition,
                                 FILE_FLAG_OPEN_REPARSE_POINT, None)
    if handle == INVALID_HANDLE_VALUE:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        info = _FileInfo()
        if not _kernel.GetFileInformationByHandle(handle, ctypes.byref(info)):
            raise ctypes.WinError(ctypes.get_last_error())
        if info.attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY) or info.links != 1:
            raise ValueError(f"Expected an independent plain game configuration: {path}")
        _plain_path(path, file=True)
        return handle
    except BaseException:
        _kernel.CloseHandle(handle)
        raise


def _capture_post_run(handle, destination, record, publish):
    """Preserve current contents under the same exclusive handle used to restore."""
    if handle is None:
        record.update(observed_status="absent", observed_sha256=None, observed_size=None)
    else:
        info = _FileInfo()
        if not _kernel.GetFileInformationByHandle(handle, ctypes.byref(info)):
            raise ctypes.WinError(ctypes.get_last_error())
        with destination.open("xb") as output:
            digest, size = _stream(handle, output)
            output.flush()
            os.fsync(output.fileno())
        if _backup_hash(destination) != digest or destination.stat().st_size != size:
            raise RuntimeError(f"Post-run configuration backup verification failed: {destination}")
        written = (info.written.dwHighDateTime << 32) | info.written.dwLowDateTime
        record.update(observed_status="existing", observed_sha256=digest, observed_size=size,
                      observed_mtime_ns=(written - 116444736000000000) * 100,
                      observed_backup_path=str(destination))
    # The receipt and verified post-run copy must both exist before writing
    # or deleting the current path; a closed external writer is not inferable
    # from file contents. The explicitly registered test scope is restored
    # automatically, with both versions available for recovery.
    publish()


def _restore_config(entry, destination, record, publish, verify_held=None):
    def capture(handle):
        _capture_post_run(handle, destination, record, publish)
        if verify_held is not None:
            verify_held(entry, record, handle)

    path = _plain_path(entry["path"])
    exists = path.exists()
    if entry["status"] == "absent":
        if exists:
            handle = _config_handle(path, DELETE | GENERIC_READ, OPEN_EXISTING)
            try:
                capture(handle)
                # Mark the identity we actually hold, not a subsequent
                # pathname that another process might have replaced.
                delete = ctypes.c_ubyte(1)
                if not _kernel.SetFileInformationByHandle(handle, 4, ctypes.byref(delete), 1):
                    raise ctypes.WinError(ctypes.get_last_error())
            finally:
                _kernel.CloseHandle(handle)
            if path.exists():
                raise RuntimeError(f"New configuration was recreated during recovery: {path}")
        else:
            capture(None)
        record.update(restored=True, status="absent")
        return

    backup = Path(entry["backup_path"])
    if _backup_hash(backup) != entry["sha256"] or backup.stat().st_size != entry["size"]:
        raise RuntimeError(f"Game configuration backup changed: {backup}")
    if not exists:
        capture(None)
        # The configuration and its directory existed before this run.
        # Recreate only that original path if the game removed it.
        path.parent.mkdir(parents=True, exist_ok=True)
        _plain_path(path.parent)
    if exists and path.stat().st_file_attributes & stat.FILE_ATTRIBUTE_READONLY:
        # An unchanged player-locked config needs verification, not write access.
        handle = _config_handle(path, GENERIC_READ, OPEN_EXISTING)
        try:
            capture(handle)
            if (record["observed_sha256"], record["observed_size"], record["observed_mtime_ns"]) != (
                    entry["sha256"], entry["size"], entry["mtime_ns"]):
                raise RuntimeError(f"Read-only game configuration differs from its backup: {path}")
        finally:
            _kernel.CloseHandle(handle)
        current = path.stat()
        record.update(restored=True, status="restored",
                      identity_same=(current.st_dev, current.st_ino) == tuple(entry["identity"]))
        return
    handle = _config_handle(path, GENERIC_READ | GENERIC_WRITE, OPEN_EXISTING if exists else CREATE_NEW)
    try:
        if exists:
            capture(handle)
        if (record["observed_sha256"], record["observed_size"]) != (entry["sha256"], entry["size"]):
            if not _kernel.SetFilePointerEx(handle, 0, None, 0):
                raise ctypes.WinError(ctypes.get_last_error())
            with backup.open("rb") as source:
                for chunk in iter(lambda: source.read(1024 * 1024), b""):
                    count = wintypes.DWORD()
                    if (not _kernel.WriteFile(handle, chunk, len(chunk), ctypes.byref(count), None)
                            or count.value != len(chunk)):
                        raise OSError(f"Could not restore all configuration bytes: {path}")
            if not _kernel.SetEndOfFile(handle) or not _kernel.FlushFileBuffers(handle):
                raise ctypes.WinError(ctypes.get_last_error())
        if _stream(handle) != (entry["sha256"], entry["size"]):
            raise RuntimeError(f"Configuration restoration hash mismatch: {path}")
        # FILETIME is a 100 ns offset from 1601, not the POSIX epoch.
        written = entry["mtime_ns"] // 100 + 116444736000000000
        ft = wintypes.FILETIME(written & 0xffffffff, written >> 32)
        if not _kernel.SetFileTime(handle, None, None, ctypes.byref(ft)):
            raise ctypes.WinError(ctypes.get_last_error())
        info = _FileInfo()
        if not _kernel.GetFileInformationByHandle(handle, ctypes.byref(info)):
            raise ctypes.WinError(ctypes.get_last_error())
        if ((info.written.dwHighDateTime << 32) | info.written.dwLowDateTime) != written:
            raise RuntimeError(f"Configuration restoration timestamp mismatch: {path}")
    finally:
        _kernel.CloseHandle(handle)
    current = path.stat()
    record.update(restored=True, status="restored",
                  identity_same=(current.st_dev, current.st_ino) == tuple(entry["identity"]))


@contextmanager
def restorable_settings(paths, directory, before_restore=None, *, verify_held=None):
    """Back up explicitly identified game settings; permit normal game writes.

    Unlike mutable cloud/launcher metadata, these settings are restored to the
    exact pre-run contents (or absence). The caller owns process exit recovery.
    Optional verify_held(entry, record, handle) runs after preserving the current
    bytes, before mutation, while the exclusive handle (None for absence) is held.
    """
    if not paths:
        try:
            yield
        finally:
            if before_restore is not None:
                before_restore()
        return
    directory = _plain_path(directory)
    directory.mkdir(parents=True, exist_ok=False)
    paths = list(dict.fromkeys(_plain_path(p) for p in paths))
    existing = []
    absent = []
    for path in paths:
        try:
            info = _plain_path(path, file=True).stat()
        except FileNotFoundError:
            absent.append(dict(path=str(path), status="absent"))
            continue
        if info.st_nlink != 1:
            raise ValueError(f"Expected an independent game configuration: {path}")
        existing.append(path)
    # The original read locks are held only during this verified snapshot.
    with ProtectedFiles(existing, directory / "backup") as snapshot:
        entries = []
        for item in snapshot.manifest:
            info = Path(item["path"]).stat()
            entries.append(dict(item, status="existing", mtime_ns=info.st_mtime_ns,
                                identity=[info.st_dev, info.st_ino]))
        entries += absent
        (directory / "before.json").write_text(json.dumps(entries, indent=2), encoding="utf-8")
    try:
        yield
    finally:
        try:
            if before_restore is not None:
                before_restore()
        except BaseException as error:
            pending = [dict(path=item["path"], restored=False, error=repr(error)) for item in entries]
            (directory / "after.json").write_text(json.dumps(pending, indent=2), encoding="utf-8")
            raise
        post_run = directory / "after-backup"
        results = [dict(path=item["path"], restored=False, status="pending") for item in entries]

        def publish():
            write_json(directory / "after.json", results)

        errors = []
        post_run.mkdir(exist_ok=False)
        publish()
        for index, (item, record) in enumerate(zip(entries, results)):
            try:
                _restore_config(item, post_run / f"{index:06d}.bin", record, publish, verify_held)
            except Exception as error:
                record.update(error=repr(error), status="recovery_failed")
                errors.append(error)
            publish()
        if errors:
            raise RuntimeError(f"Game configuration recovery incomplete; backups: {directory}") from errors[0]
