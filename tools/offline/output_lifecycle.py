"""Small lifecycle helper for offline test output directories."""

from __future__ import annotations

from datetime import datetime, timezone
import json
import os
import stat
import sys
from pathlib import Path
from typing import Any, Iterable


SCHEMA = "nr-nexus-test-output/1"
DEFAULT_BUDGET_BYTES = 10 * 1024 * 1024 * 1024
GAME_CAPTURE_KIND = "protected-game-capture"
CAPTURE_WORK = "capture-work"
CAPTURE_REVIEW = "capture-review"
PRIVATE_SCRATCH = "private-scratch"


def utc_now() -> str:
    return datetime.now(timezone.utc).isoformat()


def retention_mode() -> str:
    value = os.environ.get("NR_NEXUS_TEST_RETENTION", "Standard").casefold()
    return {"standard": "Standard", "full": "Full", "acceptance": "Acceptance"}.get(value, "Standard")


def budget_bytes() -> int:
    value = os.environ.get("NR_NEXUS_TEST_BUDGET_BYTES")
    if value is None or not value.strip():
        return DEFAULT_BUDGET_BYTES
    try:
        budget = int(value)
    except ValueError as error:
        raise ValueError("NR_NEXUS_TEST_BUDGET_BYTES must be a non-negative integer") from error
    if budget < 0:
        raise ValueError("NR_NEXUS_TEST_BUDGET_BYTES must be a non-negative integer")
    return budget


def _state_path(directory: Path) -> Path:
    return directory / "artifact-lifecycle.json"


def _read(directory: Path) -> dict[str, Any]:
    return json.loads(_state_path(directory).read_text(encoding="utf-8-sig"))


def _write(directory: Path, state: dict[str, Any]) -> None:
    marker = _state_path(directory)
    body = json.dumps(state, ensure_ascii=False, indent=2) + "\n"
    if state.get("artifactKind") != GAME_CAPTURE_KIND:
        marker.write_text(body, encoding="utf-8")
        return
    pending = marker.with_name(marker.name + ".pending")
    with pending.open("w", encoding="utf-8") as stream:
        stream.write(body)
    pending.replace(marker)


def _owner_active(pid: int) -> bool:
    if pid == os.getpid():
        return True
    if pid <= 0:
        return False
    if os.name == "nt":
        # os.kill(pid, 0) terminates other processes on Windows. Query a process
        # handle instead; access denial is conservatively treated as active.
        import ctypes
        from ctypes import wintypes

        kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        kernel.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
        kernel.OpenProcess.restype = wintypes.HANDLE
        kernel.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
        kernel.WaitForSingleObject.restype = wintypes.DWORD
        kernel.CloseHandle.argtypes = [wintypes.HANDLE]
        handle = kernel.OpenProcess(0x100000, False, pid)
        if not handle:
            return ctypes.get_last_error() != 87
        try:
            return kernel.WaitForSingleObject(handle, 0) != 0
        finally:
            kernel.CloseHandle(handle)
    try:
        os.kill(pid, 0)
    except (OSError, ProcessLookupError):
        return False
    return True


def _relative_file(directory: Path, path: Path) -> tuple[str, Path]:
    root = directory.resolve()
    candidate = path if path.is_absolute() else directory / path
    if _is_link(candidate) or any(_is_link(parent) for parent in candidate.parents if parent != directory):
        raise ValueError(f"lifecycle path is a link: {path}")
    candidate = candidate.resolve(strict=False)
    if not candidate.is_relative_to(root) or candidate == root:
        raise ValueError(f"lifecycle path escapes output directory: {path}")
    return candidate.relative_to(root).as_posix(), candidate


