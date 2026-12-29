# CPU-only: consumes the same helper wire records as the production monitor.
param([string]$OutputDirectory)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'test-support.ps1')
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$tmp = Join-Path $root 'tmp'
if (!$OutputDirectory) { $OutputDirectory = Join-Path $tmp ('tests/presentmon-metrics-' + [guid]::NewGuid().ToString('N')) }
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
        $exe = Join-Path $out 'metrics.exe'
        $obj = Join-Path $out 'metrics.obj'
        Register-TestDisposable $out $obj
        Register-TestDisposable $out $exe
        Register-TestFixtureExecutable $out $exe
        if ((Get-Location).Path -ne $out -or $env:TEMP -ne $out -or $env:TMP -ne $out -or $env:TMPDIR -ne $out) {
            throw 'CPU test process paths do not match the owned output.'
        }
        & cl.exe /nologo /std:c++20 /EHsc /W4 /WX /O2 /MT "/Fo$obj" "/Fe$exe" (Join-Path $PSScriptRoot 'presentmon_metrics.cpp') /link /INCREMENTAL:NO
        if ($LASTEXITCODE) { throw "Compile failed: $LASTEXITCODE" }
        & $exe
        if ($LASTEXITCODE) { throw "Metric assertions failed: $LASTEXITCODE" }
        $boardExe = Join-Path $out 'board-provider.exe'
        $boardObj = Join-Path $out 'board-provider.obj'
        Register-TestDisposable $out $boardExe
        Register-TestDisposable $out $boardObj
        & cl.exe /nologo /std:c++20 /EHsc /W3 /O2 /MT /utf-8 /DNOMINMAX "/Fo$boardObj" "/Fe$boardExe" (Join-Path $root 'tools/presentmon/test-board-provider.cpp') /link /INCREMENTAL:NO advapi32.lib
        if ($LASTEXITCODE) { throw "Board provider compile failed: $LASTEXITCODE" }
        & $boardExe
        if ($LASTEXITCODE) { throw "Board provider assertions failed: $LASTEXITCODE" }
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
