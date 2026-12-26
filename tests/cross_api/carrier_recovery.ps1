# Isolated DEV-only x86 source + x64 Carrier recovery test. No game or installer.
# ./tests/cross_api/carrier_recovery.ps1 -CpuOnly
# ./tests/cross_api/carrier_recovery.ps1 -Mode Abort -Fixture <source_build.ps1 x86 exe> -ReShadeBridgeDirectory <official>
# -StageOnly verifies the same inputs without starting either process.
[CmdletBinding(DefaultParameterSetName='Run')]
param(
    [Parameter(Mandatory,ParameterSetName='Cpu')][switch]$CpuOnly,
    [Parameter(Mandatory,ParameterSetName='Run')][ValidateSet('Close','Abort')][string]$Mode,
    [Parameter(Mandatory,ParameterSetName='Run')][string]$Fixture,
    [Parameter(Mandatory,ParameterSetName='Run')][string]$ReShadeBridgeDirectory,
    [Parameter(ParameterSetName='Run')][ValidateSet('dx11','dx12')][string]$Api = 'dx11',
    [Parameter(ParameterSetName='Run')][switch]$StageOnly
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot '../test-support.ps1')
. (Join-Path $PSScriptRoot 'carrier_recovery_checks.ps1')
$repo = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))

function Build-RecoveryProbe($Directory, $Probe) {
    $saved = @{}
    foreach ($name in 'PATH','INCLUDE','LIB','LIBPATH','WindowsSdkDir','WindowsSDKVersion','VCToolsInstallDir','TEMP','TMP','TMPDIR') {
        $saved[$name] = [Environment]::GetEnvironmentVariable($name)
    }
    try {
        $env:TEMP = $env:TMP = $env:TMPDIR = $Directory
        Initialize-TestBuild
        $sdk = Join-Path $repo '.local/renodx/external/reshade/include'
        $obj = Join-Path $Directory 'probe.obj'
        $lib = Join-Path $Directory 'probe.lib'
        Register-TestCompilerOutput $Directory $obj $lib
        Register-TestDisposable $Directory $Probe fixture
        $flags = @('/nologo','/std:c++20','/EHsc','/W4','/WX','/utf-8','/O2','/MT','/LD','/DNOMINMAX',
            '/DWIN32_LEAN_AND_MEAN','/DNR_NEXUS_DEV_CONTROL','/DNR_NEXUS_TEST_CARRIER_RECOVERY','/external:W0',"/external:I$sdk")
        & cl.exe @flags (Join-Path $PSScriptRoot 'carrier_recovery.cpp') "/Fo$obj" /link /INCREMENTAL:NO "/OUT:$Probe" "/IMPLIB:$lib"
        if ($LASTEXITCODE -or !(Test-Path -LiteralPath $Probe -PathType Leaf)) { throw 'Recovery probe build failed.' }
    } finally {
        foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
    }
}

function New-RecoveryPlan($PlanPath) {
    $source = [IO.Path]::GetFullPath($Fixture,$repo)
    Assert-TestArtifactPath $source
    if ([IO.Path]::GetRelativePath($repo,$source) -notmatch '^tmp\\cross-api\\fixture\\[^\\]+\\source_app\.exe$') {
        throw 'Use an isolated source_build.ps1 fixture.'
    }
    $marker = Get-Content -Raw -LiteralPath (Join-Path (Split-Path $source) 'artifact-lifecycle.json') | ConvertFrom-Json
    if ($marker.status -ne 'Passed' -or $marker.entry -ine (Join-Path $PSScriptRoot 'source_build.ps1')) {
        throw 'Unverified source fixture.'
    }
    # The normal StageOnly lifecycle has released its links by the time it
    # returns. Re-link its exact inputs in this run and check the staged hashes.
    $parameters = @{ Fixture=$source; ReShadeBridgeDirectory=$ReShadeBridgeDirectory; OutputDirectory=$PlanPath
        Api=$Api; Architecture='x86'; Seconds=30; DevControl=$true; StageOnly=$true }
    . (Join-Path $PSScriptRoot 'pipeline.ps1') @parameters | Out-Host
    if (!$official -or $outcome -ne 'Passed') { throw 'This test requires the verified official Add-on hosts.' }
    [pscustomobject]@{ paths=$paths; environment=$environment; request=$request; hosts=$hosts }
}