def initialize(directory: Path, *, game_capture: bool = False, outer_owner: str | None = None) -> None:
    directory = directory.resolve()
    if directory.exists():
        if any(directory.iterdir()):
            raise FileExistsError(f"Output already exists and is not empty: {directory}")
    else:
        directory.mkdir(parents=True)
    state = {
        "schema": SCHEMA,
        "runId": os.urandom(16).hex(),
        "ownerPid": os.getpid(),
        "mode": retention_mode(),
        "keepRawArtifacts": os.environ.get("NR_NEXUS_TEST_KEEP_RAW") == "1",
        "status": "Running",
        "startedUtc": utc_now(),
        "budgetBytes": budget_bytes(),
        "disposables": [],
        "retainedPaths": [],
        "cleanup": [],
        "cleanupErrors": [],
    }
    if game_capture:
        state["artifactKind"] = GAME_CAPTURE_KIND
        if outer_owner is not None:
            state["captureOuterOwner"] = outer_owner
    _write(directory, state)


def game_capture_layout() -> dict[str, str]:
    return {"lifecycle": GAME_CAPTURE_KIND, "intermediates": CAPTURE_WORK, "review_only": CAPTURE_REVIEW}


def open_game_capture(repository: Path, directory: Path, *, outer_owner: str | None = None) -> Path:
    """Register a fresh game output before staging originals or starting collectors."""
    repository = repository.resolve(strict=True)
    directory = Path(os.path.abspath(directory))
    roots = [repository / name for name in ("tmp", "artifacts")]
    if not any(directory.is_relative_to(root) and directory != root for root in roots):
        raise ValueError("Game output must be below this repository tmp/ or artifacts/")
    if any(_is_link(path) for path in (directory, *directory.parents)):
        raise ValueError(f"Game output crosses a reparse point: {directory}")
    initialize(directory, game_capture=True, outer_owner=outer_owner)
    return directory


def _add_disposables(directory: Path, state: dict[str, Any], paths: Iterable[Path]) -> None:
    records = state.setdefault("disposables", [])
    known = {item.get("path") for item in records}
    for path in paths:
        relative, _ = _relative_file(directory, path)
        if relative.casefold() == "artifact-lifecycle.json":
            raise ValueError("Cannot release the output lifecycle receipt")
        if relative not in known:
            records.append({"path": relative, "kind": "raw-readback"})
            known.add(relative)


def register_disposable(directory: Path, paths: Iterable[Path]) -> None:
    directory = directory.resolve()
    state = _read(directory)
    if state.get("status") != "Running" or state.get("ownerPid") != os.getpid():
        raise RuntimeError("disposable requires the active owner of an output directory")
    _add_disposables(directory, state, paths)
    _write(directory, state)


def register_private_scratch(directory: Path, name: str) -> Path:
    """Create and register a fresh direct child for an exporter's temporary files."""
    directory = directory.resolve()
    state = _read(directory)
    if state.get("status") != "Running" or state.get("ownerPid") != os.getpid():
        raise RuntimeError("private scratch requires the active output owner")
    relative, scratch = _relative_file(directory, Path(name))
    if relative != name or scratch.parent != directory:
        raise ValueError("private scratch must be a direct child of the output directory")
    scratch.mkdir()
    state["disposables"].append({"path": relative, "kind": PRIVATE_SCRATCH})
    _write(directory, state)
    return scratch


def _add_retained(directory: Path, state: dict[str, Any], paths: Iterable[Path]) -> None:
    for path in paths:
        relative, _ = _relative_file(directory, path)
        if relative not in state.setdefault("retainedPaths", []):
            state["retainedPaths"].append(relative)


def retain(directory: Path, paths: Iterable[Path]) -> None:
    state = _read(directory)
    if state.get("status") != "Running" or state.get("ownerPid") != os.getpid():
        raise RuntimeError("retained evidence requires the active output owner")
    _add_retained(directory, state, paths)
    _write(directory, state)


def _path_key(path: str) -> str:
    return os.path.normcase(path).replace(os.sep, "/")


def _is_retained(path: str, retained: tuple[str, ...]) -> bool:
    key = _path_key(path)
    return any(key == saved or key.startswith(saved.rstrip("/") + "/") for saved in retained)


