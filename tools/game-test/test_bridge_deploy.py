"""Synthetic game installations only. No Steam, graphics runtime or live process operations."""
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

import bridge_deploy as deploy
from bridge_deploy import runner
import test_bridge_metrics as fixture_metrics


def image(path, *, x86, dll):
    path.parent.mkdir(parents=True, exist_ok=True)
    header = bytearray(128)
    header[:2] = b"MZ"
    struct.pack_into("<I", header, 60, 64)
    struct.pack_into("<4sH", header, 64, b"PE\0\0", 0x14c if x86 else 0x8664)
    struct.pack_into("<HH", header, 86, 0x2002 if dll else 0x22, 0x10b if x86 else 0x20b)
    path.write_bytes(header)


@unittest.skipUnless(os.name == "nt", "Exclusive Windows deployment handles")
class Transaction(unittest.TestCase):
    def setUp(self):
        base = runner.ROOT / "tmp/cross-api/deploy"
        base.mkdir(parents=True, exist_ok=True)
        fixture = Path(self.enterContext(tempfile.TemporaryDirectory(dir=base)))
        project = fixture / "project"
        self.enterContext(patch.object(runner, "ROOT", project))
        self.inventory = self.enterContext(patch.object(runner, "process_inventory", return_value=[]))
        self.exe = fixture / "game/portal2.exe"
        self.root = project / "tmp/fixture"
        self.source = project / ".local/reshade-package/stage32/dxgi.dll"
        self.proxy = self.exe.with_name("d3d9.dll")
        self.ini = self.exe.with_name("ReShade.ini")
        self.args = SimpleNamespace(game="portal2", bridge_root=self.root, carrier=True, candidate_dir=project / "build")
        self.context = {"redirected": False}
        image(self.exe, x86=True, dll=False)
        image(self.source, x86=True, dll=True)
        image(self.root / deploy.FRONTEND, x86=True, dll=True)
        image(self.root / deploy.CARRIER, x86=False, dll=False)
        for name in ("dxgi.dll", "renodx-dlss5.addon64"):
            image(self.root / "NR-Nexus-Carrier" / name, x86=False, dll=True)
        runner.dump(self.root / "artifact-lifecycle.json",
                    dict(schema="nr-nexus-test-output/1", status="Running", runId="fixture",
                         entry=str(Path(deploy.__file__).with_suffix(".ps1"))))
        runner.dump(self.root / "bridge-inputs.json",
                    dict(game=self.args.game, runId="fixture", candidate=str(self.args.candidate_dir),
                         proxySha256=runner.sha(self.source), sha256={deploy.FRONTEND: runner.sha(self.root / deploy.FRONTEND)}))

    def transaction(self):
        return deploy.protected(self.args, self.exe, self.context)

    def test_protected_hot_schedule_uses_capture_limits_and_binds_exact_bytes(self):
        # Execute only the plan writer. Never evaluate the deployment or Steam entry points.
        script = r"""
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$project = $PWD.Path
$path = Join-Path $project 'tools/game-test/bridge_deploy.ps1'
$errors = $null
$ast = [Management.Automation.Language.Parser]::ParseFile($path, [ref]$null, [ref]$errors)
if ($errors.Count) { throw $errors[0] }
$fn = $ast.Find({param($n) $n -is [Management.Automation.Language.FunctionDefinitionAst] -and
                          $n.Name -eq 'Write-BridgeHotSettings'}, $false)
$plan = [scriptblock]::Create(($ast.ParamBlock.Extent.Text, $fn.Extent.Text,
                               'Write-BridgeHotSettings $BridgeRoot' -join [Environment]::NewLine))
$base = @{Game='tomb-raider-2013'; BridgeRoot=$env:TMPDIR; DevControl=$true; Python=$env:HOT_TEST_PYTHON;
          CaptureScript='tools/game-test/carrier_capture.py'; CaptureSeconds=65; HotSettings=@('1:NRUnifiedDLSSSR=1')}
foreach ($change in @(@{DevControl=$false}, @{ReShadeOnly=$true}, @{Native=$true}, @{Recover=$true},
        @{RhiServicePlan='owned'}, @{CaptureSeconds=24}, @{CaptureSeconds=29}, @{CaptureScript='tools/game-test/bridge_control_capture.py'},
        @{HotSettings=@('10:NRUnifiedDLSSSR=1')}, @{HotSettings=@('3:NRUnifiedDLSSSR=1','2:NRUnifiedDLSSSR=0')})) {
    $bad = $base.Clone()
    foreach ($key in $change.Keys) { $bad[$key] = $change[$key] }
    try { & $plan @bad; throw 'unexpected success' }
    catch { if ($_.Exception.Message -notmatch '^(HotSettings requires|Invalid protected DEV)') { throw } }
}
$hash = & $plan @base
if (@($hash).Count -ne 1) { throw 'Unexpected plan output' }
$hash
"""
        env = os.environ | {key: str(self.root) for key in ("TEMP", "TMP", "TMPDIR")}
        env["HOT_TEST_PYTHON"] = sys.executable
        run = subprocess.run(runner.PS + [script], cwd=Path(deploy.__file__).resolve().parents[2],
                             env=env, capture_output=True, timeout=30)
        self.assertEqual(run.returncode, 0, run.stderr.decode(errors="replace"))
        data = (self.root / "bridge-hot-settings.json").read_bytes()
        self.assertEqual(run.stdout.decode().strip().lower(), hashlib.sha256(data).hexdigest())
        self.assertEqual(json.loads(data), {"schema": "nr-nexus-bridge-hot/1", "seconds": 10,
                                            "hot_settings": ["1:NRUnifiedDLSSSR=1"]})

    def test_protected_capture_hot_hash_is_scoped_to_the_spawned_child(self):
        # Execute the real environment wrapper with an actual Python child;
        # only the game/window/collector calls in the Python tests are mocked.
        script = r"""
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$path = Join-Path $PWD.Path 'tools/game-test/bridge_deploy.ps1'
$errors = $null
$ast = [Management.Automation.Language.Parser]::ParseFile($path, [ref]$null, [ref]$errors)
if ($errors.Count) { throw $errors[0] }
$fn = $ast.Find({param($n) $n -is [Management.Automation.Language.FunctionDefinitionAst] -and
                          $n.Name -eq 'Invoke-WithBridgeHotHash'}, $false)
. ([scriptblock]::Create($fn.Extent.Text))
$variable = 'Env:NR_NEXUS_BRIDGE_HOT_SHA256'
$probe = @"
import os
import sys
import unittest

key = "NR_NEXUS_BRIDGE_HOT_SHA256"
mode = sys.argv[1]
expected = sys.argv[2] if len(sys.argv) > 2 else None
assert (key in os.environ) == (expected is not None), repr(os.environ.get(key))
assert os.environ.get(key) == expected
sys.path.insert(0, os.path.join(os.getcwd(), "tools", "game-test"))
if mode == "capture":
    from test_carrier_capture import CaptureTests
    if expected is None:
        tests = ["test_runner_uses_actual_announced_child_and_reports_missing_reflex_samples"]
    else:
        tests = ["test_protected_hot_runner_keeps_ten_seconds_and_reflex_with_sealed_plan",
                 "test_protected_hot_rejects_missing_or_changed_plan_even_with_well_formed_schedule"]
    result = unittest.TextTestRunner().run(unittest.TestSuite(map(CaptureTests, tests)))
    sys.exit(not result.wasSuccessful())
if mode == "status":
    sys.exit(17)
"@
$env:NR_NEXUS_BRIDGE_HOT_SHA256 = $null
$hotHash = if ($false) { 'no requested plan' }
Invoke-WithBridgeHotHash $hotHash {
    & $env:HOT_TEST_PYTHON -B -E -c $probe capture
    if ($LASTEXITCODE) { throw 'read-only capture failed' }
}
if (Test-Path -LiteralPath $variable) { throw 'Absent parent variable was not restored' }

$env:NR_NEXUS_BRIDGE_HOT_SHA256 = 'original-value'
Invoke-WithBridgeHotHash $hotHash {
    & $env:HOT_TEST_PYTHON -B -E -c $probe status
}
if ($LASTEXITCODE -ne 17) { throw 'Runner exit code was lost' }
if ($env:NR_NEXUS_BRIDGE_HOT_SHA256 -cne 'original-value') { throw 'Parent value was not restored' }

$hash = 'a' * 64
try {
    Invoke-WithBridgeHotHash $hash {
        & $env:HOT_TEST_PYTHON -B -E -c $probe capture $hash
        if ($LASTEXITCODE) { throw 'hot capture authorization test failed' }
        throw 'synthetic runner failure'
    }
} catch {
    if ($_.Exception.Message -cne 'synthetic runner failure') { throw }
}
if ($env:NR_NEXUS_BRIDGE_HOT_SHA256 -cne 'original-value') { throw 'Failed runner did not restore parent value' }

# PowerShell 7.5+ also distinguishes an intentionally empty parent value.
$env:NR_NEXUS_BRIDGE_HOT_SHA256 = ''
$hadEmpty = Test-Path -LiteralPath $variable
Invoke-WithBridgeHotHash $hotHash {
    & $env:HOT_TEST_PYTHON -B -E -c $probe status
}
if ((Test-Path -LiteralPath $variable) -ne $hadEmpty -or ($hadEmpty -and $env:NR_NEXUS_BRIDGE_HOT_SHA256 -cne '')) {
    throw 'Empty parent state was not restored'
}
$env:NR_NEXUS_BRIDGE_HOT_SHA256 = $null
Invoke-WithBridgeHotHash $hash {
    & $env:HOT_TEST_PYTHON -B -E -c $probe status $hash
}
if (Test-Path -LiteralPath $variable) { throw 'Hot capture left an authorization in the parent' }
"""
        env = os.environ | {key: str(self.root) for key in ("TEMP", "TMP", "TMPDIR")}
        env["HOT_TEST_PYTHON"] = sys.executable
        run = subprocess.run(runner.PS + [script], cwd=Path(deploy.__file__).resolve().parents[2],
                             env=env, capture_output=True, timeout=45)
        self.assertEqual(run.returncode, 0, run.stderr.decode(errors="replace"))

    def test_carrier_capture_budget_is_checked_before_payload(self):
        from static_capture import CARRIER_CAPTURE_MIN_HOLD, CARRIER_CAPTURE_MIN_REMAINING

        # Exercise the exact option check without entering deployment or Steam.
        (self.root / "carrier_capture.py").write_text("# unrelated collector", encoding="utf8")
        script = r"""
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$project = $PWD.Path
$path = Join-Path $project 'tools/game-test/bridge_deploy.ps1'
$errors = $null
$ast = [Management.Automation.Language.Parser]::ParseFile($path, [ref]$null, [ref]$errors)
if ($errors.Count) { throw $errors[0] }
$fn = $ast.Find({param($n) $n -is [Management.Automation.Language.FunctionDefinitionAst] -and
                          $n.Name -eq 'Assert-BridgeCaptureBudget'}, $false)
$check = [scriptblock]::Create(($ast.ParamBlock.Extent.Text, $fn.Extent.Text,
                               'Assert-BridgeCaptureBudget' -join [Environment]::NewLine))
$base = @{Game='portal2'; BridgeRoot=$env:TMPDIR; CaptureScript='tools/game-test/carrier_capture.py'}
$minimum = [int]$env:TEST_CARRIER_MIN_HOLD
foreach ($hold in 0, 10, 25, ($minimum - 1)) {
    try { & $check @base -CaptureSeconds $hold; throw 'unexpected success' }
    catch { if ($_.Exception.Message -notmatch "requires at least $minimum seconds") { throw } }
}
foreach ($hold in $minimum, 60, 65) {
    & $check @base -CaptureSeconds $hold
}
$base.CaptureScript = 'tools/game-test/bridge_control_capture.py'
& $check @base -CaptureSeconds 10
$base.CaptureScript = Join-Path $env:TMPDIR 'carrier_capture.py'
& $check @base -CaptureSeconds 10
& $check -Game portal2 -BridgeRoot $env:TMPDIR
"""
        self.assertEqual(CARRIER_CAPTURE_MIN_HOLD, CARRIER_CAPTURE_MIN_REMAINING + 5)
        env = os.environ | {key: str(self.root) for key in ("TEMP", "TMP", "TMPDIR")}
        env["TEST_CARRIER_MIN_HOLD"] = str(CARRIER_CAPTURE_MIN_HOLD)
        run = subprocess.run(runner.PS + [script], cwd=Path(deploy.__file__).resolve().parents[2],
                             env=env, capture_output=True, timeout=30)
        self.assertEqual(run.returncode, 0, run.stderr.decode(errors="replace"))

    def test_display_request_binds_the_launch_without_forwarding_source_controls(self):
        # Parse only the parameter block and pure option resolver. The Steam entry point never runs.
        script = r"""
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$path = Join-Path $PWD.Path 'tools/game-test/bridge_deploy.ps1'
$errors = $null
$ast = [Management.Automation.Language.Parser]::ParseFile($path, [ref]$null, [ref]$errors)
if ($errors.Count) { throw $errors[0] }
$fn = $ast.Find({param($n) $n -is [Management.Automation.Language.FunctionDefinitionAst] -and
                          $n.Name -eq 'Get-BridgeDisplayRequest'}, $false)
$resolve = [scriptblock]::Create(($ast.ParamBlock.Extent.Text, $fn.Extent.Text,
                                  'Get-BridgeDisplayRequest' -join [Environment]::NewLine))
$cases = @(
    & $resolve -Game portal2 -BridgeRoot unused -Width 3840 -Height 2160 -Fullscreen -SourceBorderless
    & $resolve -Game tomb-raider-2013 -BridgeRoot unused -SourceBorderless -SourceSyncInterval 0 -SourceMaxFrameLatency 1
    & $resolve -Game portal2 -BridgeRoot unused -Borderless -Native
    & $resolve -Game batman-dx11 -BridgeRoot unused -Windowed -SourceWindowed
    & $resolve -Game portal2 -BridgeRoot unused -Width 3840 -Height 2160
    & $resolve -Game portal2-vulkan -BridgeRoot unused -FullscreenMode Follow
    & $resolve -Game tomb-raider-2013 -BridgeRoot unused -FullscreenMode Borderless
    & $resolve -Game tomb-raider-2013 -BridgeRoot unused -DevControl -DevDepthDX11
    & $resolve -Game batman-dx11 -BridgeRoot unused -DevControl -DevDepthDX11Gpu
    & $resolve -Game batman-dx11 -BridgeRoot unused -SourceDepthDX11 1
    & $resolve -Game tomb-raider-2013 -BridgeRoot unused -DevControl -SourceDepthDX11 2
    & $resolve -Game just-cause-2 -BridgeRoot unused -DevControl -DevDepthDX10
    & $resolve -Game just-cause-2 -BridgeRoot unused -SourceDepthDX10 1
    & $resolve -Game just-cause-2 -BridgeRoot unused -FullscreenMode Borderless -PreserveSourceSize
    & $resolve -Game portal2 -BridgeRoot unused -SourceDepthDX9 1 -PortalNoMSAA -Width 1920 -Height 1080 -Fullscreen
    & $resolve -Game portal2 -BridgeRoot unused -PortalNoMSAA -Native
    & $resolve -Game batman-dx9 -BridgeRoot unused -SourceDepthDX9 2
)
foreach ($bad in @(@{ Width=3840 }, @{ Height=2160 }, @{ Width=3840; Height=0 },
                   @{ DevControl=$true; DevDepthDX11=$true },
                   @{ DevControl=$true; DevDepthDX11Gpu=$true },
                   @{ DevControl=$true; DevDepthDX10=$true },
                   @{ SourceDepthDX10=2 },
                   @{ PortalNoMSAA=$true; Recover=$true },
                   @{ SourceDepthDX9=1; Native=$true },
                   @{ SourceDepthDX9=1; ReShadeOnly=$true },
                   @{ SourceDepthDX9=1; Recover=$true },
                   @{ PreserveSourceSize=$true },
                   @{ PreserveSourceSize=$true; FullscreenMode='Borderless' },
                   @{ SourceDepthDX11=1 },
                   @{ Windowed=$true; Fullscreen=$true }, @{ Borderless=$true; Windowed=$true },
                   @{ Fullscreen=$true; Borderless=$true }, @{ Native=$true; SourceBorderless=$true },
                   @{ ReShadeOnly=$true; SourceBorderless=$true }, @{ Native=$true; FullscreenMode='Follow' },
                   @{ SourceBorderless=$true; FullscreenMode='Follow' })) {
    try { $null = & $resolve -Game portal2 -BridgeRoot unused @bad }
    catch { continue }
    throw 'Invalid display request accepted'
}
foreach ($bad in @(@{}, @{ Native=$true; DevControl=$true }, @{ ReShadeOnly=$true; DevControl=$true })) {
    try { $null = & $resolve -Game batman-dx11 -BridgeRoot unused -DevDepthDX11 @bad }
    catch { continue }
    throw 'Depth diagnostics require a DEV DX11 source bridge'
}
foreach ($bad in @(@{}, @{ Native=$true; DevControl=$true }, @{ ReShadeOnly=$true; DevControl=$true },
                   @{ Recover=$true; DevControl=$true })) {
    try { $null = & $resolve -Game just-cause-2 -BridgeRoot unused -DevDepthDX10 @bad }
    catch { continue }
    throw 'Depth diagnostics require a new DEV DX10 source bridge'
}
foreach ($bad in @(@{ Native=$true }, @{ ReShadeOnly=$true }, @{ Recover=$true })) {
    try { $null = & $resolve -Game batman-dx11 -BridgeRoot unused -SourceDepthDX11 1 @bad }
    catch { continue }
    throw 'Source depth requires a new DX11 bridge session'
}
foreach ($api in 'portal2-vulkan','batman-dx11','just-cause-2') {
    foreach ($bad in @(@{PortalNoMSAA=$true}, @{SourceDepthDX9=1})) {
        try { $null = & $resolve -Game $api -BridgeRoot unused @bad }
        catch { continue }
        throw 'DX9-specific test request accepted by another API'
    }
}
try { $null = & $resolve -Game portal2-vulkan -BridgeRoot unused -SourceBorderless; throw 'Vulkan request accepted' }
catch { if ($_.Exception.Message -notmatch 'Direct3D bridge') { throw } }
$cases | ConvertTo-Json -Depth 4
"""
        env = os.environ | {key: str(self.root) for key in ("TEMP", "TMP", "TMPDIR")}
        run = subprocess.run(runner.PS + [script], cwd=Path(deploy.__file__).resolve().parents[2],
                             env=env, capture_output=True, timeout=30)
        self.assertEqual(run.returncode, 0, run.stderr.decode(errors="replace"))
        (full, source, native, windowed, size, follow, borderless, observed, sampled,
         half, single, dx10, dx10_half, preserved, dx9, portal_native, dx9_full) = json.loads(run.stdout)
        self.assertEqual(preserved["NRFullscreenMode"], 1)
        self.assertEqual(preserved["source"], {"SourceMaxFrameLatency": 0, "SourcePreserveSize": 1})
        defaults = {"SourceMaxFrameLatency": 0, "SourceWindowed": 0}
        self.assertEqual(dx10["source"], defaults | {"DevDepthDX10": 1})
        self.assertEqual(dx10_half["source"], defaults | {"SourceDepthDX10": 1})
        self.assertEqual(dx9["source"], defaults | {"SourceDepthDX9": 1})
        self.assertEqual(dx9["launch"], {"PortalNoMSAA": True, "Width": 1920, "Height": 1080, "Fullscreen": True})
        self.assertEqual(portal_native, {"launch": {"PortalNoMSAA": True}, "source": {}})
        self.assertEqual(dx9_full["source"], defaults | {"SourceDepthDX9": 2})
        self.assertEqual(dx9_full["launch"], {})
        self.assertEqual(half["source"], defaults | {"SourceDepthDX11": 1})
        self.assertEqual(single["source"], defaults | {"SourceDepthDX11": 2})
        self.assertNotIn("SourceDepthDX11", sampled["source"])
        self.assertEqual(observed["source"]["DevDepthDX11"], 1)
        self.assertNotIn("DevDepthDX11Gpu", observed["source"])
        self.assertEqual(sampled["source"], observed["source"] | {"DevDepthDX11Gpu": 1})
        self.assertNotIn("DevDepthDX11", borderless["source"])
        self.assertEqual(observed["launch"], {})
        self.assertEqual(full["launch"], {"Width": 3840, "Height": 2160, "Fullscreen": True})
        self.assertEqual(source["launch"], {})
        self.assertEqual(source["source"], {"SourceWindowed": 1, "SourceBorderless": 1,
                                            "SourceSyncInterval": 0, "SourceMaxFrameLatency": 1})
        self.assertEqual(native, {"launch": {"Borderless": True}, "source": {}})
        self.assertEqual(windowed["launch"], {"Windowed": True})
        self.assertNotIn("SourceBorderless", windowed["source"])
        self.assertEqual(size["launch"], {"Width": 3840, "Height": 2160})
        self.assertEqual(follow["NRFullscreenMode"], 0)
        self.assertEqual(borderless["NRFullscreenMode"], 1)
        self.assertNotIn("SourceWindowed", borderless["source"])
        self.assertNotIn("NRFullscreenMode", windowed)
        manifest = self.root / "bridge-inputs.json"
        runner.dump(manifest, json.loads(manifest.read_text()) | {"displayRequest": full})
        self.args.width, self.args.height, self.args.fullscreen = 3840, 2160, True
        self.assertEqual(deploy.preview(self.args, self.exe, self.context), self.source)
        self.args.borderless = True
        with self.assertRaisesRegex(ValueError, "display arguments"), self.transaction():
            self.fail()
        self.assertFalse(self.proxy.exists() or self.ini.exists())

    def test_portal_msaa_request_is_bound_to_launch_receipt(self):
        manifest = self.root / "bridge-inputs.json"
        existing = json.loads(manifest.read_text())
        request = {"source": {"SourceDepthDX9": 1}, "launch": {
            "PortalNoMSAA": True, "Width": 1920, "Height": 1080, "Fullscreen": True}}
        runner.dump(manifest, existing | {"displayRequest": request})
        self.args.width, self.args.height, self.args.fullscreen = 1920, 1080, True
        self.args.portal_no_msaa = True
        self.assertEqual(deploy.preview(self.args, self.exe, self.context), self.source)
        self.args.portal_no_msaa = False
        with self.assertRaisesRegex(ValueError, "display arguments"):
            deploy.preview(self.args, self.exe, self.context)
        self.assertFalse(self.proxy.exists() or self.ini.exists())

    def test_fullscreen_policy_is_read_from_the_source_game_only(self):
        manifest = self.root / "bridge-inputs.json"
        existing = json.loads(manifest.read_text())
        for value in (0, 1):
            request = {"launch": {}, "source": {}, "NRFullscreenMode": value}
            runner.dump(manifest, existing | {"displayRequest": request})
            good = f"[RenoDX.DLSS5]\nNRFullscreenMode={value}\n"
            (self.root / "NR-Nexus-Carrier/ReShade.ini").write_text(good, encoding="ascii")
            (self.root / "ReShade.ini").write_text(f"[RenoDX.DLSS5]\nNRFullscreenMode={1 - value}\n", encoding="ascii")
            with self.assertRaisesRegex(ValueError, "game-side configuration"):
                deploy.preview(self.args, self.exe, self.context)
            (self.root / "ReShade.ini").write_text(good, encoding="ascii")
            self.assertEqual(deploy.preview(self.args, self.exe, self.context), self.source)

    def test_custom_reshade32_stage_is_scoped_and_hash_bound(self):
        manifest = self.root / "bridge-inputs.json"
        inputs = json.loads(manifest.read_text())
        stage = self.root.parent / "alternate-x86"
        image(stage / "dxgi.dll", x86=True, dll=True)
        with (stage / "dxgi.dll").open("ab") as stream:
            stream.write(b"alternate build")
        inputs["sourceStage"] = str(stage)
        runner.dump(manifest, inputs)
        with self.assertRaisesRegex(ValueError, "differs from staged"):
            deploy.preview(self.args, self.exe, self.context)
        inputs["proxySha256"] = runner.sha(stage / "dxgi.dll")
        runner.dump(manifest, inputs)
        self.assertEqual(deploy.preview(self.args, self.exe, self.context), stage / "dxgi.dll")
        with self.transaction():
            self.assertEqual(runner.sha(self.proxy), inputs["proxySha256"])

    def test_alternate_host_outside_depot_rejected(self):
        manifest = self.root / "bridge-inputs.json"
        inputs = json.loads(manifest.read_text())
        runner.dump(manifest, inputs | {"sourceStage": str(self.exe.parent)})
        with self.assertRaisesRegex(ValueError, "Win32 test host"), self.transaction():
            self.fail()
        self.assertFalse(self.proxy.exists() or self.ini.exists())

    def test_win32_source_and_x64_carrier_select_independent_hosts(self):
        manifest = self.root / "bridge-inputs.json"
        payload = json.loads(manifest.read_text())
        host = self.root.parent / "alternate-x64/dxgi.dll"
        image(host, x86=False, dll=True)
        payload.update(sourceStage=str(self.source.parent), carrierStage=str(host.parent))
        payload["sha256"]["NR-Nexus-Carrier/dxgi.dll"] = runner.sha(host)
        runner.dump(manifest, payload)
        self.assertEqual(deploy.preview(self.args, self.exe, self.context), self.source)
        with host.open("ab") as changed:
            changed.write(b"replaced after staging")
        with self.assertRaisesRegex(ValueError, "selected x64 ReShade package"), self.transaction():
            self.fail()
        self.assertFalse(self.proxy.exists() or self.ini.exists())

    def test_x64_game_and_carrier_must_share_the_selected_host(self):
        self.args.game = "crysis64-dx10"
        self.exe = self.exe.parent / "Bin64/Crysis64.exe"
        image(self.exe, x86=False, dll=False)
        host = self.root.parent / "alternate-x64/dxgi.dll"
        image(host, x86=False, dll=True)
        image(self.root / deploy.FRONTEND64, x86=False, dll=True)
        manifest = self.root / "bridge-inputs.json"
        payload = json.loads(manifest.read_text())
        payload.update(game=self.args.game, sourceStage=str(host.parent), carrierStage=str(host.parent),
                       proxySha256=runner.sha(host), sha256={"NR-Nexus-Carrier/dxgi.dll": runner.sha(host)})
        runner.dump(manifest, payload | {"carrierStage": str(self.source.parent)})
        with self.assertRaisesRegex(ValueError, "same x64 package"):
            deploy.preview(self.args, self.exe, self.context)
        runner.dump(manifest, payload)
        self.assertEqual(deploy.preview(self.args, self.exe, self.context), host)
        with self.transaction():
            self.assertEqual(runner.sha(self.exe.with_name("dxgi.dll")), runner.sha(host))
        self.assertFalse(self.exe.with_name("dxgi.dll").exists())

    def test_preflight_no_writes_then_hold_and_restore_on_launch_failure(self):
        self.assertEqual(deploy.preview(self.args, self.exe, self.context), self.source)
        self.assertEqual(list(self.exe.parent.iterdir()), [self.exe])
        self.assertFalse((self.root / deploy.JOURNAL).exists())
        with self.assertRaisesRegex(RuntimeError, "launch failed"):
            with self.transaction():
                self.assertEqual(self.ini.read_text(), f"[INSTALL]\nBasePath={self.root}\n")
                self.assertEqual(runner.sha(self.proxy), runner.sha(self.source))
                self.assertFalse(self.proxy.samefile(self.source))
                for path in (self.ini, self.proxy):
                    with self.assertRaises(PermissionError):
                        path.write_bytes(b"concurrent change")
                raise RuntimeError("launch failed")
        self.assertEqual(list(self.exe.parent.iterdir()), [self.exe])
        state = json.loads((self.root / deploy.JOURNAL).read_text())
        self.assertTrue(state["largeAddressAware"])
        self.assertEqual(state["phase"], "restored")

    def test_existing_ini_wrong_architecture_and_live_process_are_rejected(self):
        self.ini.write_bytes(b"player settings")
        with self.assertRaises(FileExistsError), self.transaction():
            self.fail()
        self.assertEqual(self.ini.read_bytes(), b"player settings")
        self.ini.unlink()
        self.inventory.return_value = [{"ProcessId": 10}]
        with self.assertRaisesRegex(RuntimeError, "running"), self.transaction():
            self.fail()
        self.inventory.return_value = []
        image(self.source, x86=False, dll=True)
        with self.assertRaisesRegex(ValueError, "architecture"), self.transaction():
            self.fail()
        self.assertFalse(self.proxy.exists() or self.ini.exists())

    def test_live_carrier_defers_then_recovers(self):
        with self.assertRaisesRegex(RuntimeError, "running"):
            with self.transaction():
                self.inventory.side_effect = lambda p: [1] if Path(p).name == "nexus-carrier.exe" else []
        self.assertTrue(self.proxy.exists() and self.ini.exists())
        self.inventory.side_effect = None
        deploy.recover(self.args, self.exe, self.context)
        self.assertFalse(self.proxy.exists() or self.ini.exists())

    def test_dxgi_profile_uses_only_dxgi_and_redirect(self):
        self.args.game = "just-cause-2"
        self.exe = self.exe.rename(self.exe.with_name("JustCause2.exe"))
        manifest = self.root / "bridge-inputs.json"
        inputs = json.loads(manifest.read_text())
        runner.dump(manifest, inputs | {"game": self.args.game})
        with self.transaction():
            self.assertEqual({file.name for file in self.exe.parent.iterdir()},
                             {"JustCause2.exe", "dxgi.dll", "ReShade.ini"})
        self.assertEqual(list(self.exe.parent.iterdir()), [self.exe])

    def official_payload(self, game):
        self.args.game = game
        x86 = not game.startswith("crysis64-")
        if game == "just-cause-2":
            self.exe = self.exe.rename(self.exe.with_name("JustCause2.exe"))
        elif not x86:
            self.exe = self.exe.parent / "Bin64/Crysis64.exe"
            image(self.exe, x86=False, dll=False)
            image(self.root / deploy.FRONTEND64, x86=False, dll=True)
        stage = self.root.parent / "full-addon"
        lock = runner.ROOT / "host/reshade-official.lock.json"
        lock.parent.mkdir()
        hosts, files = {}, {}
        for name, arch in (("ReShade32.dll", "x86"), ("ReShade64.dll", "x64")):
            image(stage / name, x86=arch == "x86", dll=True)
            files[name] = dict(sha256=runner.sha(stage / name))
            hosts[arch] = dict(schema="nr-nexus-reshade-official/1", edition="full-addon",
                               architecture=arch, dll=name, dllSha256=files[name]["sha256"])
        runner.dump(lock, dict(schema="nr-nexus-reshade-official/1", edition="full-addon", files=files))
        for host in hosts.values():
            host["lockSha256"] = runner.sha(lock)
        self.source = stage / ("ReShade32.dll" if x86 else "ReShade64.dll")
        if deploy.TARGETS[game][1]:
            self.proxy = self.exe.with_name(deploy.TARGETS[game][1])
        hashes = {"NR-Nexus-Carrier/dxgi.dll": runner.sha(stage / "ReShade64.dll")}
        inputs = dict(game=game, candidate=str(self.args.candidate_dir), runId="fixture", official=True,
                      sourceStage=str(stage), carrierStage=str(stage), hosts=hosts, sha256=hashes,
                      proxySha256=runner.sha(self.source))
        if game in deploy.DX10_GAMES:
            arch = "x86" if x86 else "x64"
            relative = f"DX10/{arch}/nexus-dx10.dll"
            adapter = self.root / "nexus-dx10.dll"
            build = self.args.candidate_dir / "bridge"
            image(build / relative, x86=x86, dll=True)
            image(adapter, x86=x86, dll=True)
            hashes[adapter.name] = runner.sha(adapter)
            receipt = build / "bridge-build.json"
            runner.dump(receipt, dict(files=[dict(name=relative, sha256=hashes[adapter.name])]))
            inputs["dx10"] = dict(relative=relative, dll=adapter.name, receiptSha256=runner.sha(receipt),
                                  files={relative: hashes[adapter.name]})
            ini = self.root / "ReShade.ini"
            ini.write_text("[PROXY]\nEnableProxyLibrary=1\nProxyLibrary=nexus-dx10.dll\n", encoding="ascii")
            hashes[ini.name] = runner.sha(ini)
        runner.dump(self.root / "bridge-inputs.json", inputs)

    def official_vulkan(self, force):
        self.official_payload("portal2-vulkan")
        source = self.root / "bridge-inputs.json"
        inputs = json.loads(source.read_text())
        hashes = inputs["sha256"]
        inputs.update(devControl=False, displayRequest=dict(launch={}, NRFullscreenMode=int(force)))
        layer = self.root / "layer/ReShade32.dll"
        image(layer, x86=True, dll=True)
        manifest = dict(layer=dict(name="VK_LAYER_reshade", type="GLOBAL", library_path=r".\ReShade32.dll"))
        for directory in (layer.parent, self.source.parent):
            runner.dump(directory / "ReShade32.json", manifest)
        for path in layer.parent.iterdir():
            hashes["layer/" + path.name] = runner.sha(path)
        lock = runner.ROOT / "host/reshade-official.lock.json"
        identity = json.loads(lock.read_text())
        digest = hashes["layer/ReShade32.json"]
        identity["files"]["ReShade32.json"] = dict(sha256=digest)
        runner.dump(lock, identity)
        inputs["hosts"]["x86"].update(manifest="ReShade32.json", manifestSha256=digest)
        for host in inputs["hosts"].values():
            host["lockSha256"] = runner.sha(lock)
        candidate = self.args.candidate_dir / "bridge"
        files = {}
        for relative in (deploy.FRONTEND, "nexus-carrier.exe", deploy.WSI + ".dll", deploy.WSI + ".json",
                         *([deploy.EARLY_DISPLAY] if force else [])):
            key = deploy.CARRIER if relative == "nexus-carrier.exe" else relative
            for path in (candidate / relative, self.root / key):
                if path.suffix == ".json":
                    runner.dump(path, dict(layer=dict(name=deploy.WSI_LAYER, type="GLOBAL", library_arch="32",
                                                     library_path=r".\nexus-vulkan-wsi32.dll")))
                else:
                    image(path, x86=path.suffix != ".exe", dll=path.suffix != ".exe")
            files[relative] = hashes[key] = runner.sha(self.root / key)
        receipt = candidate / "bridge-build.json"
        runner.dump(receipt, dict(schema="nr-nexus-bridge-build/1", configuration="Release", devControl=False,
                                  commit="b" * 40, files=[dict(name=name, sha256=value) for name, value in files.items()]))
        inputs["vulkan_wsi"] = dict(directory="VulkanWSI/x86", dll="nexus-vulkan-wsi32.dll",
                                    manifest="nexus-vulkan-wsi32.json", enable=deploy.WSI_LAYER,
                                    files=files, receiptSha256=runner.sha(receipt))
        text = "[RenoDX.DLSS5]\nNRFullscreenMode=" + str(int(force)) + "\n"
        if force:
            inputs["wgl_component"] = dict(dll=deploy.EARLY_DISPLAY, relative=deploy.EARLY_DISPLAY,
                                           files=files, receiptSha256=runner.sha(receipt))
            text += "[ADDON]\nLoadFromDllMain=nexus-wgl32.dll\n"
        ini = self.root / "ReShade.ini"
        ini.write_text(text, encoding="ascii")
        hashes[ini.name] = runner.sha(ini)
        runner.dump(source, inputs)
        return layer

    def rhi_service(self, vk):
        """Distinct synthetic Steam and RHI trees, with the same build layout for both APIs."""
        import steam_game

        session = self.root.parent / ("a" * 32)
        session.mkdir()
        self.root = self.args.bridge_root = self.root.rename(session / "game")
        self.args.candidate_dir /= "Release"
        self.official_vulkan(True)
        self.args.game = "portal2-vulkan" if vk else "portal2"
        self.args.scene, self.args.launch_arg = "laser-intro", []
        self.args.capture_seconds, self.args.capture_script = 0, None
        self.args.fullscreen, self.args.windowed = True, False
        self.args.width, self.args.height = 3840, 2160
        base = self.exe.parent.parent
        profile = base / "userdata/1234/620/remote/cfg/config.cfg"
        self.location = (base, self.exe.parent, self.exe, base / "appmanifest.acf", 1)
        self.enterContext(patch.object(steam_game, "portal_profile", return_value=profile))
        self.enterContext(patch.dict(os.environ))
        for key in list(os.environ):
            if key.startswith("VK_") or key in ("DISABLE_VK_LAYER_reshade_1", "__COMPAT_LAYER"):
                del os.environ[key]
        for file in (profile, self.location[3], self.exe.parent / "portal2/maps/sp_a2_laser_intro.bsp",
                     self.exe.parent / "portal2/SAVE" / str(76561197960265728 + 1234) / "steam_autocloud.vdf"):
            file.parent.mkdir(exist_ok=True, parents=True)
            file.write_bytes(b"unbindall\n")

        inputs = deploy._read(self.root / "bridge-inputs.json")
        inputs.update(game=self.args.game, sourceBits=32, control="bridge", portalBinProxy=not vk)
        inputs["displayRequest"]["launch"] = dict(Fullscreen=True, Width=3840, Height=2160)
        carrier = self.root / "NR-Nexus-Carrier"
        layer = carrier / "Vulkan/ReShade32.dll" if vk else None
        wsi = carrier / "VulkanWSI/nexus-vulkan-wsi32.dll" if vk else None
        (self.root / "layer").rename(layer.parent if vk else session / "unused-layer")
        (self.root / "VulkanWSI/x86").rename(wsi.parent if vk else session / "unused-wsi")
        if not vk:
            del inputs["vulkan_wsi"]
            image(self.root / deploy.RHI_PROXY, x86=True, dll=True)
        ini = self.root / "ReShade.ini"
        ini.write_text(("" if vk else "[INSTALL]\nBasePath=..\n") + ini.read_text(), encoding="utf-8-sig")
        (carrier / ini.name).write_text("[GENERAL]\n", encoding="utf-8-sig")
        image(self.args.candidate_dir / steam_game.MODULES[0], x86=False, dll=True)
        runtime = "NR-Nexus/nvngx_dlssnr.dll"
        for path in (self.args.candidate_dir / runtime, carrier / runtime, carrier / "NR-Nexus/vfg.dll"):
            image(path, x86=False, dll=True)
        with (self.args.candidate_dir / runtime).open("ab") as old:
            old.write(b"old local build")
        runner.dump(runner.ROOT / "host/dlssnr-runtime-lock.json", {"dll": {"sha256": runner.sha(carrier / runtime)}})
        synthetic, actual = {}, {}
        image(self.exe.parent / "bin/engine.dll", x86=True, dll=True)
        for name in ("portal2.exe", "bin/shaderapidx9.dll", "bin/shaderapivk.dll", "bin/dxvk_d3d9.dll"):
            for directory in (self.root, self.exe.parent):
                image(directory / name, x86=True, dll=name.endswith(".dll"))
            with (self.root / name).open("ab") as stub:
                stub.write(b"stub")
            actual[name], synthetic[name] = runner.sha(self.exe.parent / name), runner.sha(self.root / name)
        receipt = "NR-Nexus-Carrier/rhi-bridge-install.json"
        runner.dump(self.root / receipt, {"Schema": 2})
        (self.root / "rhi_install.txt").write_bytes(b"fixture")
        hashes = inputs["sha256"] = {
            file.relative_to(self.root).as_posix(): runner.sha(file).upper() for file in self.root.rglob("*")
            if file.is_file() and file.name not in ("artifact-lifecycle.json", "bridge-inputs.json")}
        common = dict(id=session.name, owner="outer", rhiSha256="a" * 64, scenario="source-vk" if vk else "source-dx9")
        runner.dump(session / "artifact-lifecycle.json",
                    dict(schema="nr-nexus-test-output/1", status="Running", runId=common["owner"]))
        runner.dump(session / "session.json",
                    dict(common, official=True, pipeline=False, sourceExe=str(self.exe),
                         sourceExeSha256=runner.sha(self.exe), exeSha256=synthetic["portal2.exe"]))
        runner.dump(session / "inputs.json", [])
        self.plan = session / "evidence/20261226-install/plan.json"
        self.plan.parent.mkdir(parents=True)
        argv = ["-game", "portal2", "-steam", "-novid", *(["-vulkan"] if vk else []),
                "-fullscreen", "-w", "3840", "-h", "2160", "+save_disable", "1", "+sv_autosave", "0",
                "+save_screenshot", "0", "+map", "sp_a2_laser_intro"]
        ini_names = {name: hashes[name] for name in ("ReShade.ini", "NR-Nexus-Carrier/ReShade.ini")}
        def info(path):
            return dict(path=str(path), sha256=runner.sha(path))
        plan = dict(common, schema=deploy.RHI_SCHEMA, gameRoot=str(self.root), workingDirectory=str(self.root),
                    fileName=str(self.root / "portal2.exe"), exe=info(self.root / "portal2.exe"),
                    argv=argv, arguments=" ".join(argv), useShellExecute=not vk,
                    gameHost=info(layer or self.root / deploy.RHI_PROXY), carrierHost=info(carrier / "dxgi.dll"),
                    gameMode="official", carrierMode="official", ini=ini_names, synthetic=synthetic,
                    files={key: value for key, value in hashes.items()
                           if key not in {*synthetic, *ini_names, receipt, "rhi_install.txt"}},
                    receiptSha256=hashes[receipt], manifestSha256=hashes["rhi_install.txt"],
                    sessionSha256=runner.sha(session / "session.json"), inputsSha256=runner.sha(session / "inputs.json"),
                    source=dict(game=self.args.game, bits=32, api="vulkan" if vk else "dx9", exePath=str(self.exe),
                                exeSha256=runner.sha(self.exe), files=actual, builtInDxvk=vk,
                                module="bin/shaderapivk.dll" if vk else "bin/shaderapidx9.dll",
                                proxy=None if vk else deploy.RHI_PROXY),
                    environment=dict(VK_ADD_IMPLICIT_LAYER_PATH=str(layer.parent), VK_ADD_LAYER_PATH=str(wsi.parent),
                                     VK_LOADER_LAYERS_ENABLE=deploy.WSI_LAYER) if vk else {})
        for name, path in (("layer", layer), ("wsi", wsi)):
            plan[name] = str(path) if vk else None
            plan[name + "Manifest"] = str(path.with_suffix(".json")) if vk else None
            plan[name + "Relative"] = path.relative_to(self.root).as_posix() if vk else None
        runner.dump(self.plan, plan)
        inputs["installedLayout"] = dict(schema=deploy.RHI_SCHEMA, session=session.name, owner=common["owner"],
                                         plan=str(self.plan), sha256=runner.sha(self.plan))
        runner.dump(self.root / "bridge-inputs.json", inputs)
        return plan

    def verify_rhi_service(self, vk):
        import carrier_guard
        import steam_game

        plan = self.rhi_service(vk)
        host = Path(plan["gameHost"]["path"])
        preview = deploy.preview(self.args, self.exe, self.context)
        self.assertEqual(preview, host)
        cfg = steam_game.resolve_target(self.args, location=self.location, preview_host=preview)
        self.assertEqual(cfg["preview_proxy_input"], str(host))
        self.assertEqual(cfg["executable"], str(self.exe))
        self.assertNotIn(plan["exe"]["path"], cfg["carrier"]["hashes"])
        with self.transaction():
            cfg = steam_game.resolve_target(self.args, location=self.location)
            self.assertEqual(Path(cfg["carrier"]["source_host"]), host if vk else self.exe.parent / deploy.RHI_PROXY)
            with carrier_guard.fixed_inputs(cfg):
                env = steam_game.child_environment(cfg)
                self.assertEqual({key: env[key] for key in plan["environment"]}, plan["environment"])
                self.assertNotIn("VK_ADD_LAYER_PATH", os.environ)
                self.assertEqual(cfg["steam_args"], plan["argv"])
                self.assertIn("BasePath=" + str(self.root), self.ini.read_text())
                for path in (self.plan, host, self.exe.parent / plan["source"]["module"],
                             self.root / "NR-Nexus-Carrier/NR-Nexus/vfg.dll"):
                    with self.assertRaises(PermissionError):
                        path.write_bytes(b"changed")
                with self.assertRaisesRegex(ValueError, "verified RHI"):
                    steam_game.child_environment(dict(cfg, steam_args=cfg["steam_args"] + ["-other"]))
                with patch.dict(os.environ, __COMPAT_LAYER="foreign"), self.assertRaisesRegex(ValueError, "verified RHI"):
                    steam_game.child_environment(cfg)
        self.assertFalse(self.ini.exists())
        self.assertFalse((self.exe.parent / deploy.RHI_PROXY).exists())
        self.assertEqual(runner.sha(host), plan["gameHost"]["sha256"])

    def test_rhi_service_dx9_uses_installed_proxy_and_only_temporarily_redirects_the_game(self):
        self.verify_rhi_service(False)

    def test_rhi_service_vulkan_binds_both_installed_layers_to_original_build_keys(self):
        self.verify_rhi_service(True)

    def test_rhi_service_rejects_changed_installation_owner_source_or_plan(self):
        self.rhi_service(False)
        source = self.root / "bridge-inputs.json"
        inputs = deploy._read(source)
        for changes in (dict(devControl=True), dict(official=False),
                        dict(installedLayout=inputs["installedLayout"] | {"owner": "foreign"})):
            runner.dump(source, inputs | changes)
            with self.subTest(changes=changes), self.assertRaisesRegex(ValueError, "service"):
                deploy.preview(self.args, self.exe, self.context)
        runner.dump(source, inputs)
        ini = self.root / "ReShade.ini"
        text = ini.read_bytes()
        ini.write_bytes(text.replace(b"BasePath=..", b"BasePath=../.."))
        with self.assertRaisesRegex(ValueError, "base or add-on"):
            deploy.preview(self.args, self.exe, self.context)
        ini.write_bytes(text)
        with (self.exe.parent / "bin/shaderapivk.dll").open("ab") as renderer:
            renderer.write(b"changed")
        with self.assertRaisesRegex(ValueError, "Source file changed"):
            deploy.preview(self.args, self.exe, self.context)
        self.plan.write_text("{}")
        with self.assertRaisesRegex(ValueError, "changed RHI service plan"):
            deploy.preview(self.args, self.exe, self.context)
        self.assertFalse(self.ini.exists())

    def test_official_portal_vulkan_force_uses_two_private_layers_and_early_display(self):
        layer = self.official_vulkan(True)
        self.assertEqual(deploy.preview(self.args, self.exe, self.context), layer)
        extra = deploy.source_components(self.root, self.args.game)
        self.assertEqual(extra, {self.root / (deploy.WSI + ".dll"): "bridge/" + deploy.WSI + ".dll",
                                 self.root / deploy.EARLY_DISPLAY: "bridge/" + deploy.EARLY_DISPLAY})
        cfg = dict(game=self.args.game, bridge_root=str(self.root),
                   carrier=dict(source_runtime=list(map(str, extra)), hashes={str(p): runner.sha(p) for p in extra}))
        env = dict(VK_ADD_IMPLICIT_LAYER_PATH=str(layer.parent))
        private = deploy.private_vulkan_environment(cfg, env)
        self.assertEqual(private, dict(VK_ADD_LAYER_PATH=str(self.root / "VulkanWSI/x86"),
                                       VK_LOADER_LAYERS_ENABLE=deploy.WSI_LAYER))
        self.assertNotIn("VK_ADD_LAYER_PATH", env)
        for key in ("VK_LAYER_PATH", "VK_ADD_LAYER_PATH", "VK_LOADER_LAYERS_DISABLE", "VK_LOADER_LAYERS_ENABLE"):
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, "isolated"):
                deploy.private_vulkan_environment(cfg, env | {key: "foreign"})
        with self.transaction():
            self.assertEqual(set(self.exe.parent.iterdir()), {self.exe, self.ini})
            for path in (layer.with_suffix(".json"), self.root / (deploy.WSI + ".json")):
                with self.assertRaises(PermissionError):
                    path.write_bytes(b"changed")
        self.assertEqual(list(self.exe.parent.iterdir()), [self.exe])
        self.assertEqual(json.loads((self.root / deploy.JOURNAL).read_text())["phase"], "restored")

    def test_official_portal_vulkan_follow_omits_early_display_and_rejects_competing_layers(self):
        layer = self.official_vulkan(False)
        self.assertEqual(deploy.preview(self.args, self.exe, self.context), layer)
        self.assertEqual(list(deploy.source_components(self.root, self.args.game)), [self.root / (deploy.WSI + ".dll")])
        additional = self.root / "VulkanWSI/x86/extra.json"
        additional.write_text("{}")
        with self.assertRaisesRegex(ValueError, "WSI manifest"):
            deploy.preview(self.args, self.exe, self.context)
        additional.unlink()
        self.source.with_suffix(".json").write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "official x86 ReShade"):
            deploy.preview(self.args, self.exe, self.context)
        self.assertFalse(self.ini.exists())

    def test_official_portal_vulkan_rejects_incorrect_early_mode_or_changed_wsi(self):
        self.official_vulkan(True)
        ini = self.root / "ReShade.ini"
        prior = ini.read_bytes()
        ini.write_bytes(prior.replace(b"LoadFromDllMain", b"ProxyLibrary"))
        with self.assertRaisesRegex(ValueError, "early display"):
            deploy.preview(self.args, self.exe, self.context)
        ini.write_bytes(prior)
        with (self.root / (deploy.WSI + ".dll")).open("ab") as changed:
            changed.write(b"changed")
        with self.assertRaisesRegex(ValueError, "Vulkan source input"):
            deploy.preview(self.args, self.exe, self.context)
        self.assertFalse(self.ini.exists())

    def test_official_just_cause_2_rolls_back_only_game_proxy_and_redirect(self):
        self.official_payload("just-cause-2")
        self.assertEqual(deploy.preview(self.args, self.exe, self.context), self.source)
        self.assertEqual(list(self.exe.parent.iterdir()), [self.exe])
        with self.assertRaisesRegex(RuntimeError, "launch aborted"), self.transaction():
            self.assertEqual(runner.sha(self.proxy), runner.sha(self.source))
            self.assertFalse(self.proxy.samefile(self.source))
            self.assertEqual(self.ini.read_text(), f"[INSTALL]\nBasePath={self.root}\n")
            self.assertFalse((self.exe.parent / "nexus-dx10.dll").exists())
            self.assertTrue((self.root / "nexus-dx10.dll").is_file())
            raise RuntimeError("launch aborted")
        self.assertEqual(list(self.exe.parent.iterdir()), [self.exe])
        self.assertEqual(json.loads((self.root / deploy.JOURNAL).read_text())["phase"], "restored")

    def test_official_dx10_requires_the_right_adapter_host_and_source_ini(self):
        self.official_payload("crysis64-dx10")
        self.assertEqual(deploy.preview(self.args, self.exe, self.context), self.source)
        ini = self.root / "ReShade.ini"
        prior = ini.read_bytes()
        ini.write_bytes(b"[PROXY]\nEnableProxyLibrary=1\nProxyLibrary=other.dll\n")
        with self.assertRaisesRegex(ValueError, "adapter"), self.transaction():
            self.fail()
        ini.write_bytes(prior)
        adapter = self.root / "nexus-dx10.dll"
        image(adapter, x86=True, dll=True)
        with self.assertRaisesRegex(ValueError, "architecture"), self.transaction():
            self.fail()
        image(adapter, x86=False, dll=True)
        with self.source.open("ab") as changed:
            changed.write(b"changed")
        with self.assertRaisesRegex(ValueError, "official ReShade"), self.transaction():
            self.fail()
        self.assertEqual(list(self.exe.parent.iterdir()), [self.exe])

    def test_official_dx9_uses_the_x86_host_without_the_dx10_adapter(self):
        self.official_payload("portal2")
        with self.transaction():
            self.assertEqual(runner.sha(self.proxy), runner.sha(self.source))
            self.assertFalse((self.root / "nexus-dx10.dll").exists())
        self.assertFalse(self.ini.exists() or self.proxy.exists())

    def batman(self, game):
        self.args.game = game
        self.exe = self.exe.parent / "Binaries/Win32/BatmanAC.exe"
        image(self.exe, x86=True, dll=False)
        manifest = self.root / "bridge-inputs.json"
        runner.dump(manifest, json.loads(manifest.read_text()) | {"game": game})

    def test_batman_dx9_uses_win32_folder_and_waits_for_shared_tools(self):
        self.batman("batman-dx9")
        for name in ("BmLauncher.exe", "BatmanAC.com"):
            with self.subTest(name=name):
                self.inventory.side_effect = lambda path: [1] if path == self.exe.with_name(name) else []
                with self.assertRaisesRegex(RuntimeError, "running"), self.transaction():
                    self.fail()
                self.assertEqual(list(self.exe.parent.iterdir()), [self.exe])
        self.inventory.side_effect = None
        proxy = self.exe.with_name("d3d9.dll")
        with self.assertRaisesRegex(RuntimeError, "running"):
            with self.transaction():
                self.assertEqual(runner.sha(proxy), runner.sha(self.source))
                self.inventory.side_effect = lambda path: [1] if path.name == "BmLauncher.exe" else []
        self.assertTrue(proxy.exists())
        self.inventory.side_effect = None
        deploy.recover(self.args, self.exe, self.context)
        self.assertEqual(list(self.exe.parent.iterdir()), [self.exe])

    def test_batman_dx11_rejects_wrong_folder_and_dx9_proxy(self):
        self.batman("batman-dx11")
        other = self.exe.parent.parent / "BatmanAC.exe"
        image(other, x86=True, dll=False)
        with self.assertRaisesRegex(ValueError, "Unexpected game executable"):
            deploy.preview(self.args, other, self.context)
        collision = self.exe.with_name("d3d9.dll")
        collision.write_bytes(b"existing DX9 installation")
        with self.assertRaises(FileExistsError), self.transaction():
            self.fail()
        self.assertEqual(collision.read_bytes(), b"existing DX9 installation")
        collision.unlink()
        self.assertEqual(deploy.preview(self.args, self.exe, self.context), self.source)
        with self.transaction():
            self.assertEqual({p.name for p in self.exe.parent.iterdir()}, {"BatmanAC.exe", "dxgi.dll", "ReShade.ini"})
            self.assertEqual(runner.sha(self.exe.with_name("dxgi.dll")), runner.sha(self.source))
        self.assertEqual(list(self.exe.parent.iterdir()), [self.exe])

    def test_just_cause_controls_have_no_bridge_and_native_has_no_deployment(self):
        self.args.game = "just-cause-2"
        self.exe = self.exe.rename(self.exe.with_name("JustCause2.exe"))
        for mode in ("native", "reshade-only"):
            with self.subTest(mode=mode):
                root = self.args.bridge_root = self.root.parent / mode
                root.mkdir()
                marker = "artifact-lifecycle.json"
                runner.dump(root / marker, json.loads((self.root / marker).read_text()))
                inputs = dict(game=self.args.game, runId="fixture", candidate=str(self.args.candidate_dir),
                              control=mode, sha256={})
                if mode == "reshade-only":
                    (root / "ReShade.ini").write_bytes(b"[GENERAL]\nNoReloadOnInit=1\n")
                    inputs.update(proxySha256=runner.sha(self.source), sha256={"ReShade.ini": runner.sha(root / "ReShade.ini")})
                runner.dump(root / "bridge-inputs.json", inputs)
                expected = set() if mode == "native" else {"ReShade.ini", "dxgi.dll"}
                self.assertEqual(deploy.preview(self.args, self.exe, self.context),
                                 None if mode == "native" else self.source)
                with self.transaction():
                    self.assertEqual({file.name for file in self.exe.parent.iterdir()}, expected | {self.exe.name})
                state = json.loads((root / deploy.JOURNAL).read_text())
                self.assertEqual((state["control"], state["phase"], set(state["files"])), (mode, "restored", expected))
                self.assertEqual(list(self.exe.parent.iterdir()), [self.exe])

    def test_portal_bin_proxy_keeps_redirect_by_exe_and_checks_both_directories(self):
        folder = self.exe.parent / "bin"
        folder.mkdir()
        manifest = self.root / "bridge-inputs.json"
        runner.dump(manifest, json.loads(manifest.read_text()) | {"portalBinProxy": True})
        for collision in (self.proxy, folder / "dxgi.dll"):
            collision.write_bytes(b"other installation")
            with self.assertRaises(FileExistsError), self.transaction():
                self.fail()
            self.assertEqual(collision.read_bytes(), b"other installation")
            collision.unlink()
        with self.transaction():
            self.assertTrue(self.ini.exists())
            self.assertFalse(self.proxy.exists())
            self.assertEqual(runner.sha(folder / "d3d9.dll"), runner.sha(self.source))
        self.assertFalse(self.ini.exists())
        self.assertEqual(list(folder.iterdir()), [])

    def test_private_vulkan_layer_never_installs_a_game_proxy(self):
        self.args.game = "portal2-vulkan"
        layer = self.root / "layer/ReShade32.dll"
        image(layer, x86=True, dll=True)
        runner.dump(layer.with_suffix(".json"), {"layer": {"name": "VK_LAYER_reshade", "type": "GLOBAL",
                                                            "library_path": r".\ReShade32.dll"}})
        manifest = self.root / "bridge-inputs.json"
        inputs = json.loads(manifest.read_text())
        inputs.update(game=self.args.game)
        inputs["sha256"].update({f"layer/{p.name}": runner.sha(p) for p in layer.parent.iterdir()})
        runner.dump(manifest, inputs)
        self.assertEqual(deploy.preview(self.args, self.exe, self.context), layer)
        with self.transaction():
            self.assertEqual(set(self.exe.parent.iterdir()), {self.exe, self.ini})
            with self.assertRaises(PermissionError):
                layer.with_suffix(".json").write_bytes(b"unexpected change")
        self.assertFalse(self.ini.exists())
        self.assertTrue(layer.is_file())

    def test_crysis64_rejects_active_x86_stub_and_uses_x64_proxy(self):
        self.args.game = "crysis64-dx9"
        self.exe = self.exe.parent / "Bin64/Crysis64.exe"
        image(self.exe, x86=False, dll=False)
        stub = self.exe.with_name("Crysis.exe")
        image(stub, x86=True, dll=False)
        source = runner.ROOT / ".local/reshade-package/stage/dxgi.dll"
        image(source, x86=False, dll=True)
        image(self.root / deploy.FRONTEND64, x86=False, dll=True)
        manifest = self.root / "bridge-inputs.json"
        runner.dump(manifest, json.loads(manifest.read_text()) | {
            "game": self.args.game, "proxySha256": runner.sha(source),
            "sha256": {deploy.FRONTEND64: runner.sha(self.root / deploy.FRONTEND64)}})
        self.inventory.side_effect = lambda p: [1] if p == stub else []
        with self.assertRaisesRegex(RuntimeError, "running"), self.transaction():
            self.fail()
        self.inventory.side_effect = None
        with self.transaction():
            self.assertEqual(runner.sha(self.exe.with_name("d3d9.dll")), runner.sha(source))
        self.assertEqual(set(self.exe.parent.iterdir()), {self.exe, stub})

    def test_changed_carrier_or_redirected_context_stops_before_writes(self):
        with self.assertRaisesRegex(ValueError, "protected Steam"):
            deploy.preview(self.args, self.exe, {"redirected": True})
        image(self.root / deploy.CARRIER, x86=True, dll=False)
        with self.assertRaisesRegex(ValueError, "architecture"), self.transaction():
            self.fail()
        self.assertFalse(self.proxy.exists() or self.ini.exists())

    def test_same_bytes_replacement_is_not_adopted(self):
        with self.assertRaisesRegex(RuntimeError, "running"):
            with self.transaction():
                self.inventory.return_value = [1]
        self.inventory.return_value = []
        self.proxy.rename(self.proxy.with_suffix(".saved"))
        self.proxy.write_bytes(self.source.read_bytes())
        with self.assertRaisesRegex(RuntimeError, "unowned"):
            deploy.recover(self.args, self.exe, self.context)
        self.assertTrue(self.proxy.exists() and self.ini.exists())

    def test_second_copy_failure_rolls_back_both_files(self):
        original = deploy._install

        def fail_proxy(path, content, record, publish, locks):
            if path == self.proxy:
                def publish():
                    raise RuntimeError("receipt interrupted")
            original(path, content, record, publish, locks)

        with patch.object(deploy, "_install", fail_proxy), self.assertRaisesRegex(RuntimeError, "receipt interrupted"):
            with self.transaction():
                self.fail()
        self.assertFalse(self.proxy.exists() or self.ini.exists())


