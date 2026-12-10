"""Read BG3 scene evidence from saved OCR lines or an isolated network log."""
import argparse
import json
from pathlib import Path

START = {"press any key to continue", "按任意键继续", "按任意鍵繼續"}
CONTINUE = {"continue", "继续", "繼續", "继续游戏", "繼續遊戲"}
LOAD_MENU = {"load game", "载入游戏", "載入遊戲"}
NEW_GAME = {"new game", "新游戏", "新遊戲"}
OTHER_MAIN = {"options", "选项", "選項", "quit game", "exit game", "退出游戏", "離開遊戲"}
LOAD_ACTION = {"load", "载入", "載入", "加载", "讀取"}
MENU_STATES = ("title", "main", "load", "selected")
REQUEST = b"ServerLoadProtocol: Load savegame request: "
ENTER_LEVEL = b"CLIENT STATE SWAP - from: LoadSession, to: LoadLevel"
SERVER_READY = b"SERVER STATE SWAP - from: Sync, to: Running"
CLIENT_READY = b"CLIENT STATE SWAP - from: PrepareRunning, to: Running"


def normalize(text):
    text = " ".join(text.casefold().split())
    if any("\u3400" <= char <= "\u9fff" for char in text):
        return text.replace(" ", "").strip("一–—").replace("－", "-")
    return text


def choose(lines, state, target_title, *, continue_target_proven=False):
    """Identify a unique control from OCR; return (action, original row), or None."""
    rows = [(normalize(line["text"]), line) for line in lines
            if isinstance(line, dict) and isinstance(line.get("text"), str) and line.get("words")]
    names = {text for text, _ in rows}

    def one(buttons, action):
        hits = [line for text, line in rows if text in buttons]
        return (action, hits[0]) if len(hits) == 1 else None

    if state == "title":
        return one(START, "start")
    if state == "main":
        if not (names & NEW_GAME and names & OTHER_MAIN):
            return None
        if continue_target_proven:
            continued = one(CONTINUE, "continue")
            if continued:
                return continued
        return one(LOAD_MENU, "open_load")
    if state in ("load", "selected") and not names & NEW_GAME:
        title = normalize(target_title)
        target = one({title}, "select_target") if title else None
        if target and state == "selected":
            return one(LOAD_ACTION, "confirm_target")
        return target
    return None


def latest_story_save(profile, target):
    if not target or Path(target).name != target or any(ch in target for ch in "\r\n\\/:"):
        raise ValueError("BG3 Continue needs a plain exact save name")
    files = sorted(profile.glob("*/Savegames/Story/*/*.lsv"))
    candidates = [path for path in files if path.parent.name == target]
    if len(candidates) != 1:
        raise ValueError("BG3 Continue needs one unique .lsv inside the exact save directory")
    mtimes = {path: path.stat().st_mtime_ns for path in files}
    newest = max(mtimes.values())
    pairs = [path for path, mtime in mtimes.items() if mtime == newest]
    if pairs != candidates:
        raise ValueError("BG3 Continue target is not the unique newest story save")
    return candidates[0], files


def point(row):
    words = row["words"]
    return ((min(w["x"] for w in words) + max(w["x"] + w["width"] for w in words)) / 2,
            (min(w["y"] for w in words) + max(w["y"] + w["height"] for w in words)) / 2)


def loaded_exact_target(data, target_id, *, require_running=False):
    """Require the exact request then the current load, optionally through both Running states."""
    expected = target_id.encode("utf-8")
    if not expected or b"\n" in expected or b"\r" in expected:
        raise ValueError("BG3 save ID must be one nonempty line")
    requested = False
    entered, server, client = False, False, False
    for line in data.splitlines():
        if REQUEST in line:
            if line.split(REQUEST, 1)[1] != expected:
                raise ValueError("Different BG3 save requested; discard this evidence window")
            requested = True
            entered, server, client = False, False, False
        elif requested and ENTER_LEVEL in line:
            entered = True
        elif entered and SERVER_READY in line:
            server = True
        elif server and CLIENT_READY in line:
            client = True
    return client if require_running else entered


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="sample", required=True)
    menu = sub.add_parser("menu", help="Identify controls in an already captured OCR snapshot")
    menu.add_argument("ocr", type=Path, help="JSON list of OCR rows, or object with a lines list")
    menu.add_argument("--state", choices=MENU_STATES, required=True)
    menu.add_argument("--target-title", default="", help="Exact displayed save title")
    menu.add_argument("--continue-target-proven", action="store_true",
                      help="The caller has already verified that Continue targets this save")
    scene = sub.add_parser("scene", help="Check an already isolated network log suffix")
    scene.add_argument("log", type=Path)
    scene.add_argument("--target-id", required=True, help="Exact save ID in the network log")
    scene.add_argument("--offset", type=int, default=0, help="Session start byte offset")
    args = parser.parse_args(argv)
    if args.sample == "menu":
        if args.state in ("load", "selected") and not normalize(args.target_title):
            parser.error("--target-title is required when identifying the target save")
        try:
            rows = json.loads(args.ocr.read_text(encoding="utf-8-sig"))
        except (OSError, ValueError) as err:
            parser.error(str(err))
        if isinstance(rows, dict):
            rows = rows.get("lines")
        if not isinstance(rows, list):
            parser.error("expected an OCR row list or an object containing a lines list")
        hit = choose(rows, args.state, args.target_title,
                     continue_target_proven=args.continue_target_proven)
        result = {"matched": hit is not None}
        if hit:
            result.update(action=hit[0], row=hit[1])
    else:
        if args.offset < 0:
            parser.error("--offset must be non-negative")
        try:
            with args.log.open("rb") as stream:
                stream.seek(args.offset)
                matched = loaded_exact_target(stream.read(), args.target_id)
        except (OSError, ValueError) as err:
            parser.error(str(err))
        result = {"matched": matched, "scene": "load-level"}
    print(json.dumps(result, ensure_ascii=False))
    return 0 if result["matched"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