def _release_file(path: Path, relative: str, state: dict[str, Any], kind: str) -> None:
    size = path.stat().st_size
    path.unlink()
    state.setdefault("cleanup", []).append({"path": relative, "bytes": size, "kind": kind})


def _release_private_scratch(directory: Path, scratch: Path, state: dict[str, Any], retained: tuple[str, ...]) -> bool:
    try:
        info = scratch.lstat()
    except FileNotFoundError:
        return True
    if (scratch.parent != directory or not stat.S_ISDIR(info.st_mode)
            or getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT):
        raise ValueError("expected a registered private scratch directory")
    for entry in scratch.iterdir():
        relative = entry.relative_to(directory).as_posix()
        if _is_retained(relative, retained):
            continue
        try:
            # iterdir gives direct children of this owned scratch. Inspect and
            # unlink the directory entry itself so resolution cannot select a target.
            info = entry.lstat()
            if (not stat.S_ISREG(info.st_mode)
                    or getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT):
                raise ValueError("expected a regular file in private scratch")
            entry.unlink()
            state.setdefault("cleanup", []).append({"path": relative, "bytes": info.st_size, "kind": PRIVATE_SCRATCH})
        except (OSError, ValueError) as error:
            state.setdefault("cleanupErrors", []).append({"path": relative, "error": str(error)})
    if any(scratch.iterdir()):
        return False
    scratch.rmdir()
    return True


def _cleanup(directory: Path, state: dict[str, Any]) -> None:
    if state.get("keepRawArtifacts") is True:
        return
    remaining = []
    retained = tuple(_path_key(saved) for saved in state.get("retainedPaths", []))
    for record in state.get("disposables", []):
        if _is_retained(record.get("path", ""), retained):
            remaining.append(record)
            continue
        try:
            recorded_path = Path(str(record.get("path", "")))
            kind = record.get("kind", "raw-readback")
            if kind == PRIVATE_SCRATCH:
                if recorded_path.name != str(recorded_path) or recorded_path.name == "..":
                    raise ValueError("private scratch must be a direct child of the output directory")
                if not _release_private_scratch(directory, directory / recorded_path, state, retained):
                    remaining.append(record)
                continue
            relative, path = _relative_file(directory, recorded_path)
            if not path.exists():
                continue
            if path.is_file():
                _release_file(path, relative, state, kind)
            else:
                remaining.append(record)
        except (OSError, ValueError) as error:
            state.setdefault("cleanupErrors", []).append({"path": record.get("path"), "error": str(error)})
            remaining.append(record)
    state["disposables"] = remaining


def finish(directory: Path, status: str) -> None:
    if status not in {"Passed", "Failed"}:
        raise ValueError("lifecycle status must be Passed or Failed")
    directory = directory.resolve()
    state = _read(directory)
    if state.get("artifactKind") == GAME_CAPTURE_KIND:
        raise RuntimeError("Protected game outputs need verified capture finalization")
    if state.get("status") != "Running":
        return
    _finish(directory, state, status)
    maintain(directory.parent)


def _finish(directory: Path, state: dict[str, Any], status: str) -> None:
    state["status"] = status
    _cleanup(directory, state)
    state["finishedUtc"] = utc_now()
    _write(directory, state)


def recover_orphaned_work(directory: Path, run_id: str, owner_pid: int) -> None:
    """Release one ordinary registered run after its exact owner has exited."""
    directory = Path(os.path.abspath(directory))
    if any(_is_link(path) for path in (_state_path(directory), directory, *directory.parents)):
        raise ValueError(f"Orphaned work crosses a reparse point: {directory}")
    state = _read(directory)
    if (state.get("schema"), state.get("runId"), state.get("ownerPid")) != (SCHEMA, run_id, owner_pid):
        raise ValueError("Orphaned work ownership changed")
    if state.get("artifactKind") == GAME_CAPTURE_KIND:
        raise RuntimeError("Protected game outputs need verified capture finalization")
    if state.get("status") == "Running" and not state.get("keepRawArtifacts") and not _owner_active(owner_pid):
        state.update(failureReason="owner process no longer exists", orphanedUtc=utc_now())
        _finish(directory, state, "Failed")


