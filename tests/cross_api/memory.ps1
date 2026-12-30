[CmdletBinding()]
param([string]$OutputDirectory = (Join-Path $PSScriptRoot "../../tmp/cross-api/memory/$([guid]::NewGuid().ToString('N'))"))

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '../test-support.ps1')
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs -or $LASTEXITCODE) { throw 'Missing x86/x64 C++ toolchain.' }
$saved = @{}
foreach ($name in 'PATH','INCLUDE','LIB','LIBPATH','WindowsSdkDir','WindowsSDKVersion','VCToolsInstallDir','TEMP','TMP','TMPDIR') {
    $saved[$name] = [Environment]::GetEnvironmentVariable($name)
}
$outcome = 'Failed'
$output = Initialize-TestOutput $OutputDirectory
try {
    $log = Join-Path $output 'NR-Nexus-Bridge.jsonl'
    Register-TestDisposable $output $log 'synthetic-telemetry'
    foreach ($target in 'x64','x86','x86-laa') {
        foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
        $env:TEMP = $env:TMP = $env:TMPDIR = $output
        $vcvars = if ($target -eq 'x64') { 'vcvars64.bat' } else { 'vcvarsamd64_x86.bat' }
        Initialize-TestBuild (Join-Path $vs "VC/Auxiliary/Build/$vcvars")
        $laa = if ($target -eq 'x86') { '/LARGEADDRESSAWARE:NO' } else { '/LARGEADDRESSAWARE' }
        $exe = Join-Path $output "$target.exe"
        $obj = Join-Path $output "$target.obj"
        Register-TestCompilerOutput $output $obj $exe
        Register-TestDisposable $output $exe 'fixture'
        Register-TestFixtureExecutable $output $exe
        $control = if ($target -eq 'x64') { '/DNR_NEXUS_DEV_CONTROL' } else { '/UNR_NEXUS_DEV_CONTROL' }
        & cl.exe /nologo /std:c++20 /EHsc /W4 /WX /utf-8 /O2 /MT $control (Join-Path $PSScriptRoot 'memory.cpp') "/Fo$obj" "/Fe$exe" /link /INCREMENTAL:NO dxgi.lib $laa
        if ($LASTEXITCODE) { throw "Compilation failed for $target." }
        & $exe (Join-Path $output 'x64.exe') ([int]($target -ne 'x86')) | Tee-Object -FilePath (Join-Path $output "$target.log")
        if ($LASTEXITCODE) { throw "Memory check failed for $target. See $output" }
    }
    $raw = Get-Content -LiteralPath $log
    if ($raw -match '832163059187498[1-4]') { throw 'A scene handle or key leaked into telemetry.' }
    # The fence observations are numeric QPC ticks, never IPC handles.
    if ($raw -match '(?i)([A-Z]:[\\/]|\\\\|"(?!(source_window|output_window|source_fence_(pending|ready)_qpc)")\w*(window|hwnd|texture|fence|handle|path|pointer|title)\w*"|:\s*"(?!(session|memory|frame)"))') {
        throw 'Unexpected private data in diagnostic output.'
    }
    $rows = @($raw | ConvertFrom-Json -AsHashtable)
    $sessions = @($rows | Where-Object type -eq session)
    if ($sessions.Count -ne 3 -or $sessions[0].source_bits -ne 64 -or $sessions[1].source_bits -ne 32 -or
        $sessions[1].laa -or $sessions[2].source_bits -ne 32 -or !$sessions[2].laa) {
        throw 'Unexpected writer count or source architecture.'
    }
    $results = @()
    foreach ($session in $sessions) {
        $group = @($rows | Where-Object session_qpc -eq $session.session_qpc)
        $records = @($group | Where-Object type -eq frame)
        $samples = @($group | Where-Object type -eq memory)
        $last = $group[-1]
        $total = if ($session.source_bits -eq 64) { 50000 } else { 3 }
        if ($session.source_pid -eq $session.processor_pid -or $session.session_qpc -le 0 -or $last.end_qpc -lt $last.qpc -or
            $session.source_window -ne 1234 -or $session.output_window -ne 5678 -or
            $last.type -ne 'memory' -or !$last.final -or $last.qpc -lt $session.session_qpc -or
            $records.Count -ne $last.records_written -or $records.Count + $last.records_dropped -ne $total -or
            $last.source.valid -ne 7 -or $last.processor.valid -ne 7 -or $last.source_gpu.local_usage -ne 1024 -or
            $null -ne $last.source_gpu.nonlocal_usage -or !($last.processor_gpu.valid -band 1) -or
            $last.attempted -ne 18 -or $last.submitted -ne 16 -or $last.busy -ne 2 -or $last.source_us -ne 34 -or
            $records[0].gpu_copy_us -ne 1.25 -or $records[0].source_submitted_qpc -ne 12 -or
            $records[0].source_fence_pending_qpc -ne 11 -or $records[0].source_fence_ready_qpc -ne 12 -or
            $records[0].pacing_ready_qpc -ne 13 -or $records[0].copy_reusable_qpc -ne 8 -or
            $null -ne $records[1].source_fence_ready_qpc -or $null -ne $records[1].pacing_ready_qpc -or
            $records[0].display_epoch -ne 33 -or $records[0].present_result -ne 0 -or
            $records[1].display_epoch -ne 34 -or $records[1].present_result -ne 0x087A0001 -or
            $records[0].submitted_qpc -ne 14 -or !$records[0].visible -or $records[1].visible -or
            !$records[1].editing -or !$records[1].redraw -or $null -ne $records[1].gpu_copy_us -or
            $null -ne $records[1].input_qpc -or $null -ne $records[2].gpu_copy_us) {
            throw 'Invalid frame, memory, or delivery accounting.'
        }
        $scene, $redraw, $direct = $records[0..2]
        if (!$scene.source_motion_candidate -or !$scene.source_motion_key_known -or $scene.source_motion_format -ne 37 -or
            $scene.source_motion_width -ne 960 -or $scene.source_motion_height -ne 540 -or $scene.source_motion_reference -ne 79 -or
            $scene.source_depth -or $scene.source_depth_camera -or !$scene.source_scene_camera -or
            !$scene.source_jitter_known -or !$scene.source_game_reset -or !$scene.source_other_motion -or !$scene.source_other_depth -or
            !$scene.carrier_motion_loaded -or $scene.carrier_depth_loaded -or $scene.carrier_other_motion_loaded -or
            !$scene.carrier_other_depth_loaded -or $scene.carrier_imported -or !$scene.carrier_decoded -or
            !$scene.carrier_depth -or !$scene.carrier_hudless -or $redraw.source_motion_candidate -ne $false -or
            $null -ne $redraw.source_motion_format -or $null -ne $redraw.source_motion_reference -or
            $redraw.carrier_decoded -ne $false -or $redraw.carrier_depth -ne $false -or $redraw.source_game_reset -ne $false -or
            !$direct.source_decoded -or $direct.source_decoded_reference -ne 2 -or !$direct.source_scene_camera -or
            !$direct.source_motion_coverage -or !$direct.carrier_coverage_loaded -or $scene.carrier_coverage_loaded -or
            !$direct.source_jitter_known -or !$direct.carrier_depth_loaded -or !$direct.carrier_imported -or
            !$scene.source_jitter_declared -or $scene.source_jitter_mixed -or !$direct.source_jitter_mixed -or
            !$scene.carrier_depth_raw_known -or $scene.carrier_depth_raw_reversed -ne $false -or !$scene.carrier_depth_raw_bottom_up -or
            $scene.carrier_depth_flipped -ne $false -or $null -ne $redraw.carrier_depth_flipped -or
            $null -ne $direct.carrier_depth_raw_reversed -or $null -ne $redraw.carrier_depth_raw_bottom_up -or
            $direct.carrier_depth -or $direct.carrier_decoded) {
            throw 'Source facts, plane imports and Carrier delivery must remain independent per frame.'
        }
        if ($total -eq 50000 -and ($samples.Count -lt 3 -or $last.records_dropped -eq 0)) {
            throw 'Periodic sampler or queue overflow was not exercised.'
        }
        $results += [pscustomobject]@{
            bits=$session.source_bits; laa=$session.laa; samples=$samples.Count
            written=$records.Count; dropped=$last.records_dropped
        }
    }
    $results | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $output 'diagnostics.json') -Encoding utf8
    $results
    $outcome = 'Passed'
} finally {
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
    Complete-TestOutput $output -Outcome $outcome
}
