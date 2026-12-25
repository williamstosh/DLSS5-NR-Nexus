"""Decode a stopped native-only frame-quality trace using the tracked ETL reader.

The raw kernel SyncDPC timestamp is retained as the display observation. No
driver/FrameView manifest, PCL reader, private scratch reducer or model is used.
"""
import argparse
import bisect
from collections import Counter, defaultdict
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
from xml.etree import ElementTree as ET

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from fg_quality_receipt import validate_capture
XML = "{http://schemas.microsoft.com/win/2004/08/events/event}"
HEADER = "{9e814aad-3204-11d2-9a82-006008a86939}"
DXGI = "{ca11c036-0102-4a2d-a6ad-f03cfed5d3c9}"
DXGK = "{802ec45a-1e99-4b83-9920-87c98277ba9d}"
NEXUS = "{c00e8f13-a380-4f1c-b763-765f852b4e1f}"
XE_FG = "{87f2230c-53b5-43b5-8ee0-106d7a6a62dd}"
SYNC_DPC = {17, 273, 382}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def local(path):
    result = Path(path).resolve(strict=True)
    require(result.is_relative_to(ROOT / "tmp"), "Use project tmp for capture evidence")
    return result


def read(path):
    return json.loads(local(path).read_text(encoding="utf-8-sig"))


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def integer(value):
    s = value.strip()
    return int(s, 16) if s.lower().startswith("0x") else int(s)


def parse_trace(path, pid, frequency):
    packets, windows, scans = defaultdict(list), defaultdict(list), defaultdict(list)
    events = []
    header = None
    for _, event in ET.iterparse(path, events=("end",)):
        if event.tag != XML + "Event":
            continue
        system = event.find(XML + "System")
        provider = system.find(XML + "Provider").get("Guid").lower()
        owner = system.find(XML + "Execution")
        event_pid, tid = integer(owner.get("ProcessID")), integer(owner.get("ThreadID"))
        qpc = integer(system.find(XML + "TimeCreated").get("RawTime"))
        event_id, opcode = integer(system.findtext(XML + "EventID")), integer(system.findtext(XML + "Opcode"))
        name = event.findtext(f"{XML}RenderingInfo/{XML}Task") or ""
        fields = {x.get("Name"): x.text for x in event.findall(f"{XML}EventData/{XML}Data")}
        if provider == HEADER:
            require(header is None, "Duplicate ETW session header")
            header = fields
        elif provider == DXGK:
            n = {k: integer(v) for k, v in fields.items()}
            if name == "NativeSubmission":
                require(event_pid == pid and event_id == 178, "Invalid native submission owner")
                packets[tid].append((qpc, n["SubmitSequence"]))
            elif name == "NativeWindow":
                require(event_pid == pid and event_id == 184, "Invalid native window owner")
                windows[tid].append((qpc, n["HWND"], n["VidPnSourceId"], n["FlipInterval"], n["ReturnStatus"]))
            elif name == "NativeScan":
                require(event_id in SYNC_DPC | {259}, "Unexpected scan type")
                scans[n["SubmitSequence"], n["VidPnSourceId"]].append((qpc, event_id))
            else:
                raise ValueError("Unexpected kernel event")
        else:
            require(event_pid == pid and provider in (DXGI, NEXUS, XE_FG), "Unexpected feature event owner/provider")
            # Native-only ground truth must have no Nexus or XeSS generation
            # events. The reader emits all marker identities in this mode.
            properties = ({k: integer(v) for k, v in fields.items()} if provider == DXGI else {})
            events.append(dict(provider="DXGI" if provider == DXGI else "Nexus" if provider == NEXUS else "XeFG",
                               id=event_id, opcode=opcode, name=name, pid=pid, tid=tid,
                               qpc=qpc, decode_result=0, properties=properties))
        event.clear()
    require(header is not None
            and integer(header["PerfFreq"]) == frequency > 0
            and integer(header["EventsLost"]) == 0 and integer(header["BuffersLost"]) == 0,
            "Trace clock or loss differs from receipt")
    require(events and all(e["provider"] == "DXGI" and e["name"] == "Present" and e["id"] in (42, 43) for e in events),
            "Reference trace contains nonnative feature markers or no DXGI Present events")
    return packets, windows, scans, events, header