def _game_capture_state(directory: Path) -> tuple[Path, dict[str, Any]]:
    directory = Path(os.path.abspath(directory))
    if any(_is_link(path) for path in (directory, *directory.parents, _state_path(directory))):
        raise ValueError(f"Game output crosses a reparse point: {directory}")
    state = _read(directory)
    if state.get("schema") != SCHEMA or state.get("artifactKind") != GAME_CAPTURE_KIND:
        raise RuntimeError("Expected an exact registered game output")
    return directory, state


def require_open_game_capture(directory: Path) -> Path:
    """Require the controller to have registered this exact directory before writing."""
    directory, state = _game_capture_state(directory)
    if state.get("status") != "Running" or not _owner_active(int(state["ownerPid"])):
        raise RuntimeError("Capture requires an open run owned by a live controller")
    return directory


def resume_game_capture(directory: Path, *, collectors_stopped: bool, game_exited: bool,
                        originals_restored: bool) -> None:
    """Transfer a stopped controller's unfinished output after verified recovery."""
    directory, state = _game_capture_state(directory)
    if not all(value is True for value in (collectors_stopped, game_exited, originals_restored)):
        raise RuntimeError("Capture cleanup requires verified stop, exit and restoration")
    if (state.get("status") not in {"Running", "AwaitingRecovery"}
            or _owner_active(int(state["ownerPid"]))):
        raise RuntimeError("Expected an unfinished output with an exited controller")
    state.update(recoveredFromOwnerPid=state["ownerPid"], ownerPid=os.getpid(), status="Running")
    _write(directory, state)


def _capture_bucket_files(directory: Path, bucket: str) -> Iterable[Path]:
    _, path = _relative_file(directory, Path(bucket))
    if path.is_dir():
        yield from (file for file in _walk_paths(path) if not _is_link(file) and file.is_file())


def finish_game_capture(directory: Path, status: str, *, collectors_stopped: bool,
                        game_exited: bool, originals_restored: bool,
                        disposables: Iterable[Path] = (), retained: Iterable[Path] = (),
                        review_only: Iterable[Path] = ()) -> bool:
    """Only the game controller can verify its collectors, process and restoration."""
    if status not in {"Passed", "Failed"}:
        raise ValueError("lifecycle status must be Passed or Failed")
    directory, state = _game_capture_state(directory)
    if (state.get("status") not in {"Running", "AwaitingRecovery"}
            or state.get("ownerPid") != os.getpid()):
        raise RuntimeError("Only the active protected game controller can finalize an open run")
    checks = {"collectorsStopped": collectors_stopped is True, "gameExited": game_exited is True,
              "originalsRestored": originals_restored is True}
    state["captureCleanupChecks"] = checks
    if not all(checks.values()):
        state["status"] = "AwaitingRecovery"
        _write(directory, state)
        return False
    _add_retained(directory, state, retained)
    _add_disposables(directory, state, disposables)
    if state.get("keepRawArtifacts") is not True:
        # Writing below capture-work explicitly marks those files as transient.
        _add_disposables(directory, state, _capture_bucket_files(directory, CAPTURE_WORK))
    # Older collectors and deferred reducers may have exact output names outside the review bucket.
    review_files = []
    for candidate in review_only:
        relative, absolute = _relative_file(directory, candidate)
        if (absolute.exists() and not absolute.is_file()) or relative.casefold() == "artifact-lifecycle.json":
            raise ValueError(f"Review-only output must be a specific file: {candidate}")
        review_files.append(relative)
    if review_files:
        state["captureReviewPaths"] = review_files
    if review_files or any(_capture_bucket_files(directory, CAPTURE_REVIEW)):
        state["captureReviewStatus"] = "Pinned" if state.get("keepRawArtifacts") else "AwaitingReview"
    state.update(status=status, finishedUtc=utc_now())
    _release_game_capture_work(directory, state)
    return True