class CaptureReport(unittest.TestCase):
    def setUp(self):
        base = runner.ROOT / "tmp/cross-api/deploy"
        base.mkdir(parents=True, exist_ok=True)
        self.root = root = Path(self.enterContext(tempfile.TemporaryDirectory(dir=base)))
        self.trial = trial = root / "game-test/20260101T000000Z-abcdef"
        capture = trial / "carrier-capture"
        capture.mkdir(parents=True)
        (root / "NR-Nexus-Carrier").mkdir()
        source = dict(pid=10, created=1, hwnd=41, path=str(root / "game.exe"))
        runner.dump(root / deploy.JOURNAL, dict(runId="test", game="portal2", phase="restored",
                                                executable=source["path"], exeSha256="a" * 64))
        runner.dump(trial / "target.json", dict(game="portal2", platform="steam", bridge_root=str(root),
                                                executable=source["path"], carrier=dict(game_sha256="a" * 64)))
        output = dict(pid=20, created=2, hwnd=42, path=str(root / deploy.CARRIER))
        runner.dump(trial / "carrier-process.json", dict(source=source, carrier=output | {"generation": 1}))
        runner.dump(trial / "capture-script-result.json", dict(pid=10, exit_code=0))
        runner.dump(trial / "result.json", dict(result="passed", safe_exit="normal_exit_confirmed",
                                               guard="verified_original_hashes_and_released"))
        runner.dump(trial / "guard-complete.json", dict(verified=True, owned_process_exited=True, collectors_stopped=True))
        frames = [fixture_metrics.frame(n) for n in range(9, 14)]
        diagnostics = (root / deploy.CARRIER).with_name("NR-Nexus-Bridge.jsonl")
        sessions = fixture_metrics.session(frames)
        sessions += fixture_metrics.session(frames, header=fixture_metrics.HEADER | {"generation": 2})
        diagnostics.write_text("".join(json.dumps(row) + "\n" for row in sessions))
        self.wire = capture / "presentmon.npm1"
        self.wire.write_text(fixture_metrics.wire(fixture_metrics.packet(n) for n in range(9, 14)))
        self.capture = capture / "capture.json"
        runner.dump(self.capture, dict(schema="nr-nexus-carrier-capture/1", ok=True, session=fixture_metrics.HEADER,
                                      start_qpc=100, end_qpc=130, source_frames=3, source=source, output=output,
                                      display_epoch=1, diagnostics=str(diagnostics),
                                      presentmon=dict(chain=7, sha256=runner.sha(self.wire))))

    def hot_fixture(self, *, rebuild=True, replacement=8):
        import carrier_capture as capture

        sample = deploy._read(self.capture)
        plan = self.root / "bridge-hot-settings.json"
        entries = ["1:NRUnifiedDLSSSR=1", "8:NRUnifiedDLSSSR=0"]
        runner.dump(plan, dict(schema="nr-nexus-bridge-hot/1", seconds=10, hot_settings=entries))
        edits = capture.hot_schedule(entries, 10)
        sample.update(end_qpc=10100, sample_kind="hot_transitions", hot_settings=edits, steady_state=False,
                      hot_settings_sha256=runner.sha(plan), output_rebinds=[])
        for i, edit in enumerate(edits):
            tick = 100 + edit["offset_ms"]
            # No complete Carrier frame falls between the second readback
            # and the source taking over. This is a genuine empty slice.
            edit.update(sent_qpc=tick, sent_epoch=1 + (3 * i if rebuild else 0), receipt_qpc=tick + 8,
                        readback_qpc=tick + (49 if i else 20), request_id=str(i),
                        receipt=dict(id=str(i), value=edit["value"], ok=True, status="applied"),
                        readback=dict(method="sr", value=edit["value"]))
        frames, packets, edges = [], [], []
        if rebuild:
            for i, tick in enumerate((1150, 8150)):
                for phase, delta, elapsed in (("source", 1, 0), ("created", 2, 10), ("visible", 3, 28)):
                    edges.append(dict(fixture_metrics.HEADER, type="output", phase=phase, flags=3, hr=0,
                                      sequence=tick // 10 + (2 if phase == "visible" else 0),
                                      display_epoch=1 + i * 3 + delta, qpc=tick + elapsed))
        for n in (10, 11, 109, 112, 113, 114, 117, 118, 119, 809, 812, 813, 817, 818, 819, 1009, 1010):
            hidden = rebuild and n in (117, 817)
            epoch = 1 + (3 * ((n >= 117) + (n >= 817)) - hidden if rebuild else 0)
            frames.append(fixture_metrics.frame(n, visible=not hidden, display_epoch=epoch))
            packets.append(fixture_metrics.packet(n, chain=99 if hidden else replacement if epoch == 4 else 7))
        trace = fixture_metrics.session(frames)
        records = sorted(trace[1:-1] + edges, key=lambda r: r.get("qpc", r.get("presented_qpc")))
        diagnostics = Path(sample["diagnostics"])
        diagnostics.write_text("".join(json.dumps(r) + "\n" for r in [trace[0], *records, trace[-1]]))
        self.wire.write_text(fixture_metrics.wire(packets))
        feed = capture.Feed(diagnostics, 10, 1, 10, 1000)
        feed.add(trace[0])
        feed.locked, feed.epoch, feed.observation, feed.observation_end = True, 1, sample, 10100
        with patch.object(capture, "clock", return_value=10200):
            for row in records:
                feed.add(row)
        visible = feed.select(100, 10100)
        sample.update(source_frames=len(visible))
        if rebuild:
            sample.update(observe_rebind=True, final_display_epoch=feed.epoch, rebind_observed=True)
            capture.output_segments(self.wire, sample, visible)
        else:
            packets, sample["presentmon"] = capture.output_packets(self.wire, sample["session"], 103, 10096)
            sample["hot_intervals"] = capture.hot_intervals(sample, visible, packets)
        runner.dump(self.capture, sample)
        return sample

    def test_hot_switch_back_keeps_only_independent_visible_intervals(self):
        self.hot_fixture()
        analysis = deploy.summarize_capture(self.root, 0)
        self.assertTrue(analysis["passed"], analysis)
        self.assertEqual(analysis["metrics"], "segmented")
        self.assertFalse(analysis["aggregate_display_available"])
        result, = deploy._read(self.root / "bridge-metrics.json")["sessions"]
        self.assertFalse(result["display"]["available"] or result["steady_state"])
        self.assertEqual([h["visible_epoch"] for h in result["output_handoffs"]], [4, 7])
        self.assertEqual([s["chain"] for s in result["segments"]], [7, 7, 8, 8, 7])
        self.assertEqual([s["source"]["frames"] for s in result["segments"]], [3, 3, 3, 0, 3])
        self.assertEqual(result["segments"][3]["display"]["reason"], "no_active_frames")

    def test_hot_without_rebuild_or_with_reused_chain_stays_nonsteady(self):
        for rebuild in (False, True):
            with self.subTest(rebuild=rebuild):
                self.hot_fixture(rebuild=rebuild, replacement=7)
                result, = deploy.capture_metrics(self.root, self.trial)["sessions"]
                self.assertTrue(result["segments_verified"])
                self.assertEqual(len(result["segments"]), 5 if rebuild else 3)
                self.assertFalse(result["display"]["available"])

    def test_protected_hot_rejects_edited_edges_lost_intervals_and_wrong_request(self):
        sample = self.hot_fixture()
        for target, key, value in ((sample, "final_display_epoch", 4), (sample, "hot_settings_sha256", "0" * 64),
                                   (sample["hot_settings"][1], "sent_epoch", 1),
                                   (sample["hot_settings"][1], "value", True),
                                   (sample["output_rebinds"][0], "processor_pid", 30),
                                   (sample["output_rebinds"][2], "qpc", 1179),
                                   (sample["output_rebinds"][3], "preceding_request_id", "0"),
                                   (sample["output_handoffs"][0], "hidden_frames", 0),
                                   (sample["presentmon"]["segments"][1], "display_epoch", 1),
                                   (sample["hot_intervals"][1], "source_frames", 0)):
            prior = target[key]
            target[key] = value
            runner.dump(self.capture, sample)
            with self.subTest(field=key), self.assertRaises(ValueError):
                deploy.capture_metrics(self.root, self.trial)
            target[key] = prior

    def test_scope_excludes_other_frames_and_generations(self):
        analysis = deploy.summarize_capture(self.root, 0)
        self.assertTrue(analysis["passed"])
        report = json.loads((self.root / "bridge-metrics.json").read_text())
        session, = report["sessions"]
        self.assertEqual((session["active_frames"], session["display"]["displayed"]), (3, 3))
        self.assertEqual(session["session"]["generation"], 1)
        self.assertEqual(session["excluded"]["outside_window"], 2)

    def test_protected_termination_retains_metrics_but_fails_run(self):
        path = self.trial / "result.json"
        runner.dump(path, json.loads(path.read_text()) | {"safe_exit": "owned_process_terminated"})
        analysis = deploy.summarize_capture(self.root, 0)
        self.assertEqual(analysis["metrics"], "available")
        self.assertTrue(analysis["guard_verified"])
        self.assertFalse(analysis["passed"] or analysis["normal_exit"])
        self.assertTrue((self.root / "bridge-metrics.json").is_file())

    def test_tool_result_does_not_mask_failed_trial(self):
        tool = self.trial.parent / "ocr-tool"
        tool.mkdir()
        runner.dump(tool / "result.json", dict(result="passed", safe_exit="normal_exit_confirmed"))
        path = self.trial / "result.json"
        runner.dump(path, json.loads(path.read_text()) | dict(result="failed", safe_exit="owned_process_terminated"))
        analysis = deploy.summarize_capture(self.root, 1)
        self.assertEqual(analysis["trial"], str(self.trial.relative_to(self.root)))
        self.assertEqual(analysis["runner_result"], "failed")
        self.assertEqual(analysis["deployment"], "restored")
        self.assertEqual(analysis["metrics"], "available")
        self.assertTrue(analysis["guard_verified"] and analysis["capture_verified"])
        self.assertFalse(analysis["passed"] or analysis["normal_exit"])
        self.assertTrue((self.root / "bridge-metrics.json").is_file())

    def test_tool_only_cannot_replace_a_trial(self):
        self.trial.rename(self.trial.parent / "ocr-tool")
        analysis = deploy.summarize_capture(self.root, 0)
        self.assertIn("Expected one protected Steam trial", analysis["error"])
        self.assertFalse(analysis["passed"] or (self.root / "bridge-metrics.json").exists())

    def test_ambiguous_attempts_fail_even_if_only_one_finished(self):
        (self.trial.parent / "20260101T000001Z-123abc").mkdir()
        analysis = deploy.summarize_capture(self.root, 0)
        self.assertIn("Expected one protected Steam trial", analysis["error"])
        self.assertFalse(analysis["passed"] or (self.root / "bridge-metrics.json").exists())

    def test_trial_must_match_original_game_and_deployment(self):
        path = self.trial / "target.json"
        target = json.loads(path.read_text())
        for change in (dict(platform="other"), dict(game="just-cause-2"), dict(bridge_root=str(self.root.parent)),
                       dict(executable="other.exe"), dict(carrier=dict(game_sha256="b" * 64))):
            with self.subTest(change=change):
                runner.dump(path, target | change)
                with patch.object(deploy, "_new_report") as save:
                    analysis = deploy.summarize_capture(self.root, 0)
                self.assertIn("differs from the deployment", analysis["error"])
                self.assertFalse(analysis["passed"] or analysis["guard_verified"])
                save.assert_called_once_with(self.root / "bridge-analysis.json", analysis)

    def test_missing_guard_or_nonzero_runner_cannot_pass(self):
        (self.trial / "guard-complete.json").unlink()
        analysis = deploy.summarize_capture(self.root, 1)
        self.assertFalse(analysis["guard_verified"] or analysis["passed"])
        self.assertIn("guard-complete.json", analysis["receipt_errors"])
        self.assertEqual(analysis["metrics"], "available")

    def test_wrong_window_frequency_or_epoch_rejected(self):
        sample = json.loads(self.capture.read_text())
        for changes in ({"output": sample["output"] | {"hwnd": 43}}, {"display_epoch": 3},
                        {"session": sample["session"] | {"frequency": 2000}},
                        {"session": sample["session"] | {"generation": 2}}):
            with self.subTest(changes=changes):
                runner.dump(self.capture, sample | changes)
                with self.assertRaises(ValueError):
                    deploy.capture_metrics(self.root, self.trial)

    def test_modified_wire_fails_analysis_and_preserves_capture(self):
        original = self.capture.read_bytes()
        self.wire.write_bytes(b"foreign collector")
        analysis = deploy.summarize_capture(self.root, 0)
        self.assertFalse(analysis["passed"])
        self.assertIn("hash mismatch", analysis["error"])
        self.assertFalse((self.root / "bridge-metrics.json").exists())
        self.assertEqual(self.capture.read_bytes(), original)

    def test_powershell_postprocess_preserves_failed_runner_status(self):
        # Invoke only the post-run function. Never dot-source the game launcher.
        script = r"""
$ErrorActionPreference = 'Stop'
$project = $PWD.Path
$Python = $env:BRIDGE_TEST_PYTHON
$path = Join-Path $project 'tools/game-test/bridge_deploy.ps1'
$ast = [Management.Automation.Language.Parser]::ParseFile($path, [ref]$null, [ref]$null)
$fn = $ast.Find({param($n) $n -is [Management.Automation.Language.FunctionDefinitionAst] -and
                          $n.Name -eq 'Invoke-BridgeCaptureAnalysis'}, $false)
$Directory = $env:BRIDGE_TEST_ROOT
$RunnerCode = 1
& $fn.Body.GetScriptBlock()
"""
        env = os.environ | {key: str(self.root) for key in ("TEMP", "TMP", "TMPDIR", "BRIDGE_TEST_ROOT")}
        env["BRIDGE_TEST_PYTHON"] = sys.executable
        run = subprocess.run(runner.PS + [script], cwd=runner.ROOT, env=env, capture_output=True, timeout=30)
        self.assertNotEqual(run.returncode, 0)
        receipt = self.root / "bridge-analysis.json"
        self.assertTrue(receipt.exists(), run.stderr.decode(errors="replace"))
        analysis = json.loads(receipt.read_text())
        self.assertEqual(analysis["runner_exit_code"], 1)
        self.assertTrue(analysis["normal_exit"] and analysis["guard_verified"])
        self.assertEqual(analysis["metrics"], "available")
        self.assertFalse(analysis["passed"])

    def test_powershell_checks_host_receipt_even_without_strict_mode(self):
        # No real ReShade binaries are required. Test only the receipt reader.
        host = self.root / "host/dxgi.dll"
        image(host, x86=False, dll=True)
        lock = runner.ROOT / "host/reshade-build.lock.json"
        build = json.loads(lock.read_text())
        runner.dump(host.with_name("SOURCE.json"), dict(
            schema="nr-nexus-reshade-source/1", architecture="x64", configuration=build["configuration"],
            addonApi=build["addonApi"], fullAddonLevel=build["fullAddonLevel"], dll=host.name,
            sourceTag=build["source"]["tag"], sourceTree=build["source"]["tree"], dllSha256=runner.sha(host),
            sourceRevision=build["source"]["revision"], buildLockSha256=runner.sha(lock)))
        script = r"""
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$project = $PWD.Path
. ./tests/test-support.ps1
. ./tools/reshade-package/bridge-rules.ps1
$path = Join-Path $project 'tools/game-test/bridge_deploy.ps1'
$ast = [Management.Automation.Language.Parser]::ParseFile($path, [ref]$null, [ref]$null)
$fn = $ast.Find({param($n) $n -is [Management.Automation.Language.FunctionDefinitionAst] -and
                          $n.Name -eq 'Get-VerifiedBridgeHost'}, $false)
. ([scriptblock]::Create($fn.Extent.Text))
$BridgeSupport = $false
$stage = $env:BRIDGE_TEST_HOST
$plain = Get-VerifiedBridgeHost $stage x64
if ($null -ne $plain.compatibility -or $null -ne $plain.bridgeHdr) { throw 'Unexpected adaptations' }
$BridgeSupport = $true
try { Get-VerifiedBridgeHost $stage x64; throw 'Plain host was accepted as bridge-ready' }
catch { if ($_.Exception.Message -notmatch 'BridgeSupport') { throw } }
$BridgeSupport = $false
$receipt = Join-Path $stage 'SOURCE.json'
$data = Get-Content -LiteralPath $receipt -Raw | ConvertFrom-Json -AsHashtable
$data.bridgeHdr = @{ rule = 'unknown' }
$data | ConvertTo-Json | Set-Content -LiteralPath $receipt
try { Get-VerifiedBridgeHost $stage x64; throw 'Invalid HDR receipt was accepted' }
catch { if ($_.Exception.Message -cne 'Unrecognized ReShade HDR bridge rule.') { throw } }
exit 0
"""
        env = os.environ | {key: str(self.root) for key in ("TEMP", "TMP", "TMPDIR")}
        env["BRIDGE_TEST_HOST"] = str(host.parent)
        run = subprocess.run(runner.PS + [script], cwd=runner.ROOT, env=env, capture_output=True, timeout=30)
        self.assertEqual(run.returncode, 0, run.stderr.decode(errors="replace"))

    def test_vfg_runtime_is_complete_or_rejected(self):
        # Exercise the real resolver without linking or loading a runtime.
        script = r"""
$ErrorActionPreference = 'Stop'
. ./tests/cross_api/runtime.ps1
$lock = Get-Content -LiteralPath host/nvidia-vfg-lock.json -Raw | ConvertFrom-Json
$prefix = 'NR-Nexus-Carrier/NR-Nexus/nvidia-vfg/nvvfx/libs/'
$paths = [ordered]@{}
foreach ($name in $lock.runtime) { $paths[$prefix + $name] = 'candidate' }
Add-BridgeRuntimeInputs $paths
if ($paths.Count -ne 5 -or ($paths.Values -ne 'candidate')) { throw 'Candidate runtime changed.' }
$paths.Remove($prefix + $lock.runtime[0])
try { Add-BridgeRuntimeInputs $paths; throw 'Partial runtime was accepted.' }
catch { if ($_.Exception.Message -notlike 'An incomplete VFG runtime*') { throw } }
$depot = Join-Path $PWD.Path ".local/temporal/nvidia-vfx-python-$($lock.wheel.version)/nvvfx/libs"
$missing = @($lock.runtime | Where-Object { -not (Test-Path -LiteralPath (Join-Path $depot $_) -PathType Leaf) })
$paths = [ordered]@{}
if ($missing.Count) {
    try { Add-BridgeRuntimeInputs $paths; throw 'A missing VFG runtime was accepted.' }
    catch { if ($_.Exception.Message -notlike 'Missing VFG test input:*') { throw } }
    return
}
Add-BridgeRuntimeInputs $paths
foreach ($name in $lock.runtime) {
    $expected = Join-Path $depot $name
    if ($paths[$prefix + $name] -ne $expected) { throw "Wrong VFG depot path: $name" }
}
"""
        env = os.environ | {key: str(self.root) for key in ("TEMP", "TMP", "TMPDIR")}
        run = subprocess.run(runner.PS + [script], cwd=runner.ROOT, env=env, capture_output=True, timeout=30)
        self.assertEqual(run.returncode, 0, run.stderr.decode(errors="replace"))


if __name__ == "__main__":
    unittest.main()