def associate(packets, windows, scans, events, hwnd):
    """Native packet + same target HWND + exact submit sequence/VidPn scan."""
    linked = []
    counts = Counter()
    for tid, entries in windows.items():
        queue = sorted(packets[tid])
        times = [q for q, _ in queue]
        previous = 0
        for q, window, vidpn, sync, result in sorted(entries):
            require(window == hwnd, "Unexpected target HWND")
            counts["native_present"] += 1
            matches = queue[bisect.bisect_right(times, previous):bisect.bisect_right(times, q)]
            previous = q
            if len(matches) != 1 or result:
                counts["packet_ambiguous_or_failed"] += 1
                continue
            start, submit = matches[0]
            candidates = [row for row in scans[submit, vidpn] if row[0] >= start]
            if not candidates:
                counts["display_unresolved"] += 1
                continue
            screen, event = min(candidates, key=lambda row: row[0])
            # The earliest matching 259 is an MMIO receipt, not a SyncDPC.
            # Never substitute a later scan or estimate a driver correction.
            linked.append(dict(native=q, screen=screen, tid=tid, event=event,
                               vidpn=vidpn, submit=submit, sync=sync, screen_raw=screen,
                               screen_corrected=screen if event in SYNC_DPC else None,
                               screen_basis="sync_dpc" if event in SYNC_DPC else "unknown"))
    linked.sort(key=lambda row: row["native"])
    keys = Counter((x["vidpn"], x["submit"]) for x in linked)
    frames = [x for x in linked if keys[x["vidpn"], x["submit"]] == 1]
    counts["duplicate_submit"] = len(linked) - len(frames)
    counts["display_linked"] = len(frames)
    stamps = [x["native"] for x in frames]
    dxgi = defaultdict(list)
    chains = set()
    for row in events:
        tid, qpc, fields = row["tid"], row["qpc"], row["properties"]
        if row["id"] == 42:
            dxgi[tid].append(row)
        elif row["id"] == 43 and dxgi[tid]:
            start = dxgi[tid].pop()
            a, b = start["qpc"], qpc
            hits = [i for i in range(bisect.bisect_left(stamps, a), bisect.bisect_right(stamps, b))
                    if frames[i]["tid"] == tid]
            if a < b and fields["Result"] == 0 and not start["properties"]["Flags"] & 1:
                counts["successful_dxgi_calls"] += 1
                chains.add(start["properties"]["pIDXGISwapChain"])
            if a < b and len(hits) == 1 and fields["Result"] == 0 and not start["properties"]["Flags"] & 1:
                frame = frames[hits[0]]
                if "dxgi_start" in frame:
                    raise ValueError("Native present has multiple successful DXGI scopes")
                p = start["properties"]
                frame.update(dxgi_start=a, dxgi_end=b, flags=p["Flags"],
                             interval=p.get("SyncInterval"), swapchain=p["pIDXGISwapChain"])
    qualified = [x for x in frames if x["screen_basis"] == "sync_dpc"]
    require(qualified and len({x["vidpn"] for x in qualified}) == 1
            and len({x["screen"] for x in qualified}) == len(qualified),
            "No unique native scan sequence on the target VidPn")
    counts["sync_dpc"] = len(qualified)
    counts["dxgi_bracketed"] = sum("dxgi_start" in x for x in frames)
    # A driver may issue the target-window kernel packet on a worker thread.
    # Keep the PID/HWND kernel submit proof distinct from app DXGI calls.
    require(counts["successful_dxgi_calls"] > 0, "No successful application DXGI Present call")
    require(len(chains) == 1 and 0 not in chains, "Conflicting native target swapchain identity")
    return frames, counts