def _ordinary_game_disposables(state: dict[str, Any]) -> list[dict[str, Any]]:
    review_paths = {_path_key(path) for path in state.get("captureReviewPaths", [])}
    return [item for item in state.get("disposables", [])
            if _path_key(item["path"]) not in review_paths and not _path_key(item["path"]).startswith(CAPTURE_REVIEW + "/")]


def _release_game_capture_work(directory: Path, state: dict[str, Any]) -> dict[str, Any]:
    if state.get("keepRawArtifacts") is True:
        state["captureWorkCleanupStatus"] = "Pinned"
        _write(directory, state)
        return {"work_cleanup": "Pinned", "cleanup_errors": []}

    # Review material wins if an existing collector also registered it as disposable.
    state["disposables"] = _ordinary_game_disposables(state)
    # Save the verified outcome, pending cleanup and file inventory before unlinking.
    state["captureWorkCleanupStatus"] = "ReleasePending"
    _write(directory, state)
    before = len(state["cleanupErrors"])
    _cleanup(directory, state)
    errors = state["cleanupErrors"][before:]
    state["captureWorkCleanupStatus"] = "ReleasePending" if errors else "Released"
    _write(directory, state)
    return {"work_cleanup": state["captureWorkCleanupStatus"], "cleanup_errors": errors}


def retry_game_capture_work(directory: Path) -> dict[str, Any]:
    """Retry a verified run's ordinary cleanup without changing its test outcome."""
    directory, state = _game_capture_state(directory)
    if (state.get("status") not in {"Passed", "Failed"} or _owner_active(int(state["ownerPid"]))
            or not _verified_capture_cleanup(state)):
        raise RuntimeError("Capture cleanup retry requires verified recovery and an exited controller")
    disposition = state.get("captureWorkCleanupStatus")
    if disposition == "ReleasePending" or (disposition is None and state.get("cleanupErrors")):
        if state.get("captureReviewStatus") == "ReleasePending":
            raise RuntimeError("Committed review release is waiting for its own continuation")
        return _release_game_capture_work(directory, state)
    return {"work_cleanup": disposition or "Released", "cleanup_errors": []}


def _verified_capture_cleanup(state: dict[str, Any]) -> bool:
    checks = state.get("captureCleanupChecks", {})
    return all(checks.get(key) is True for key in ("collectorsStopped", "gameExited", "originalsRestored"))


def close_game_capture_review(directory: Path) -> dict[str, Any]:
    """Release only one finished run's explicitly review-only raw material."""
    directory, state = _game_capture_state(directory)
    if (state.get("status") not in {"Passed", "Failed"} or _owner_active(int(state["ownerPid"]))
            or not _verified_capture_cleanup(state)):
        raise RuntimeError("Capture has no verified exit and restoration from an exited controller")
    if state.get("captureWorkCleanupStatus") == "ReleasePending":
        work = retry_game_capture_work(directory)
        if work["work_cleanup"] == "ReleasePending":
            return {"status": "ReleasePending", "releasedFiles": 0, "releasedBytes": 0,
                    "errors": work["cleanup_errors"]}
        state = _read(directory)
    review = state.get("captureReviewStatus", "NotRequested")
    if review in {"Pinned", "NotRequested", "Released"}:
        return {"status": review, "releasedFiles": 0, "releasedBytes": 0}
    if review not in {"AwaitingReview", "ReleasePending"}:
        raise RuntimeError(f"Unexpected capture review status: {review}")

    # Keep earlier disposables separate: this operation is scoped to CAPTURE_REVIEW.
    review_paths = state.get("captureReviewPaths", [])
    old_disposables = _ordinary_game_disposables(state)
    state["disposables"] = []
    before = len(state["cleanup"])
    errors = len(state["cleanupErrors"])
    _add_disposables(directory, state, _capture_bucket_files(directory, CAPTURE_REVIEW))
    _add_disposables(directory, state, (Path(path) for path in review_paths))
    state["captureReviewStatus"] = "ReleasePending"
    _write(directory, {**state, "disposables": old_disposables + state["disposables"]})
    _cleanup(directory, state)
    state["disposables"] = old_disposables + state["disposables"]
    released = state["cleanup"][before:]
    if len(state["cleanupErrors"]) == errors:
        state["captureReviewStatus"] = "Released"
        state["captureReviewClosedUtc"] = utc_now()
    _write(directory, state)
    return {"status": state["captureReviewStatus"], "releasedFiles": len(released),
            "releasedBytes": sum(item["bytes"] for item in released),
            "errors": state["cleanupErrors"][errors:]}


