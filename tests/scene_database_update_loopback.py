# Copyright (C) 2026. SPDX-License-Identifier: MIT
"""Exercise the add-on's Windows update contract without an external endpoint."""
from concurrent.futures import ThreadPoolExecutor
from hashlib import sha256
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
from queue import Queue
from subprocess import run
import sys
from tempfile import TemporaryDirectory
from threading import Event, Thread

from scene_database_validate import fixture

ROUTE = "/williamstosh/NR-Nexus-Database/main/dist/scene-feed.json"
EXE = Path(sys.argv[1]).resolve(strict=True)
REPLIES = Queue()
REQUESTS = Queue()


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        REQUESTS.put((self.path, self.headers))
        if self.path != ROUTE or REPLIES.empty():
            self.send_error(404)
            return
        status, body, headers, gate = REPLIES.get_nowait()
        if gate:
            gate[0].set()
            if not gate[1].wait(10):
                self.send_error(503)
                return
        self.send_response(status)
        for name, value in headers:
            self.send_header(name, value)
        if not any(name.lower() == "content-length" for name, _ in headers):
            self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def encode(doc):
    return (json.dumps(doc, ensure_ascii=False, sort_keys=True, separators=(",", ":")) + "\n").encode()


BASE = fixture()
RULE = dict(BASE["rules"][0], match={"ratio": 0.75, "name": "场景"})
MEASURED = BASE["reports"][0]
REPORT = dict(MEASURED, report_id="first", notes="测试", metrics={"frames": 1})
REVOKED = dict(rule_id=RULE["rule_id"], revision=1, reason="withdrawn")


def catalog(version, **changes):
    doc = dict(BASE, data_version=version, reports=[MEASURED, REPORT], rules=[RULE])
    doc.update(changes)
    if not doc["rules"]:
        doc["games"] = [dict(BASE["games"][0], rule_ids=[])]
    return encode(doc)