function Wait-RecoverySession($Source, $Generation) {
    $timer = [Diagnostics.Stopwatch]::StartNew()
    while (!$Source.HasExited -and $timer.Elapsed.TotalSeconds -lt 14) {
        if (Test-Path -LiteralPath $log -PathType Leaf) {
            $file = [IO.File]::Open($log,'Open','Read','ReadWrite')
            $reader = [IO.StreamReader]::new($file)
            try {
                $session = $null
                $visible = 0
                while ($null -ne ($line = $reader.ReadLine())) {
                    if (!$line.EndsWith('}') -or !$line.Contains('"generation":' + $Generation + ',')) { continue }
                    $row = $line | ConvertFrom-Json
                    if ($row.source_pid -ne $Source.Id -or $row.schema -ne 1) { throw 'Unrelated diagnostic row.' }
                    if ($row.type -eq 'session') {
                        if ($session) { throw 'Duplicate session.' }
                        $session = $row
                    } elseif ($session -and $row.processor_pid -eq $session.processor_pid -and
                            $row.session_qpc -eq $session.session_qpc -and (Test-RecoveryFrame $row)) {
                        if (++$visible -ge 8) { return $session }
                    }
                }
            } finally { $reader.Dispose() }
        }
        [void]$Source.WaitForExit(100)
    }
    throw "No visible base frames from generation $Generation."
}

function Open-RecoveryChild($Source, $Session) {
    $child = [Diagnostics.Process]::GetProcessById($Session.processor_pid)
    try {
        $null = $child.Handle
        $parentId = (Get-CimInstance -ClassName Win32_Process -Filter "ProcessId=$($child.Id)" -Property ParentProcessId).ParentProcessId
        if ($parentId -ne $Source.Id -or $Source.Path -ine $executable -or $child.Path -ine $backend -or
            $child.StartTime -le $Source.StartTime -or $child.HasExited -or $Source.HasExited -or
            $Session.source_pid -ne $Source.Id -or $Session.frequency -ne [Diagnostics.Stopwatch]::Frequency) {
            throw 'Fixture process ownership mismatch.'
        }
        return $child
    } catch { $child.Dispose(); throw }
}

function Invoke-RecoveryObservation($Source) {
    # A non-exclusive test process launched hidden has no foreground grant.
    # Use the same source-only identity and focus gate as pipeline.ps1.
    $run.sourcePid = $Source.Id
    $run.sourceCreated = $Source.StartTime.ToFileTimeUtc()
    $receipt = Join-Path $output 'foreground.json'
    & $python -B (Join-Path $PSScriptRoot 'foreground.py') $executable $run.sourcePid $run.sourceCreated > $receipt
    if ($LASTEXITCODE) { throw 'Could not verify the recovery fixture foreground.' }
    $run.foreground = Get-Content -Raw -LiteralPath $receipt | ConvertFrom-Json
    $session = Wait-RecoverySession $Source 1
    Assert-RecoveryForeground $run $session
    $first = Open-RecoveryChild $Source $session
    $arm = $ack = $null
    try {
        $run.hwnd = $session.source_window
        $run.firstPid = $first.Id
        $run.firstCreated = $first.StartTime.ToFileTimeUtc()
        $key = Get-RecoveryEventKey $id $run.mode $session $run.sourceCreated $run.firstCreated
        $new = $false
        $ack = [Threading.EventWaitHandle]::new($false,'AutoReset',"$key.ack",[ref]$new)
        if (!$new) { throw 'Recovery acknowledgement already exists.' }
        $arm = [Threading.EventWaitHandle]::new($false,'AutoReset',"$key.arm",[ref]$new)
        if (!$new -or $first.HasExited -or $Source.HasExited) { throw 'Cannot arm recovery.' }
        $run.armQpc = [Diagnostics.Stopwatch]::GetTimestamp()
        $run.ack = $arm.Set() -and $ack.WaitOne(3000)
        if (!$run.ack -or !$first.WaitForExit(8000)) { throw 'No confirmed carrier self-exit.' }
        $run.firstExit = $first.ExitCode
    } finally {
        foreach ($handle in $arm,$ack,$first) { if ($handle) { $handle.Dispose() } }
    }
    $next = Wait-RecoverySession $Source 2
    $live.child = Open-RecoveryChild $Source $next
    $run.secondPid = $live.child.Id
    $run.secondCreated = $live.child.StartTime.ToFileTimeUtc()
}

