"""Shared fixed-factor held-out FG phase and coverage contract."""
import csv
import math
import statistics

PHASE_ABS_TOLERANCE = 0.0000005 + 1e-12


def validate_manifest(rows, source_count, factor, prediction_count=None):
    """Require exactly all complete 0,N,2N groups in packed prediction order."""
    if factor < 2 or source_count <= factor:
        raise ValueError("need factor >= 2 and at least one complete source group")
    group_count = (source_count - 1) // factor
    expected_count = group_count * (factor - 1)
    if len(rows) != expected_count or (
        prediction_count is not None and prediction_count != expected_count
    ):
        raise ValueError(f"expected {group_count} complete {factor}x groups "
                         f"({expected_count} ordered predictions), got {len(rows)} rows "
                         f"and {prediction_count} images")
    groups = []
    index = 0
    for left in range(0, group_count * factor, factor):
        right = left + factor
        items = []
        for j in range(1, factor):
            row = rows[index]
            try:
                actual = tuple(int(row[k]) for k in ("left", "right", "target"))
                phase = float(row["phase"])
            except (KeyError, TypeError, ValueError) as exc:
                raise ValueError(f"invalid prediction row {index}") from exc
            expected = (left, right, left + j)
            if actual != expected:
                raise ValueError(f"prediction row {index}: expected {expected}, got {actual}")
            if not math.isfinite(phase) or abs(phase - j/factor) > PHASE_ABS_TOLERANCE:
                raise ValueError(f"prediction row {index}: expected phase {j}/{factor}, got {phase}")
            items.append((left+j,index,row))
            index += 1
        groups.append(((left,right),items))
    return groups


def select_uniform_groups(groups, source_count, timestamps_path, tolerance):
    """Validate the complete predictions first; separately exclude irregular truth cadence."""
    if not math.isfinite(tolerance) or not 0 <= tolerance < 1:
        raise ValueError("interval tolerance must be finite, in [0,1)")
    if timestamps_path is None:
        return groups, []
    with timestamps_path.open(encoding="utf-8-sig", newline="") as f:
        entries = list(csv.DictReader(f))
    times = {int(row["index"]):int(row["qpc"]) for row in entries}
    if len(times) != len(entries) or set(times) != set(range(source_count)):
        raise ValueError("timestamp indices must exactly identify every source frame")
    deltas = [times[i+1]-times[i] for i in range(source_count-1)]
    if any(d <= 0 for d in deltas):
        raise ValueError("timestamps not strictly increasing")
    median = statistics.median(deltas)
    accepted, excluded = [], []
    for (left,right),items in groups:
        intervals = deltas[left:right]
        expected = (times[right]-times[left])/(right-left)
        if (max(abs(d-median) for d in intervals) > tolerance*median
            or max(abs((times[i]-times[left])-(i-left)*expected)
                   for i in range(left+1,right)) > tolerance*median):
            excluded.append({"left":left,"right":right,"intervals_qpc":intervals})
        else:
            accepted.append(((left,right),items))
    if not accepted:
        raise ValueError("no valid comparable groups")
    return accepted, excluded


def group_keys(groups):
    return [(left,right,target) for (left,right),items in groups for target,_,_ in items]
