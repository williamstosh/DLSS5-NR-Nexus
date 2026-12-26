# Dual-PID cold start. No games, global layers, hot changes or extra collectors.
# ./tests/cross_api/carrier_startup.ps1 -Fixture <source_build.ps1 x86 exe> -ReShadeBridgeDirectory <official> -Settings @{ ... }
# -StageOnly verifies the deployment and releases the links without starting a window.
# startup/capture.json reports the first handoff and the largest observed
# source-to-handoff scan gap, never the unobserved time before ETW starts.
# A verified collection may have gap_available=false. Keep both NPM1 wires.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Fixture,
    [Parameter(Mandatory)][string]$ReShadeBridgeDirectory,
    [hashtable]$Settings = @{},
    [ValidateSet('Follow','Borderless')][string]$FullscreenMode = 'Borderless',
    [ValidateRange(264,8192)][int]$Width = 1920,
    [ValidateRange(64,8192)][int]$Height = 1080,
    [ValidateRange(1,240)][int]$Fps = 60,
    [ValidateRange(3,60)][int]$CaptureSeconds = 14,
    [switch]$StageOnly
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot '../test-support.ps1')
$repo = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))

function Get-StartupPlan($PlanPath) {
    $source = [IO.Path]::GetFullPath($Fixture,$repo)
    Assert-TestArtifactPath $source
    if ([IO.Path]::GetRelativePath($repo,$source) -notmatch '^tmp\\cross-api\\fixture\\[^\\]+\\source_app\.exe$') {
        throw 'Use an isolated source_build.ps1 fixture.'
    }
    $marker = Get-Content -LiteralPath (Join-Path (Split-Path $source) 'artifact-lifecycle.json') -Raw | ConvertFrom-Json
    if ($marker.status -ne 'Passed' -or $marker.entry -ine (Join-Path $PSScriptRoot 'source_build.ps1')) {
        throw 'Missing synthetic source build receipt.'
    }
    $parameters = @{ Fixture=$source; ReShadeBridgeDirectory=$ReShadeBridgeDirectory; OutputDirectory=$PlanPath
        Api='dx11'; Architecture='x86'; Seconds=$CaptureSeconds+18; DevControl=$true; StageOnly=$true
        Settings=$Settings; FullscreenMode=$FullscreenMode; Width=$Width; Height=$Height; Fps=$Fps }
    . (Join-Path $PSScriptRoot 'pipeline.ps1') @parameters | Out-Host
    if (!$official -or $outcome -ne 'Passed') { throw 'Expected verified official ReShade Add-on hosts.' }
    [pscustomobject]@{ paths=$paths; environment=$environment; request=$request; hosts=$hosts }
}

function Send-StartupIdentity($Target, $ParentId) {
    $wire = [ordered]@{ pid=$Target.Id; created=$Target.StartTime.ToFileTimeUtc(); parent=$ParentId
        qpc=[Diagnostics.Stopwatch]::GetTimestamp() }
    $listener.StandardInput.WriteLine(($wire | ConvertTo-Json -Compress))
}

function Bind-StartupCarrier($Source) {
    if ($Source.Path -ine $exe -or $Source.HasExited) { throw 'Unexpected source process.' }
    Send-StartupIdentity $Source $PID
    $started = [Diagnostics.Stopwatch]::StartNew()
    $filter = "ParentProcessId=$($Source.Id) AND Name='nexus-carrier.exe'"
    while (!$Source.HasExited -and !$listener.HasExited -and $started.Elapsed.TotalSeconds -lt 9) {
        # Ask only about this source's direct child. The session row and
        # NR-BRIDGE announcement need not exist when the process is created.
        $rows = @(Get-CimInstance Win32_Process -Filter $filter -Property ProcessId,ParentProcessId,ExecutablePath,CommandLine -OperationTimeoutSec 2)
        if (!$rows.Count) { [void]$Source.WaitForExit(10); continue }
        if ($rows.Count -ne 1 -or $rows[0].ParentProcessId -ne $Source.Id -or $rows[0].ExecutablePath -ine $backend -or
            $rows[0].CommandLine -notmatch ('^"' + [regex]::Escape($backend) + '" --session [1-9]\d*$')) {
            throw 'Unexpected Carrier launch.'
        }
        $child = $live.child = [Diagnostics.Process]::GetProcessById($rows[0].ProcessId)
        $null = $child.Handle
        if ($child.Path -ine $backend -or $child.StartTime -lt $Source.StartTime -or $child.HasExited -or $Source.HasExited) {
            throw 'Startup process identity changed.'
        }
        Send-StartupIdentity $child $Source.Id
        $listener.StandardInput.Close()
        if (!$listener.WaitForExit(($CaptureSeconds+16)*1000) -or $listener.ExitCode -or $child.HasExited -or $Source.HasExited) {
            throw 'Collector failed or an endpoint exited during startup. See startup/capture.json and observer.log.'
        }
        return
    }
    throw 'No matching live Carrier before the startup deadline.'
}

