"""Replay a known ETL and verify NPM1 against independent physical receipts.

python -B tools/presentmon/test-replay.py sampler.exe capture.etl 123 --scans expected.json
expected.json: {"frames":[{"swapchain":123,"dxgi_start":456,"qpc":789,"present":12}, ...]}
Each reference row describes the first whole refresh, not the next repeat of the same image.
"""
import argparse
import json
import subprocess
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("etl", type=Path)
    parser.add_argument("pid", type=int)
    parser.add_argument("--scans", type=Path)
    parser.add_argument("--expect-loss", action="store_true")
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
    command = [args.exe.resolve(), "--etl", args.etl.resolve(), "--pid", str(args.pid), "--pcl"]
    if args.max_publish_age_ms is not None:
        command.append("--replay-watermarks")
    process = subprocess.run(command, capture_output=True, text=True, encoding="ascii", check=True)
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
        else:
            assert fields[1] == "D" and len(fields) in (16, 21) and remaining > 0, line
            assert (chain, start) == tuple(map(int, fields[2:4])) and int(fields[4]) > 0, line
            if fields[8] == "O":
                assert fields[4] == fields[15], line
            if len(fields) == 21:
                role, _, _, phase, backend = map(int, fields[16:21])
                assert display_count == 1 and role in (1, 2) and backend in (1, 2, 3), line
                assert (phase == 0) == (role == 1), line
                assert fields[5] in ("U", "B" if role == 1 else "G") and fields[6] == "0", line
            remaining -= 1
            displays += 1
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
    assert (lost > 0 and not displays) if args.expect_loss else (not lost and displays > 0)
    print(f"{displays} display records; {matched} exact reference scans; {lost} reported losses")
    if args.max_publish_age_ms is not None:
        hz = int(hello[2])
        watermarks = {}
        for line in process.stderr.splitlines():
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