def _tree_bytes(root: Path) -> int:
    total = 0
    pending = [os.fspath(root)]
    while pending:
        try:
            with os.scandir(pending.pop()) as entries:
                for entry in entries:
                    try:
                        if entry.is_symlink() or (hasattr(entry, "is_junction") and entry.is_junction()):
                            continue
                        if entry.is_dir(follow_symlinks=False):
                            pending.append(entry.path)
                        else:
                            total += entry.stat(follow_symlinks=False).st_size
                    except OSError:
                        continue
        except OSError:
            continue
    return total


def maintain_workspace(repository: Path) -> dict[str, int]:
    """Share one capacity budget across tmp/ and artifacts/ at top-level entry points."""
    roots = [repository / name for name in ("tmp", "artifacts")]
    limit = budget_bytes()
    sizes = [_tree_bytes(root) if root.is_dir() else 0 for root in roots]
    for index, root in enumerate(roots):
        capacity = max(1, limit - (sum(sizes) - sizes[index])) if limit > 0 and sum(sizes) > limit else 0
        maintain(root, limit=capacity)
        sizes[index] = _tree_bytes(root) if root.is_dir() else 0
    if limit > 0 and sum(sizes) > limit:
        print(f"Test outputs remain above the shared budget: {sum(sizes)} / {limit} bytes; "
              "active runs, recovery backups, retained evidence and unmanaged directories are protected.",
              file=sys.stderr)
    return {"budgetBytes": limit, "bytes": sum(sizes)}


def _is_link(path: Path) -> bool:
    return path.is_symlink() or (hasattr(path, "is_junction") and path.is_junction())


def _walk_paths(root: Path) -> Iterable[Path]:
    # Path.rglob follows Windows junctions, including links back to this checkout.
    for directory, folders, files in os.walk(root, followlinks=False):
        for name in folders + files:
            yield Path(directory) / name
        folders[:] = [name for name in folders if not _is_link(Path(directory) / name)]


def _compact(directory: Path, state: dict[str, Any]) -> None:
    """Drop bulk run artifacts without relying on the disposable-file list."""
    if (state.get("keepRawArtifacts") is True or state.get("artifactKind") == GAME_CAPTURE_KIND
            or (directory / "build-manifest.json").is_file()):
        return
    items = list(_walk_paths(directory))
    if _is_link(directory) or any(_is_link(path) for path in items):
        raise ValueError("budget cleanup refuses reparse points")
    captures = {path.parent for path in items if path.name == "captures.json"}
    keep = list(state.get("retainedPaths", []))
    for marker in (path for path in items if path.name == "artifact-lifecycle.json"):
        nested = _read(marker.parent)
        if (nested.get("schema") != SCHEMA or nested.get("keepRawArtifacts") is True
                or nested.get("artifactKind") == GAME_CAPTURE_KIND or _owner_active(int(nested.get("ownerPid", 0)))):
            return
        for saved in nested.get("retainedPaths", []):
            relative, _ = _relative_file(directory, marker.parent / saved)
            keep.append(relative)
        if (marker.parent / "build-manifest.json").is_file():
            keep.append(marker.parent.relative_to(directory).as_posix())
    for failure in (path for path in items if path.name == "failure.json"):
        capture = json.loads(failure.read_text(encoding="utf-8-sig"))
        keep.extend([failure.relative_to(directory).as_posix(),
                     failure.with_suffix(".rgba").relative_to(directory).as_posix()])
        if capture.get("atlas_file"):
            relative, _ = _relative_file(directory, failure.parent / capture["atlas_file"])
            keep.append(relative)
    evidence = {".json", ".jsonl", ".log", ".txt", ".md", ".csv", ".ini", ".xml", ".settings",
                ".py", ".ps1", ".cpp", ".h", ".hpp"}
    for path in items:
        if not path.is_file():
            continue
        relative = path.relative_to(directory).as_posix()
        if any(relative == saved or relative.startswith(saved.rstrip("/") + "/") for saved in keep):
            continue
        if any(part in {"inputs", "runner", "source", "failure-sample", "backup", "protected"}
               for part in path.relative_to(directory).parts[:-1]):
            continue
        mesh = path.parent in captures and path.suffix in {".json", ".rgba"}
        if path.name == "artifact-lifecycle.json" or (not mesh and path.suffix.lower() in evidence):
            continue
        state.setdefault("disposables", []).append({"path": relative, "kind": "budget-intermediate"})
    _cleanup(directory, state)


