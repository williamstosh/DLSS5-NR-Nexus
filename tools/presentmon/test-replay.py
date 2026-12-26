"""Replay a known ETL and verify NPM1 against independent physical receipts.

python -B tools/presentmon/test-replay.py sampler.exe capture.etl 123 --scans expected.json
expected.json: {"frames":[{"swapchain":123,"dxgi_start":456,"qpc":789,"present":12}, ...]}
Each reference row describes the first whole refresh, not the next repeat of the same image.
"""
import argparse
from collections import Counter
import json
import subprocess
from pathlib import Path


def fields(values):
    return {key: int(value) for key, value in (field.split("=", 1) for field in values)}


def check_scans(lines, packets, expect_loss):
    rows = []
    totals = None
    modes = Counter()
    for line in lines:
        tokens = line.split()
        if tokens[0] == "NPM1-SCAN":
            rows.append((tuple(map(int, tokens[1:3])), fields(tokens[3:])))
        elif tokens[0] == "NPM1-SCAN-TOTAL":
            assert totals is None, line
            totals = fields(tokens[1:])
        elif tokens[0] == "NPM1-SCAN-KERNEL":
            assert fields(tokens[1:])["events"] > 0, line
        elif tokens[0] == "NPM1-SCAN-COMPOSITOR":
            state = fields(tokens[1:])
            assert state["shown"] <= state["dequeued"], line
            assert state["in_frame"] <= state["tokens"] <= state["target_tracked"], line
        else:
            assert tokens[0] == "NPM1-WATERMARK", line
    if expect_loss and not packets and totals is None:
        assert not rows
        return
    assert totals and totals["published"] == len(rows) == len(packets), totals
    assert totals["placeholders"] == sum(not row["pm"] for _, row in rows), totals
    assert totals["verified"] == sum(row["verified"] for _, row in rows), totals
    for (key, row), (packet, outcome, displays) in zip(rows, packets):
        assert key == packet, (key, packet)
        if not row["pm"] or row["lost"]:
            assert outcome == ("S" if row["verified"] else "U"), (packet, row)
        if row["verified"]:
            assert outcome == "S" and displays and row["submitted"] and not row["ambiguous"], row
            assert row["packets"] == row["windows"] == 1 and row["source_match"] and row["ids"] <= 1, row
            if "owns_flip" in row:
                assert row["owns_flip"] and not row["context_conflict"], row
                assert row["packet_type"] == 3 or row["independent"] == 1, row
        if not displays:
            modes[outcome] += 1
        for display in displays:
            modes[display[8]] += 1
            if display[8] == "H":
                assert row["verified"] and row["id_hits"] and row["mpo_id"] and row["token_match"], row
                assert row["mpo_id"] == int(display[11]) and row["whole"] == int(display[4]), row
            else:
                assert display[8] == "O" and int(display[6]) == 0, display
    print(f"Scan diagnostics {dict(modes)}; {totals}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("etl", type=Path)
    parser.add_argument("pid", type=int)
    parser.add_argument("--scans", type=Path)
    expected_result = parser.add_mutually_exclusive_group()
    expected_result.add_argument("--expect-loss", action="store_true")
    expected_result.add_argument("--expect-unresolved", action="store_true",
                                 help="Require successful submissions with no receipt, discard, or loss")
    parser.add_argument("--diagnose-scan", action="store_true",
                        help="Verify per-packet scan evidence and compare stdout with diagnostics disabled")
    parser.add_argument("--max-publish-age-ms", type=float,
                        help="Check incremental display delivery against the replay event clock, excluding the final forced drain")
    args = parser.parse_args()
    expected = {}
    if args.scans:
        entries = json.loads(args.scans.read_text(encoding="utf-8-sig"))["frames"]
        expected = {(int(f["swapchain"]), int(f["dxgi_start"])): (int(f["qpc"]), int(f["present"])) for f in entries}
        if not expected or len(expected) != len(entries):
            raise ValueError("An exact reference must contain unique nonempty scan identities")

    last = {}
    remaining = displays = matched = lost = display_count = 0
    ended = False
    timing = []
    packets = []
    command = [args.exe.resolve(), "--etl", args.etl.resolve(), "--pid", str(args.pid), "--pcl"]
    if args.max_publish_age_ms is not None:
        command.append("--replay-watermarks")
    if args.diagnose_scan:
        command.append("--diagnose-scan")
    process = subprocess.run(command, capture_output=True, text=True, encoding="ascii", check=True)
    if args.diagnose_scan:
        reference = subprocess.run(command[:-1], capture_output=True, text=True, encoding="ascii", check=True)
        assert process.stdout == reference.stdout, "Diagnostic observation changed NPM1 output"
    lines = process.stdout.splitlines()
    hello = lines[0].split()
    assert len(hello) == 4 and hello[:2] == ["NPM1", "HELLO"] and int(hello[2]) > 0 and int(hello[3]) == args.pid
    for line in lines[1:]:
        fields = line.split()
        assert fields[0] == "NPM1" and not ended, line
        if fields[1] == "STATUS":
            assert remaining == 0, line
            if fields[2] == "lost":
                lost += int(fields[3])
                last.clear()
            elif fields[2] == "ended":
                ended = fields[3] == "0"
            else:
                assert fields[2:] == ["ready", "0"], line
        elif fields[1] == "P":
            chain, start = map(int, fields[2:4])
            assert len(fields) in (8, 11) and remaining == 0 and start > last.get(chain, 0), line
            assert fields[4] in ("S", "D", "U"), line
            last[chain] = start
            remaining = display_count = int(fields[5])
            direct_eligible = fields[4] == "S" and int(fields[6]) > 0 and len(fields) == 8
            packets.append(((chain, start), fields[4], []))
        else:
            assert fields[1] == "D" and len(fields) in (16, 21) and remaining > 0, line
            assert (chain, start) == tuple(map(int, fields[2:4])) and int(fields[4]) > 0, line
            if fields[8] == "O":
                assert fields[4] == fields[15], line
            if len(fields) == 21:
                role, epoch, sequence, phase, backend = map(int, fields[16:21])
                assert display_count == 1 and role in (1, 2) and backend in (1, 2, 3, 4, 5, 6), line
                if backend == 4:
                    assert epoch > 0 and sequence > 0 and phase in (0, 1), line
                if backend in (5, 6):
                    assert direct_eligible and epoch > 0 and sequence > 0 and role == 1, line
                    assert fields[5] == "B" and int(fields[7]) in (0, 1, 2) and int(fields[9]) != -2, line
                    assert fields[12:15] == ["0", "0", "0"], line
                assert (phase == 0) == (role == 1), line
                assert fields[5] in ("U", "B" if role == 1 else "G") and fields[6] == "0", line
            remaining -= 1
            displays += 1
            packets[-1][2].append(fields)
            if int(fields[6]):
                assert fields[5] == "B" and fields[8] == "H" and 0 < int(fields[6]) < int(fields[4]), line
                assert int(fields[12]) and int(fields[13]) == int(fields[14]), line
            key = (chain, start)
            if args.max_publish_age_ms is not None:
                endpoint = int(fields[4])
                if int(fields[15]):
                    endpoint = min(endpoint, int(fields[15]))
                timing.append((key, endpoint))
            if key in expected and fields[8] == "H":
                assert (int(fields[4]), int(fields[11])) == expected.pop(key), line
                matched += 1
    assert ended and remaining == 0
    assert not expected, f"{len(expected)} reference scans missing"
    if args.expect_unresolved:
        assert packets and not lost and not displays and all(outcome == "U" for _, outcome, _ in packets)
    else:
        assert (lost > 0 and not displays) if args.expect_loss else (not lost and displays > 0)
    if args.diagnose_scan:
        check_scans(process.stderr.splitlines(), packets, args.expect_loss)
    print(f"{displays} display records; {matched} exact reference scans; {lost} reported losses")
    if args.max_publish_age_ms is not None:
        hz = int(hello[2])
        watermarks = {}
        for line in process.stderr.splitlines():
            if args.diagnose_scan and line.startswith("NPM1-SCAN"):
                continue
            fields = line.split()
            assert len(fields) == 4 and fields[0] == "NPM1-WATERMARK", line
            key = tuple(map(int, fields[1:3]))
            assert key not in watermarks, line
            watermarks[key] = int(fields[3])
        final_drain = (2**64 - 1) - hz
        incremental = [(watermarks[key] - end) * 1000 / hz for key, end in timing if watermarks[key] != final_drain]
        assert len(incremental) >= len(timing) * .9 and incremental, "Fewer than 90% of displays published before EOF"
        maximum = max(incremental)
        assert maximum <= args.max_publish_age_ms, f"Stale incremental publication: {maximum:.3f}ms"
        print(f"{len(incremental)}/{len(timing)} displays incrementally published; maximum age {maximum:.3f}ms")


if __name__ == "__main__":
    main()