def test(root, port):
    installed = root / "game" / "NR-Nexus" / "Database" / "scene-feed.json"
    cache = root / "Database" / "scene-feed.json"
    stamp = cache.with_suffix(".etag")

    def invoke(*args):
        proc = run([EXE, *args], cwd=root, capture_output=True, timeout=15, check=True)
        return json.loads(proc.stdout)

    def check_local(version, cached):
        actual = invoke("load")
        assert actual == dict(state="LOCAL", loaded=version, cached=cached), actual

    def check_request(tag):
        path, headers = REQUESTS.get(timeout=1)
        assert path == ROUTE and headers["Accept"] == "application/json", (path, headers)
        assert headers.get_all("If-None-Match", []) == ([tag] if tag else []), headers
        assert not any(name in headers for name in ("Cookie", "Authorization", "Referer")), headers

    def check(body, state, loaded, *, tag=None, status=200, headers=()):
        REPLIES.put((status, body, headers, None))
        actual = invoke(port)
        check_request(tag)
        assert REQUESTS.empty() and REPLIES.empty(), "unexpected retry or redirect"
        assert actual["state"] == state and actual["loaded"] == loaded, actual
        if state in ("CURRENT", "UPDATED"):
            assert actual["version"] == loaded, actual
        if state == "FAILED":
            assert actual["error"], actual
        assert not list(cache.parent.glob("*.tmp"))
        return actual

    assert invoke("schedule") == dict(first=True, reserved=True, success=True, retry=True, intervals=True)
    check_local(0, False)
    installed.parent.mkdir(parents=True)
    installed.write_bytes(catalog(1))
    check_local(1, False)
    assert invoke(port, "cancel")["state"] == "CANCELLED" and REQUESTS.empty()
    check(b"", "FAILED", 1, status=304)
    check(b"", "FAILED", 1, status=302, headers=[("Location", f"http://127.0.0.1:{port}/rejected")])
    check(b"", "FAILED", 1, status=404)
    check(b"", "FAILED", 1, headers=[("Content-Length", str(16 * 1024 * 1024 + 1))])
    assert not cache.exists()

    # An installation may be mirrored to make subsequent conditional GETs possible.
    equal = catalog(1)
    check(equal, "CURRENT", 1, headers=[("ETag", '"one"')])
    assert cache.read_bytes() == equal
    assert stamp.read_bytes() == f'1\n{sha256(equal).hexdigest()}\n"one"'.encode()
    check(b"", "CURRENT", 1, tag='"one"', status=304)
    stamp.write_bytes(stamp.read_bytes() + b"\r\nInjected: x")
    check(b"", "FAILED", 1, status=304)
    check(equal, "CURRENT", 1, headers=[("ETag", '"same"')])
    cache.write_bytes(equal + b" ")
    check(b"", "FAILED", 1, status=304)
    stamp.unlink()
    check(equal, "CURRENT", 1, headers=[("ETag", '"one"'), ("ETag", '"two"')])
    assert not stamp.exists()
    check(catalog(2), "UPDATED", 2, headers=[("ETag", 'W/"two"')])
    check(b"", "CURRENT", 2, tag='W/"two"', status=304)
    saved_stamp = stamp.read_bytes()
    for data in (b"{", b"\xef\xbb\xbf" + catalog(3), b'{"schema_version":1,' + catalog(3)[1:],
                 catalog(0), catalog(2**32), catalog(3, reports={}), catalog(3, schema_version=2),
                 catalog(1), catalog(2, games=[dict(BASE["games"][0], app_id="7")]), catalog(3, reports=[MEASURED]),
                 catalog(3, reports=[MEASURED, dict(REPORT, notes="changed")]), catalog(3, rules=[]),
                 catalog(3, reports=[MEASURED, dict(REPORT, metrics={"frames": 1.0})]),
                 catalog(3, rules=[dict(RULE, match={"ratio": 0.5})]),
                 catalog(3, rules=[dict(RULE, revision=2, history=[dict(revision=1, reason="new", digest="0" * 64)])])):
        check(data, "REJECTED", 2, tag='W/"two"')
    assert cache.read_bytes() == catalog(2) and stamp.read_bytes() == saved_stamp
    installed.write_bytes(b"{")
    check_local(2, True)
    installed.write_bytes(catalog(1))
    cache.write_bytes(b"{")
    check_local(1, False)
    future = catalog(10, schema_version=2)
    cache.write_bytes(future)
    assert invoke(port)["state"] == "REJECTED" and REQUESTS.empty()
    assert cache.read_bytes() == future
    cache.write_bytes(catalog(2))
    installed.write_bytes(catalog(3, reports=[MEASURED]))
    check_local(0, False)
    check(catalog(4, reports=[MEASURED]), "REJECTED", 0)
    installed.write_bytes(catalog(1))

    # Windows files opened without FILE_SHARE_DELETE prevent replacement.
    with cache.open("rb"):
        check(catalog(3), "FAILED", 2, tag='W/"two"')
    assert cache.read_bytes() == catalog(2) and stamp.read_bytes() == saved_stamp
    history = [dict(revision=1, reason="new", digest=sha256(encode(RULE)).hexdigest())]
    revised = dict(RULE, revision=2, history=history)
    with stamp.open("rb"):
        result = check(catalog(3, rules=[revised]), "UPDATED", 3, headers=[("ETag", '"three"')], tag='W/"two"')
        assert result["error"] and stamp.read_bytes() == saved_stamp
    changed = [dict(revision=1, reason="changed"), dict(revision=2, reason="newer")]
    check(catalog(4, rules=[dict(RULE, revision=3, history=changed)]), "REJECTED", 3)
    check(catalog(4, rules=[], revocations=[REVOKED]), "REJECTED", 3)
    withdrawal = dict(REVOKED, revision=3)
    check(catalog(5, rules=[], revocations=[withdrawal]), "UPDATED", 5)
    check(catalog(6), "REJECTED", 5)
    check(catalog(6, rules=[], revocations=[dict(withdrawal, reason="changed")]), "REJECTED", 5)
    check(catalog(6, rules=[revised], revocations=[withdrawal]), "REJECTED", 5)
    print("PASS local fallback, ETag binding, HTTP, rejection, atomic failure, history and revocations")

    # A slow request holds no lock. A concurrent copy publishes first.
    def withdrawn(version):
        return catalog(version, rules=[], revocations=[withdrawal])

    gate = Event(), Event()
    with ThreadPoolExecutor(max_workers=1) as pool:
        REPLIES.put((200, withdrawn(6), [("ETag", '"six"')], gate))
        pending = pool.submit(invoke, port)
        try:
            assert gate[0].wait(5)
            check_request(None)
            check(withdrawn(7), "UPDATED", 7, headers=[("ETag", '"seven"')])
        finally:
            gate[1].set()
        late = pending.result()
    assert late["state"] == "REJECTED" and late["version"] == late["loaded"] == 7, late
    assert cache.read_bytes() == withdrawn(7)
    check(b"", "CURRENT", 7, tag='"seven"', status=304)
    with cache.with_suffix(".lock").open("rb"):
        check(withdrawn(8), "FAILED", 7, tag='"seven"')
    gate = Event(), Event()
    with ThreadPoolExecutor(max_workers=1) as pool:
        REPLIES.put((304, b"", [], gate))
        pending = pool.submit(invoke, port)
        try:
            assert gate[0].wait(5)
            check_request('"seven"')
            check(withdrawn(8), "UPDATED", 8, tag='"seven"')
        finally:
            gate[1].set()
        late = pending.result()
    assert late["state"] == "CURRENT" and late["version"] == late["loaded"] == 8, late
    notices = {name: "Example terms\n" for name in ("LICENSE", "THIRD_PARTY_NOTICES.md", "sources/luma-license.md")}
    check(catalog(9, rules=[], revocations=[withdrawal], notices=notices), "UPDATED", 9)
    check(withdrawn(10), "REJECTED", 9)
    print("PASS concurrent publication, stale reply, shared lock and retry")


if __name__ == "__main__":
    with TemporaryDirectory(dir=Path.cwd()) as tmp, ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            test(Path(tmp), str(server.server_port))
        finally:
            server.shutdown()
            thread.join()
