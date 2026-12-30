"""Verify native capture evidence shared by the offline decoder and source preparation."""
import hashlib
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

def local(path: Path) -> Path:
    path=path.resolve(strict=True)
    if not path.is_relative_to(ROOT/'tmp'):
        raise ValueError("Use owned project tmp for native frame evidence")
    return path

read=lambda p: json.loads(p.read_text(encoding='utf-8-sig'))

def filehash(path):
    with path.open('rb') as f:
        return hashlib.file_digest(f,'sha256').hexdigest()

def native_source_only(settings):
    """Check the controls actually sealed by the capture generation."""
    if settings.get("NeuralUplift") != 0 or settings.get("NRIndependentFG") != 0:
        return False
    if "NRSceneFeed" in settings:
        return settings["NRSceneFeed"] == 0 and settings.get("NRUnifiedDLSSSR") == 0
    # Pre-Scene Feed deployments only sealed the original guide control.
    return settings.get("NRTemporalGuideEstimation") == 0

def validate_capture(receipt, game, rec):
    """Accept the earlier protected deployment or the public runner's own terminal receipt."""
    guard = read(local(game / "guard-complete.json"))
    if not (guard["verified"] and guard["owned_process_exited"] and guard["collectors_stopped"]):
        raise ValueError("Protected native capture is not verified terminal")
    target = read(local(game / "target.json"))
    policy = target.get("native_capture", {})
    if policy.get("schema") == "nexus-native-fg-capture/1":
        manifest = read(local(game / "source-manifest.json"))
        target_sha = filehash(local(game / "target.json"))
        result = read(local(game / "result.json"))
        owner = read(local(game / "owned-process.json"))
        signal = read(local(game / "capture-complete.json"))
        acceptance = read(local(game / "acceptance.json"))
        staging_path = local(game / "native-settings.json")
        staging = read(staging_path)
        keys = ("pid", "created", "hwnd", "path")
        native_keys = ("NRUnifiedDLSSSR", "NRVideoSRMode", "UiMonitorVisible", "UiMonitorKeepVisible")
        if (manifest["target_sha256"] != target_sha or acceptance["target_sha256"] != target_sha
                or acceptance["schema"] != policy["schema"] or not policy["source_only"]
                or not acceptance["native_source_only"] or not rec["source_only"]
                or result["result"] != "passed" or result["capture_hold"] != "completed_by_signal"
                or result["guard"] != "verified_original_hashes_and_released"
                or signal != {"pid": owner["pid"], "completed": True}
                or any(owner[k] != rec["owner"][k] or owner[k] != acceptance["owner"][k] for k in keys)
                or acceptance["receipts"].get(rec["name"]) != filehash(receipt)
                or acceptance["settings"] != policy["settings"]
                or acceptance["staging_receipt_sha256"] != filehash(staging_path)
                or staging["settings"] != policy["settings"]
                or staging["path"] != policy["ini"]
                or staging["original_sha256"] != policy["ini_before_sha256"]
                or staging["staged_sha256"] != policy["ini_staged_sha256"]
                or not native_source_only(policy["settings"])
                or any(policy["settings"].get(k) != 0 for k in native_keys)
                or acceptance["encoding"] != policy["encoding"]
                or acceptance["sampler_sha256"] != policy["sampler_sha256"]
                or rec["sampler_sha256"] != policy["sampler_sha256"]):
            raise ValueError("Public native capture policy, ownership or terminal receipt mismatch")
        addon = Path(target.get("external_addon_path") or Path(target["executable"]).parent / target["required_module"])
        loaded = [sha for name,sha in acceptance["loaded"].items() if Path(name) == addon]
        if loaded != [target["addon_sha256"]]:
            raise ValueError("Native source candidate receipt mismatch")
        return dict(settings=policy["settings"], sdr=policy["encoding"] == "srgb"), target_sha
    if policy.get("schema") is not None:
        raise ValueError("Unsupported native capture policy")
    restore = read(local(game.parent / "verified.json"))
    plan = read(local(game.parent / "test-inputs.json"))
    if not (restore["restored"] and restore["runner_result"] == 0):
        raise ValueError("Protected native deployment was not restored")
    return plan, restore["seal"]