def decode(args):
    cap_path = local(args.capture_receipt)
    game = cap_path.parent
    guard, owner, cap = (read(p) for p in (
        game / "guard-complete.json", game / "owned-process.json", cap_path))
    require(guard["verified"] and guard["owned_process_exited"] and guard["collectors_stopped"] and cap["stopped"],
            "Game capture not verified terminal")
    target = read(game / "target.json")
    policy = target.get("native_capture", {})
    if policy.get("schema") == "nexus-native-fg-capture/1":
        # A direct protected runner does not have a separate deployment wrapper.
        require(policy["steps"] == ["slow", "fast"], "Incomplete native capture policy")
        for phase in policy["steps"]:
            receipt = local(game / (phase + "-native.json"))
            validate_capture(receipt, game, read(receipt))
    else:
        require(policy.get("schema") is None, "Unsupported native capture policy")
        restore = read(game.parent / "verified.json")
        require(restore["restored"] and restore["runner_result"] == 0, "Protected deployment was not restored")
    require(all(owner[k] == cap[k] for k in ("path", "pid", "hwnd", "created")),
            "Capture owner differs from guarded game")
    etl = local(cap["etl"])
    require(etl.is_relative_to(game) and etl.suffix.lower() == ".etl"
            and digest(etl) == cap["etl_sha256"].lower(), "Original trace identity changed")
    if "providers_sha256" in cap:
        require(digest(local(game / "vfg-providers.txt")) == cap["providers_sha256"].lower(),
                "Changed original trace provider selection")
    root = ROOT.resolve()
    require(root.drive.upper() == "D:", "Use the D: project checkout")
    reader = args.reader.resolve(strict=True)
    require(reader.is_relative_to(root / "tmp") or reader.is_relative_to(root / ".local/game-test"),
            "Use the repository-built filtered ETL reader")
    out = args.out.resolve()
    require(out.is_relative_to(root / "tmp") and not out.is_relative_to(game),
            "Decode to a new project tmp directory outside the capture")
    out.mkdir(parents=True, exist_ok=False)
    env = dict(os.environ, TEMP=str(out), TMP=str(out), TMPDIR=str(out), PYTHONDONTWRITEBYTECODE="1")
    xml = out / "native.xml"
    command = [str(reader), str(etl), str(cap["pid"]), str(xml), "--native-quality",
               str(cap["hwnd"]), str(cap["start_qpc"]), str(cap["end_qpc"])]
    with (out / "reader.log").open("xb") as log:
        subprocess.run(command, cwd=out, env=env, stdout=log, stderr=subprocess.STDOUT,
                       check=True, timeout=180, creationflags=subprocess.CREATE_NO_WINDOW)
    packets, windows, scans, events, header = parse_trace(xml, cap["pid"], cap["qpc_frequency"])
    frames, counts = associate(packets, windows, scans, events, cap["hwnd"])
    with (out / "feature-events.ndjson").open("x", encoding="utf-8") as stream:
        for e in events:
            stream.write(json.dumps(e, separators=(",", ":")) + "\n")
    (out / "frames.json").write_text(json.dumps(frames, indent=2), encoding="utf-8")
    files = {name: digest(out / name) for name in ("native.xml", "reader.log", "feature-events.ndjson", "frames.json")}
    receipt = dict(schema="nexus-native-quality-decode/1", pid=cap["pid"], hwnd=cap["hwnd"],
                   hz=cap["qpc_frequency"], etl_sha256=cap["etl_sha256"], files=files,
                   capture_receipt_sha256=digest(cap_path), reader_sha256=digest(reader),
                   trace=dict(perf_frequency=integer(header["PerfFreq"]), events_lost=integer(header["EventsLost"]),
                              buffers_lost=integer(header["BuffersLost"]), process_trace_result=0),
                   associations=dict(counts))
    (out / "observations.json").write_text(json.dumps(receipt, indent=2), encoding="utf-8")
    print(json.dumps(receipt, ensure_ascii=False))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--capture-receipt", type=Path, required=True)
    parser.add_argument("--reader", type=Path, default=ROOT / ".local/game-test/read-vfg-etl.exe")
    parser.add_argument("--out", type=Path, required=True)
    decode(parser.parse_args())


if __name__ == "__main__":
    main()
