"""Verify real C++/Manager loopback receipts using the private review reader."""
from pathlib import Path
import sys

export, database = map(Path, sys.argv[1:])
sys.path.insert(0, str(database / "tools"))
import intake_review as intake

logical = []
for path in export.glob("*.json"):
    if not (len(path.stem) == 64 and all(c in "0123456789abcdef" for c in path.stem)):
        continue
    bundle, complete = intake.read_bundle(path)
    logical.append((bundle, complete))
assert len(logical) == 2, len(logical)
large = next((bundle, obj) for bundle, obj in logical if len(obj["rules"]) == 70)
bundle, obj = large
assert len(bundle["records"]) == 141
assert len({ev["event_id"] for rule in obj["rules"] for ev in rule["match"]["calibrations"]}) == 2240
assert all(rule["game_id"] == obj["report"]["game_id"] for rule in obj["rules"])
summary = next(obj for _, obj in logical if not obj["rules"])
assert summary["report"]["game_id"] == "third"
print("PASS private CLI verified actual D1-mirror payload/digest fragments: 70 rules, 2240 original events and NNM report.")