$id = [guid]::NewGuid().ToString('N')
$scope = if ($CpuOnly) { "carrier-recovery/$id" } else { "pipeline/carrier-recovery-$id" }
$output = Initialize-TestOutput (Join-Path $repo "tmp/cross-api/$scope")
$carrier = Join-Path $output 'NR-Nexus-Carrier'
$backend = Join-Path $carrier 'nexus-carrier.exe'
$probe = Join-Path $carrier 'nexus-recovery.addon64'
$executable = Join-Path $output 'source_app.exe'
$log = Join-Path $carrier 'NR-Nexus-Bridge.jsonl'
$live = @{child=$null}
$run = [ordered]@{ mode=$Mode; api=$Api; frequency=[Diagnostics.Stopwatch]::Frequency }
$outcome = 'Failed'
try {
    [void][IO.Directory]::CreateDirectory($carrier)
    Build-RecoveryProbe $output $probe
    $run.probeSha256 = (Get-FileHash -LiteralPath $probe).Hash
    if ($CpuOnly) {
        & (Join-Path $PSScriptRoot 'carrier_recovery_tests.ps1')
        $outcome = 'Passed'
        return
    }
    $run.mode = if ($Mode -eq 'Abort') { 'Abort' } else { 'Close' }
    $planPath = Join-Path $output 'plan'
    $plan = New-RecoveryPlan $planPath
    $manifest = Get-Content -Raw -LiteralPath (Join-Path $planPath 'inputs.json') | ConvertFrom-Json
    foreach ($item in $manifest) {
        $dest = Join-Path $output $item.path
        Add-TestReadOnlyInputLink $output $plan.paths[$item.path] $dest -SharedFixtureRoot $env:NR_NEXUS_NGX_RUNTIME_DIR
        if ((Get-FileHash -LiteralPath $dest).Hash -cne $item.sha256) { throw "Staged input changed: $($item.path)" }
    }
    @($manifest) + @([ordered]@{ path='NR-Nexus-Carrier/nexus-recovery.addon64'; sha256=$run.probeSha256 }) |
        ConvertTo-Json | Set-Content -LiteralPath (Join-Path $output 'inputs.json')
    foreach ($relative in 'ReShade.ini','NR-Nexus-Carrier/ReShade.ini') {
        # Both INIs are per-run writable configurations, never hardlinks.
        Copy-Item -LiteralPath (Join-Path $planPath $relative) -Destination (Join-Path $output $relative)
    }
    if ($StageOnly) { $outcome = 'Passed'; return }
    . (Join-Path $repo 'tools/game-test/resolve-python.ps1')
    $python = Resolve-NrNexusPython -RepositoryRoot $repo
    $environment = $plan.environment
    $environment.TEMP = $environment.TMP = $environment.TMPDIR = $output
    $environment.NR_NEXUS_FIXTURE_RECOVERY_ID = $id
    $environment.NR_NEXUS_FIXTURE_RECOVERY_ROOT = $output
    $environment.NR_NEXUS_FIXTURE_RECOVERY_MODE = $run.mode
    Invoke-TestProcess $executable $output source $plan.request.arguments -TimeoutMilliseconds 65000 -Environment $environment -DeferFailureCleanup -WhileRunning {
        param($sourceProcess)
        Invoke-RecoveryObservation $sourceProcess
    } | Out-Host
    if (!$live.child -or !$live.child.WaitForExit(8000)) { throw 'Carrier survived the fixture.' }
    $run.secondExit = $live.child.ExitCode
    $events = @(Get-Content -LiteralPath (Join-Path $output 'source.stdout.log') | ConvertFrom-Json)
    if ($events[0].event -ne 'started' -or $events[0].api -ne $Api -or $events[0].pid -ne $run.sourcePid -or
        $events[0].hwnd -ne $run.hwnd -or $events[-1].event -ne 'finished' -or $events[-1].quit) { throw 'Source did not finish normally.' }
    $sourceLog = Get-Content -Raw -LiteralPath (Join-Path $output 'ReShade.log')
    $carrierLog = Get-Content -Raw -LiteralPath (Join-Path $carrier 'ReShade.log')
    . (Join-Path $repo 'tools/reshade-package/official.ps1')
    Assert-OfficialReShadeLoad $plan.hosts.x86 $sourceLog (Join-Path $output 'dxgi.dll') $executable
    Assert-OfficialReShadeLoad $plan.hosts.x64 $carrierLog (Join-Path $carrier 'dxgi.dll') $backend
    if (!$carrierLog.Contains('Registered add-on "NR Nexus"') -or !$carrierLog.Contains('Registered add-on "Nexus Carrier recovery fixture"')) {
        throw 'Missing second-generation host or probe.'
    }
    $rows = @(Get-Content -LiteralPath $log | ConvertFrom-Json)
    $frames = @(Import-Csv -LiteralPath (Join-Path $output 'source.csv'))
    $result = Assert-CarrierRecovery $run $rows $frames $sourceLog
    $result | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $output 'recovery.json')
    $outcome = 'Passed'
} finally {
    if ($live.child) { $live.child.Dispose() }
    $run | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $output 'observer.json')
    # Never retire a link while the source or a late child still owns it.
    if (!(Test-TestOutputOwnerActive 0 $global:NexusTestOutputs[$output] $output)) {
        Register-TestFixtureExecutable $output $backend
        if (Test-TestOutputOwnerActive 0 $global:NexusTestOutputs[$output] $output) { Start-Sleep -Seconds 4 }
    }
    Complete-TestOutput $output -Outcome $outcome
    $state = $global:NexusTestOutputs[$output]
    Write-Host "Carrier recovery $($state.status) at $output"
    if ($state.status -ne $outcome -or $state.cleanupErrors.Count -or (!$state.keepRawArtifacts -and $state.disposables.Count)) {
        throw 'Recovery fixture still active or cleanup incomplete. See artifact-lifecycle.json.'
    }
}
