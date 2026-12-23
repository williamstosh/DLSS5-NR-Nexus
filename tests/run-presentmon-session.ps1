# CPU-only process, pipe and module lifecycle; no ETW permission or GPU required.
param([string]$OutputDirectory,[string]$RealCollector)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'test-support.ps1')
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$tmp = Join-Path $root 'tmp'
if (!$OutputDirectory) { $OutputDirectory = Join-Path $tmp ('tests/presentmon-session-' + [guid]::NewGuid().ToString('N')) }
$out = [IO.Path]::GetFullPath($OutputDirectory)
if (!$out.StartsWith($tmp + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
    throw 'PresentMon fixture output must be inside project tmp.'
}
Assert-TestArtifactPath $out
$oldTemp = @($env:TEMP, $env:TMP, $env:TMPDIR)
Push-Location -LiteralPath $root
try {
    $env:TEMP = $env:TMP = $env:TMPDIR = $out
    $out = Initialize-TestOutput $out
    Push-Location -LiteralPath $out
    try {
        Initialize-TestBuild
        $exe = Join-Path $out 'session.exe'
        $obj = Join-Path $out 'session.obj'
        Register-TestDisposable $out $obj
        Register-TestDisposable $out $exe
        Register-TestFixtureExecutable $out $exe
        if ((Get-Location).Path -ne $out -or $env:TEMP -ne $out -or $env:TMP -ne $out -or $env:TMPDIR -ne $out) {
            throw 'CPU test process paths do not match the owned output.'
        }
        & cl.exe /nologo /std:c++20 /EHsc /W4 /WX /O2 /MT "/Fo$obj" "/Fe$exe" (Join-Path $PSScriptRoot 'presentmon_session.cpp') /link /INCREMENTAL:NO
        if ($LASTEXITCODE) { throw "Compile failed: $LASTEXITCODE" }
        $peer = Join-Path $out 'NR-Nexus/monitor/nexus-presentmon.exe'
        [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($peer)) | Out-Null
        Register-TestDisposable $out $peer
        if ($RealCollector) {
            $collector = (Resolve-Path -LiteralPath $RealCollector).Path
            Add-TestReadOnlyInputLink -Directory $out -Source $collector -Destination $peer | Out-Null
            & (Join-Path $root 'tools/presentmon/test-lifetime.ps1') -Executable $peer -ClientHost $exe
        } else {
            New-Item -ItemType HardLink -Path $peer -Target $exe | Out-Null
            & $exe
            if ($LASTEXITCODE) { throw "Session assertions failed: $LASTEXITCODE" }
        }
        Complete-TestOutput $out -Outcome Passed
    } catch {
        Complete-TestOutput $out -Outcome Failed
        throw
    } finally {
        Pop-Location
    }
} finally {
    Pop-Location
    $env:TEMP, $env:TMP, $env:TMPDIR = $oldTemp
}
