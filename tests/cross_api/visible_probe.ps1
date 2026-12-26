#Requires -Version 7.0
<#
.SYNOPSIS
Check the fixture's spatial markers and 24-bit frame code on the composed desktop.
.DESCRIPTION
Build once before launching the pipeline. Capture requires a visible DEV bridge
session in the foreground. The SDR8 default avoids the upper-right driver HUD.
It checks TL/BL/BR, the frame code and a lower-centre moving RGB strip against
the source pattern for the decoded frame. Use -BuildOnly -FourCorners for the
original layout with TL/TR/BL/BR and the frame code. Corner masks use bits
1/2/4/8 in that order. A failing sample fails the run even if later diagnostic
observations match. No sampled pixels are saved.
If a marker is obscured the probe can briefly raise the verified source, then
rechecks its carrier and restores the fixture before reporting any samples.
Analyze after the source process closes its CSV.
The measured interval starts at the source Present call and ends at a desktop
update. It does not measure input latency or physical panel scanout.
.EXAMPLE
$exe = ./tests/cross_api/visible_probe.ps1 -BuildOnly
$sample = ./tests/cross_api/visible_probe.ps1 -Probe $exe -RunDirectory $run -SourcePid $source.Id -SourceCreated $source.StartTime.ToFileTimeUtc()
.EXAMPLE
./tests/cross_api/visible_probe.ps1 -RunDirectory $run -Analyze $sample
#>
[CmdletBinding(DefaultParameterSetName = 'Capture')]
param(
    [Parameter(Mandatory, ParameterSetName = 'Build')][switch]$BuildOnly,
    [Parameter(ParameterSetName = 'Build')][switch]$FourCorners,
    [Parameter(Mandatory, ParameterSetName = 'Capture')][string]$Probe,
    [Parameter(Mandatory, ParameterSetName = 'Capture')]
    [Parameter(Mandatory, ParameterSetName = 'Analyze')][string]$RunDirectory,
    [Parameter(Mandatory, ParameterSetName = 'Analyze')][psobject]$Analyze,
    [Parameter(Mandatory, ParameterSetName = 'Capture')][int]$SourcePid,
    [Parameter(Mandatory, ParameterSetName = 'Capture')][long]$SourceCreated,
    [ValidateRange(2,240)][int]$Samples = 8,
    [ValidateRange(100,10000)][int]$TimeoutMs = 2500,
    [ValidateRange(0,30000)][int]$ReadyMs = 10000
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
. (Join-Path $root 'tools/project-paths.ps1')
$probeRoot = Resolve-NexusProjectPath -Root $root -Path 'tmp/cross-api/display'
$cpp = Join-Path $PSScriptRoot 'visible_probe.cpp'
if ($BuildOnly) {
    . (Join-Path $PSScriptRoot '../test-support.ps1')
    $work = Initialize-TestOutput (Join-Path $probeRoot ([guid]::NewGuid().ToString('N')))
    $saved = @{}
    foreach ($name in 'TEMP','TMP','TMPDIR','PATH','INCLUDE','LIB','LIBPATH','WindowsSdkDir','WindowsSDKVersion','VCToolsInstallDir') {
        $saved[$name] = [Environment]::GetEnvironmentVariable($name)
    }
    $outcome = 'Failed'
    try {
        $env:TEMP = $env:TMP = $env:TMPDIR = $work
        $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
        $vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if (!$vs -or $LASTEXITCODE) { throw 'Missing x64 C++ toolchain.' }
        Initialize-TestBuild (Join-Path $vs 'VC/Auxiliary/Build/vcvars64.bat')
        $obj = Join-Path $work 'visible_probe.obj'
        $exe = Join-Path $work 'visible_probe.exe'
        Register-TestCompilerOutput $work $obj $exe
        & cl.exe /nologo /std:c++20 /EHsc /W4 /WX /utf-8 /O2 /MT $cpp "/Fo$obj" "/Fe$exe" /link /INCREMENTAL:NO user32.lib dxgi.lib d3d11.lib dwmapi.lib | Out-Host
        if ($LASTEXITCODE) { throw 'Visible probe compilation failed.' }
        Invoke-TestProcess $exe $work 'cpu' @('--cpu-check') -TimeoutMilliseconds 10000 | Out-Host
        [ordered]@{ schema=2; scope=$(if ($FourCorners) {'four_corners'} else {'lower_pattern'})
            executable=(Get-FileHash $exe).Hash; source=(Get-FileHash $cpp).Hash
            pattern=(Get-FileHash (Join-Path $PSScriptRoot 'source_frame.hpp')).Hash } |
            ConvertTo-Json | Set-Content -LiteralPath (Join-Path $work 'probe.json') -Encoding utf8
        $outcome = 'Passed'
        $exe
    } finally {
        foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
        Complete-TestOutput $work -Outcome $outcome
    }
    return
}

$pipeline = Resolve-NexusProjectPath -Root $root -Path 'tmp/cross-api/pipeline'
$run = Resolve-NexusProjectPath -Root $pipeline -Path ([IO.Path]::GetFullPath($RunDirectory, $root))
$leaf = [IO.Path]::GetRelativePath($pipeline, $run)
if ($leaf -notmatch '^[a-z0-9_-][a-z0-9_.-]{0,127}$' -or $leaf.EndsWith('.')) { throw 'Expected a direct pipeline run.' }
$log = Resolve-NexusProjectPath $run 'NR-Nexus-Carrier/NR-Nexus-Bridge.jsonl'
if ($PSCmdlet.ParameterSetName -eq 'Analyze') {
    # The source CSV is buffered. Join after process exit by the decoded source
    # index and Present call interval, since bridge ordinals reset on resize.
    $started = Get-Content -LiteralPath (Resolve-NexusProjectPath $run 'source.stdout.log') -First 1 | ConvertFrom-Json
    if ($Analyze.schema -ne 1 -or $Analyze.evidence -ne 'desktop_duplication' -or $Analyze.orientation -ne 'upright' -or
        $Analyze.distinct -lt 2 -or $Analyze.samples.Count -ne $Analyze.distinct -or $Analyze.display_epoch -le 0 -or
        $started.pid -ne $Analyze.source_pid -or $started.hwnd -ne $Analyze.source_window -or $started.hidden -ne 0 -or
        $started.qpc_frequency -ne $Analyze.frequency -or $Analyze.frequency -le 0) { throw 'Invalid visible receipt.' }
    if ($Analyze.scope -notin 'lower_pattern','four_corners' -or
        $Analyze.corner_mask -ne $(if ($Analyze.scope -eq 'lower_pattern') {13} else {15})) {
        throw 'Invalid visible marker scope.'
    }
    $sourceTimes = @{}
    $last = -1L
    foreach ($sample in $Analyze.samples) {
        if ($sample.texture -ne $(if ($Analyze.scope -eq 'lower_pattern') {'matched'} else {'not_sampled'})) {
            throw 'Unexpected texture evidence.'
        }
        if ($sample.frame -lt 0 -or $sample.frame -gt 0xffffff -or $sourceTimes.ContainsKey([long]$sample.frame) -or
            $sample.desktop_qpc -le $last -or $sample.desktop_qpc -gt $sample.acquired_qpc) { throw 'Invalid desktop sample.' }
        $sourceTimes[[long]$sample.frame] = $null
        $last = [long]$sample.desktop_qpc
    }
    Import-Csv -LiteralPath (Resolve-NexusProjectPath $run 'source.csv') | ForEach-Object {
        $index = [long]$_.frame
        if ($sourceTimes.ContainsKey($index)) {
            if ($null -ne $sourceTimes[$index] -or [long]$_.present_qpc -gt [long]$_.return_qpc -or
                [int]$_.width -ne $Analyze.width -or [int]$_.height -ne $Analyze.height -or [int]$_.status -lt 0) {
                throw 'Ambiguous or invalid source Present.'
            }
            $sourceTimes[$index] = $_
        }
    }
    if ($sourceTimes.ContainsValue($null)) { throw 'Source CSV is missing a sampled frame.' }
    $earliest = [long]$sourceTimes[[long]$Analyze.samples[0].frame].present_qpc
    $latest = [long]$sourceTimes[[long]$Analyze.samples[-1].frame].return_qpc
    $header = $null
    $frames = @(foreach ($line in [IO.File]::ReadLines($log)) {
        if (!$line.Contains('"session_qpc":' + $Analyze.session_qpc + ',')) { continue }
        if ($line.Contains('"type":"session"')) {
            if ($header) { throw 'Duplicate bridge session.' }
            $header = $line | ConvertFrom-Json
            continue
        }
        if ($line -notmatch '"source_qpc":(\d+),' -or [long]$Matches[1] -lt $earliest -or [long]$Matches[1] -gt $latest) {
            continue
        }
        $row = $line | ConvertFrom-Json
        if ($row.type -eq 'frame' -and $row.source_pid -eq $Analyze.source_pid -and $row.processor_pid -eq $Analyze.processor_pid -and
            $row.generation -eq $Analyze.generation -and $row.display_epoch -eq $Analyze.display_epoch -and
            $row.visible -and !$row.redraw -and !$row.editing -and $row.present_result -eq 0 -and
            $row.source_qpc -le $row.source_submitted_qpc -and $row.source_submitted_qpc -le $row.acquired_qpc -and
            $row.acquired_qpc -le $row.submitted_qpc -and $row.submitted_qpc -le $row.presented_qpc) { $row }
    })
    foreach ($field in 'source_pid','processor_pid','source_window','output_window','session_qpc','generation','frequency','width','height') {
        if (!$header -or $header.$field -ne $Analyze.$field) { throw "Mismatched bridge session field $field." }
    }
    $bound = 0
    $joined = @(foreach ($sample in $Analyze.samples) {
        $sourceFrame = $sourceTimes[[long]$sample.frame]
        $events = @($frames | Where-Object {
            $_.source_qpc -ge [long]$sourceFrame.present_qpc -and $_.source_qpc -le [long]$sourceFrame.return_qpc
        })
        $state = 'no_unique_visible_present'
        $sequence = $null
        $submitToDesktop = $null
        $presentReturned = $null
        if ($events.Count -eq 1) {
            $sequence = $events[0].sequence
            $state = 'desktop_before_submission'
            if ($events[0].submitted_qpc -le $sample.desktop_qpc) {
                $state = 'matched'
                ++$bound
                $submitToDesktop = ($sample.desktop_qpc - $events[0].submitted_qpc) * 1000.0 / $Analyze.frequency
                $presentReturned = $events[0].presented_qpc -le $sample.desktop_qpc
            }
        }
        [pscustomobject]@{ frame=$sample.frame; sequence=$sequence; state=$state; desktop_qpc=$sample.desktop_qpc
            source_present_to_desktop_ms=($sample.desktop_qpc - [long]$sourceFrame.present_qpc) * 1000.0 / $Analyze.frequency
            submit_to_desktop_ms=$submitToDesktop; present_returned_by_desktop=$presentReturned }
    })
    $times = @($joined | Where-Object state -eq 'matched' | Sort-Object source_present_to_desktop_ms |
        ForEach-Object source_present_to_desktop_ms)
    [pscustomobject]@{ source_pid=$Analyze.source_pid; processor_pid=$Analyze.processor_pid; generation=$Analyze.generation
        scope=$Analyze.scope; corner_mask=$Analyze.corner_mask
        session_qpc=$Analyze.session_qpc; display_epoch=$Analyze.display_epoch; matched=$bound; count=$joined.Count
        source_present_to_desktop_p50_ms=$(if ($bound) { $times[[Math]::Ceiling(.5 * $bound) - 1] })
        source_present_to_desktop_p95_ms=$(if ($bound) { $times[[Math]::Ceiling(.95 * $bound) - 1] })
        samples=$joined }
    return
}

$probePath = Resolve-NexusProjectPath -Root $probeRoot -Path ([IO.Path]::GetFullPath($Probe, $root))
if ([IO.Path]::GetRelativePath($probeRoot, $probePath) -notmatch '^[0-9a-f]{32}[\\/]visible_probe\.exe$') {
    throw 'Use the executable returned by -BuildOnly.'
}
$receiptPath = Join-Path ([IO.Path]::GetDirectoryName($probePath)) 'probe.json'
$receipt = Get-Content -LiteralPath (Resolve-NexusProjectPath $probeRoot $receiptPath) -Raw | ConvertFrom-Json
if ($receipt.schema -ne 2 -or $receipt.scope -notin 'lower_pattern','four_corners' -or
    $receipt.executable -ne (Get-FileHash -LiteralPath $probePath).Hash -or
    $receipt.source -ne (Get-FileHash -LiteralPath $cpp).Hash -or
    $receipt.pattern -ne (Get-FileHash -LiteralPath (Join-Path $PSScriptRoot 'source_frame.hpp')).Hash) {
    throw 'Rebuild the changed visible probe or pattern.'
}
$source = Get-Process -Id $SourcePid
if ($source.StartTime.ToFileTimeUtc() -ne $SourceCreated -or
    $source.Path -ne (Resolve-NexusProjectPath $run 'source_app.exe')) { throw 'Unexpected fixture process.' }
$foreground = Get-Content -LiteralPath (Resolve-NexusProjectPath $run 'foreground.json') -Raw | ConvertFrom-Json
if ($foreground.pid -ne $SourcePid -or $foreground.created -ne $SourceCreated -or !$foreground.hwnd) {
    throw 'Unexpected fixture foreground identity.'
}
$inputs = Get-Content -LiteralPath (Resolve-NexusProjectPath $run 'inputs.json') -Raw | ConvertFrom-Json
foreach ($file in 'source_app.exe','NR-Nexus-Carrier/nexus-carrier.exe') {
    $entry = @($inputs | Where-Object path -eq $file)
    if ($entry.Count -ne 1 -or $entry[0].sha256 -ne (Get-FileHash -LiteralPath (Resolve-NexusProjectPath $run $file)).Hash) {
        throw 'Fixture image does not match this run.'
    }
}
function Get-VisibleFixtureSession {
    if (!(Test-Path -LiteralPath $log -PathType Leaf)) { return }
    $session = $null
    $last = $null
    $stream = [IO.File]::Open($log, 'Open', 'Read', 'ReadWrite')
    $reader = [IO.StreamReader]::new($stream)
    try {
        while ($null -ne ($line = $reader.ReadLine())) {
            if (!$line.EndsWith('}') -or !$line.Contains('"source_pid":' + $SourcePid + ',')) { continue }
            if ($line.Contains('"type":"session"')) {
                $candidate = $line | ConvertFrom-Json
                if (!$session -or $candidate.session_qpc -gt $session.session_qpc) {
                    $session = $candidate
                    $last = $null
                }
            } elseif ($session -and $line.Contains('"type":"frame"') -and
                      $line.Contains('"session_qpc":' + $session.session_qpc + ',')) {
                $last = $line
            }
        }
    } finally {
        $reader.Dispose()
    }
    if (!$last) { return }
    $frame = $last | ConvertFrom-Json
    if ($session.schema -ne 1 -or $frame.schema -ne 1 -or $session.source_pid -ne $SourcePid -or
        $frame.source_pid -ne $SourcePid -or $frame.processor_pid -ne $session.processor_pid -or
        $frame.generation -ne $session.generation -or $frame.session_qpc -ne $session.session_qpc -or
        $frame.display_epoch -le 0 -or $frame.present_result -ne 0 -or !$frame.visible -or $frame.editing -or $frame.redraw) { return }
    $session | Add-Member -NotePropertyName epoch -NotePropertyValue $frame.display_epoch -PassThru
}

$waiting = [Diagnostics.Stopwatch]::StartNew()
do {
    if ($source.HasExited) { throw 'Fixture exited before visible sampling.' }
    $session = Get-VisibleFixtureSession
    # Both ReShade runtimes can paint a five-second startup banner over the
    # upper reference mark. Keep the same pixel checks once the output settles.
    if ($session -and $session.frequency -eq [Diagnostics.Stopwatch]::Frequency) {
        $settleMs = 5500 - ([Diagnostics.Stopwatch]::GetTimestamp() - $session.session_qpc) * 1000.0 / $session.frequency
        if ($settleMs -le 0) { break }
        if ($settleMs + $waiting.ElapsedMilliseconds -le $ReadyMs) {
            [void]$source.WaitForExit([int][Math]::Ceiling($settleMs))
            continue
        }
    }
    if ($waiting.ElapsedMilliseconds -ge $ReadyMs) { throw 'No visible, non-editing fixture session.' }
    Start-Sleep -Milliseconds 50
} while ($true)
if ($session.source_window -ne $foreground.hwnd) { throw 'Unexpected source window.' }
if ($receipt.scope -eq 'lower_pattern' -and ($session.color -ne 0 -or $session.format -notin 28,29,87,91)) {
    throw 'The moving RGB reference requires the original SDR8 source.'
}
$helper = Get-Process -Id $session.processor_pid
if ($helper.Path -ne (Resolve-NexusProjectPath $run 'NR-Nexus-Carrier/nexus-carrier.exe') -or
    $helper.StartTime.ToFileTimeUtc() -lt $SourceCreated) { throw 'Unexpected carrier process.' }
$start = [Diagnostics.ProcessStartInfo]::new($probePath)
$start.UseShellExecute = $false
$start.CreateNoWindow = $true
$start.RedirectStandardOutput = $start.RedirectStandardError = $true
$start.WorkingDirectory = [IO.Path]::GetDirectoryName($probePath)
foreach ($value in $leaf,$SourcePid,$SourceCreated,$session.source_window,$helper.Id,$helper.StartTime.ToFileTimeUtc(),
                    $session.output_window,$session.width,$session.height,$Samples,$TimeoutMs,$receipt.scope) {
    $start.ArgumentList.Add([string]$value)
}
$child = [Diagnostics.Process]::Start($start)
$complete = $false
try {
    $stdout = $child.StandardOutput.ReadToEndAsync()
    $stderr = $child.StandardError.ReadToEndAsync()
    if (!$child.WaitForExit($TimeoutMs + 5000)) {
        throw 'Visible probe timed out.'
    }
    if ($child.ExitCode -ne 0) {
        $message = $stderr.GetAwaiter().GetResult().Trim()
        $markers = @($message -split '\r?\n' | Where-Object { $_ -cmatch '^marker [a-z0-9_= ]+$' })
        if ($markers.Count) {
            $markers | Set-Content -LiteralPath (Join-Path $run 'visible-diagnostics.log') -Encoding utf8NoBOM
        }
        throw $message
    }
    $result = $stdout.GetAwaiter().GetResult() | ConvertFrom-Json
    $complete = $true
} finally {
    try {
        if (!$child.HasExited) {
            $child.Kill()
            $child.WaitForExit()
        }
        # The normal path releases its own lease before writing to stdout.
        # Recover after cancellation/timeout using the original process and
        # window identities. A mismatching or absent lease cannot be removed.
        if (!$complete -and !$source.HasExited) {
            $start.ArgumentList.Add('--recover')
            $start.ArgumentList.Add([string]$child.Id)
            $recovery = [Diagnostics.Process]::Start($start)
            try {
                if (!$recovery.WaitForExit(3000)) {
                    $recovery.Kill()
                    $recovery.WaitForExit()
                    throw 'Fixture z-order recovery timed out.'
                }
                if ($recovery.ExitCode -and !$source.HasExited) {
                    throw "Fixture z-order recovery failed. $($recovery.StandardError.ReadToEnd().Trim())"
                }
            } finally {
                $recovery.Dispose()
            }
        }
    } finally {
        $child.Dispose()
    }
}
$after = Get-VisibleFixtureSession
if (!$after -or $after.session_qpc -ne $session.session_qpc -or $after.epoch -ne $session.epoch -or
    $source.HasExited -or $helper.HasExited -or $result.source_pid -ne $SourcePid -or $result.processor_pid -ne $helper.Id -or
    $result.source_window -ne $session.source_window -or $result.output_window -ne $session.output_window -or
    $result.distinct -ne $Samples -or $result.scope -ne $receipt.scope -or
    $result.frequency -ne $session.frequency) { throw 'Visible session changed during sampling.' }
$result | Add-Member -NotePropertyMembers @{generation=$session.generation; session_qpc=$session.session_qpc; display_epoch=$session.epoch} -PassThru
