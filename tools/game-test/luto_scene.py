"""Reuse the exact Luto main-title check on a protected session or saved Windows OCR."""
import argparse
import json
from pathlib import Path
import re
import time

TITLE_LABELS = (
    frozenset(("新游戏", "选项", "制作团队", "退出到桌面")),
    frozenset(("newgame", "options", "credits", "exittodesktop")),
)


def in_main_title(state):
    """The observed main menu requires four exact, same-language OCR labels."""
    labels = {re.sub(r"\s+", "", row["text"]).casefold()
              for row in state["lines"]
              if isinstance(row, dict) and isinstance(row.get("text"), str) and row.get("words")}
    return any(group <= labels for group in TITLE_LABELS)


def read_title(path):
    state = json.loads(path.read_text(encoding="utf-8-sig"))
    if not isinstance(state, dict) or not isinstance(state.get("lines"), list):
        raise ValueError("Expected a Windows OCR object with a lines list")
    return in_main_title(state)


def confirm_owned_title(session, deadline, *, phase="before", tick=time.monotonic, sleep=time.sleep):
    """Recheck the main title on an existing independently owned game session."""
    import desktop
    import runner

    if phase not in ("before", "after"):
        raise ValueError("Use before or after for Luto title capture")
    owner = session.window or {}
    if (owner.get("termination_authorized") is not True
            or Path(owner.get("path", "")).name.casefold() != "luto-win64-shipping.exe"
            or owner.get("title", "").strip().casefold() != "luto"):
        raise ValueError("Luto title requires this run's independently owned render window")
    label = "luto-title-" + phase
    while tick() < deadline:
        desktop.require_foreground(owner, label)
        state = session.observe(label)
        desktop.require_foreground(owner, label)
        if in_main_title(state) and tick() < deadline:
            session.evidence(label)
            receipt = dict(scene="main-title", phase=phase, identity=owner)
            runner.dump(session.out / (label + "-receipt.json"), receipt)
            return receipt
        sleep(min(.65, max(0, deadline - tick())))
    raise TimeoutError("Luto's four title labels were not confirmed " + phase)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--before", type=Path, required=True, help="Existing OCR JSON before capture")
    parser.add_argument("--after", type=Path, help="Existing OCR JSON after capture")
    args = parser.parse_args(argv)
    try:
        observations = {"before": read_title(args.before)}
        if args.after:
            observations["after"] = read_title(args.after)
    except (OSError, ValueError) as err:
        parser.error(str(err))
    matched = all(observations.values())
    print(json.dumps({"scene": "main-title", "matched": matched, "observations": observations}))
    return 0 if matched else 1


if __name__ == "__main__":
    raise SystemExit(main())