$output = Initialize-TestOutput (Join-Path $repo "tmp/cross-api/pipeline/carrier-startup-$([guid]::NewGuid().ToString('N'))")
$carrier = Join-Path $output 'NR-Nexus-Carrier'
$backend = Join-Path $carrier 'nexus-carrier.exe'
$exe = Join-Path $output 'source_app.exe'
$capture = Join-Path $output 'startup'
$live = @{child=$null}
$listener = $null
$outcome = 'Failed'
try {
    $planPath = Join-Path $output 'plan'
    $plan = Get-StartupPlan $planPath
    $manifest = Get-Content -LiteralPath (Join-Path $planPath 'inputs.json') -Raw | ConvertFrom-Json
    foreach ($item in $manifest) {
        $dest = Join-Path $output $item.path
        Add-TestReadOnlyInputLink $output $plan.paths[$item.path] $dest -SharedFixtureRoot $env:NR_NEXUS_NGX_RUNTIME_DIR
        if ((Get-FileHash -LiteralPath $dest).Hash -cne $item.sha256) { throw "Input changed: $($item.path)" }
    }
    foreach ($relative in 'ReShade.ini','NR-Nexus-Carrier/ReShade.ini') {
        # The host writes an isolated per-run config, never the plan or shared input.
        Copy-Item -LiteralPath (Join-Path $planPath $relative) -Destination (Join-Path $output $relative)
    }
    $manifest | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $output 'inputs.json')
    $request = $plan.request
    $request.route = 'carrier_startup'
    $request.launcher_pid = $PID
    $request.stage_only = [bool]$StageOnly
    $request.capture_seconds = $CaptureSeconds
    if ($env:NR_NEXUS_DUAL_PRESENTMON -or $env:NR_NEXUS_DUAL_PRESENTMON_SHA256) {
        if (!$env:NR_NEXUS_DUAL_PRESENTMON -or $env:NR_NEXUS_DUAL_PRESENTMON_SHA256 -notmatch '^[0-9a-f]{64}$') {
            throw 'Provide the project test monitor path and hash together.'
        }
        $request.external_monitor = $env:NR_NEXUS_DUAL_PRESENTMON_SHA256.ToLowerInvariant()
    }
    $request | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $output 'request.json')
    if ($StageOnly) { $outcome = 'Passed'; return }
    $global:NexusTestOutputs[$output].retainedPaths += @('startup/presentmon.npm1','startup/work')
    . (Join-Path $repo 'tools/game-test/resolve-python.ps1')
    $python = Resolve-NrNexusPython -RepositoryRoot $repo
    [void][IO.Directory]::CreateDirectory($capture)
    $start = [Diagnostics.ProcessStartInfo]::new($python)
    foreach ($argument in '-B',(Join-Path $PSScriptRoot 'carrier_startup.py'),$output) { $start.ArgumentList.Add($argument) }
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.RedirectStandardInput = $start.RedirectStandardOutput = $start.RedirectStandardError = $true
    $start.StandardInputEncoding = [Text.UTF8Encoding]::new($false)
    $start.WorkingDirectory = $output
    $start.Environment['NR_NEXUS_OBSERVE_SOURCE'] = '1'
    $start.Environment['TEMP'] = $start.Environment['TMP'] = $start.Environment['TMPDIR'] = $output
    $listener = [Diagnostics.Process]::Start($start)
    $errors = $listener.StandardError.ReadToEndAsync()
    $ready = $listener.StandardOutput.ReadLineAsync()
    # Prime the CIM provider while the observer imports the collector API.
    $null = Get-CimInstance Win32_Process -Filter "ProcessId=$PID" -Property ProcessId -OperationTimeoutSec 4
    if (!$ready.Wait(15000) -or $ready.Result -cne 'READY') { throw 'Startup observer did not arm.' }
    $environment = $plan.environment
    $environment.TEMP = $environment.TMP = $environment.TMPDIR = $output
    Invoke-TestProcess $exe $output source $request.arguments -TimeoutMilliseconds (($CaptureSeconds+50)*1000) -Environment $environment -DeferFailureCleanup -WhileRunning {
        param($sourceProcess)
        Bind-StartupCarrier $sourceProcess
    } | Out-Host
    if (!$live.child -or !$live.child.WaitForExit(8000) -or $live.child.ExitCode) { throw 'Carrier did not leave normally.' }
    $report = Get-Content -Raw -LiteralPath (Join-Path $capture 'capture.json') | ConvertFrom-Json
    $started = @(Get-Content -LiteralPath (Join-Path $output 'source.stdout.log') | ConvertFrom-Json)
    if (!$report.verified -or $started[0].event -ne 'started' -or $started[-1].event -ne 'finished' -or
        $started[-1].quit -or $started[0].pid -ne $report.source.pid -or $started[0].hwnd -ne $report.source.hwnd -or
        $started[0].qpc_frequency -ne $report.frequency -or $report.output.pid -ne $live.child.Id) {
        throw 'Unexpected source or collector receipt.'
    }
    $s = $report.session
    $srcLog = Get-Content -Raw -LiteralPath (Join-Path $output 'ReShade.log')
    $outLog = Get-Content -Raw -LiteralPath (Join-Path $carrier 'ReShade.log')
    . (Join-Path $repo 'tools/reshade-package/official.ps1')
    Assert-OfficialReShadeLoad $plan.hosts.x86 $srcLog (Join-Path $output 'dxgi.dll') $exe
    Assert-OfficialReShadeLoad $plan.hosts.x64 $outLog (Join-Path $carrier 'dxgi.dll') $backend
    $bound = "NR-BRIDGE source_pid=$($s.source_pid) source_hwnd=$($s.source_window) api=dx11 carrier_pid=$($s.processor_pid) generation=$($s.generation) "
    if (!$srcLog.Contains($bound) -or [regex]::Matches($srcLog,'NR-BRIDGE source_pid=').Count -ne 1 -or
        !$outLog.Contains('Registered add-on "NR Nexus"')) { throw 'Unexpected output binding.' }
    $collector = Get-Content -Raw -LiteralPath (Join-Path $capture 'collector.json') | ConvertFrom-Json
    $closed = Get-Content -Raw -LiteralPath (Join-Path $capture 'collector-closed.json') | ConvertFrom-Json
    if ($collector.child -ne $closed.child -or $collector.session_id -ne $closed.session_id -or
        $collector.pid -ne $s.processor_pid -or $collector.source.pid -ne $s.source_pid -or
        $collector.source.created -ne $report.source.created -or $collector.sha256 -ne $report.monitor_sha256) {
        throw 'Unverified dual-PID collection.'
    }
    $report.measurement | ConvertTo-Json -Depth 6 | Write-Host
    $outcome = 'Passed'
} finally {
    if ($listener) {
        $listener.StandardInput.Close()
        if (!$listener.WaitForExit(12000)) { throw "Observer still owns the trace. Retaining $output" }
        $errors.Result | Set-Content -LiteralPath (Join-Path $output 'observer.log')
        $listener.Dispose()
    }
    if ($live.child) { $live.child.Dispose() }
    if (!(Test-TestOutputOwnerActive 0 $global:NexusTestOutputs[$output] $output)) {
        Register-TestFixtureExecutable $output $backend
        if (Test-TestOutputOwnerActive 0 $global:NexusTestOutputs[$output] $output) { Start-Sleep -Seconds 4 }
    }
    Complete-TestOutput $output -Outcome $outcome
    $state = $global:NexusTestOutputs[$output]
    Write-Host "Carrier startup capture $($state.status) at $output"
    if ($state.status -ne $outcome -or $state.cleanupErrors.Count -or (!$state.keepRawArtifacts -and $state.disposables.Count)) {
        throw 'Startup fixture still active or cleanup incomplete. See artifact-lifecycle.json.'
    }
}