def maintain(root: Path, limit: int | None = None) -> None:
    root = root.resolve()
    if not root.is_dir():
        return
    limit = budget_bytes() if limit is None else limit
    states: list[tuple[Path, dict[str, Any]]] = []
    markers = [path for path in _walk_paths(root) if path.name == "artifact-lifecycle.json"]
    protected = []
    ancestor_markers = [parent / "artifact-lifecycle.json" for parent in root.parents
                        if (parent / "artifact-lifecycle.json").is_file()]
    for marker in markers + ancestor_markers:
        try:
            state = _read(marker.parent)
            # Controller death is not evidence the game, collectors or protected originals are safe.
            if (state.get("schema") != SCHEMA or state.get("keepRawArtifacts") is True
                    or state.get("artifactKind") == GAME_CAPTURE_KIND or _owner_active(int(state.get("ownerPid", 0)))):
                protected.append(marker.parent)
        except (OSError, ValueError):
            protected.append(marker.parent)
    for marker in markers:
        if marker.is_symlink() or not marker.is_file():
            continue
        directory = marker.parent
        if any(saved.is_relative_to(directory) or directory.is_relative_to(saved) for saved in protected):
            continue
        if any(_is_link(path) for path in (directory, *directory.parents)):
            continue
        try:
            state = _read(directory)
        except (OSError, json.JSONDecodeError):
            continue
        if state.get("schema") != SCHEMA:
            continue
        if state.get("status") == "Running":
            if _owner_active(int(state.get("ownerPid", 0))):
                continue
            state["status"] = "Failed"
            state["failureReason"] = "owner process no longer exists"
            state["orphanedUtc"] = utc_now()
        elif _owner_active(int(state.get("ownerPid", 0))):
            continue
        _cleanup(directory, state)
        state["lastMaintenanceUtc"] = utc_now()
        _write(directory, state)
        if state.get("status") in {"Passed", "Failed"}:
            states.append((directory, state))
    if limit <= 0:
        return
    size = _tree_bytes(root)
    for directory, state in sorted(states, key=lambda item: item[1].get("startedUtc", "")):
        if size <= limit:
            break
        if any(directory.is_relative_to(saved) for saved in protected):
            continue
        if state.get("keepRawArtifacts") is True:
            continue
        try:
            state = _read(directory)
            if state.get("keepRawArtifacts") is True or _owner_active(int(state.get("ownerPid", 0))):
                continue
            before = _tree_bytes(directory)
            _compact(directory, state)
            state["budgetCleanupUtc"] = utc_now()
            _write(directory, state)
            size -= before - _tree_bytes(directory)
        except (OSError, ValueError) as error:
            state.setdefault("cleanupErrors", []).append({"path": ".", "error": str(error)})
            _write(directory, state)
