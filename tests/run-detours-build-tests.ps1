[CmdletBinding()]
param([string]$RenodxRoot = (Join-Path $PSScriptRoot '../.local/renodx'))

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $root 'tools/project-paths.ps1')
. (Join-Path $root 'tools/detours-build.ps1')
$source = Resolve-NexusProjectPath -Root $root -Path (Join-Path $RenodxRoot 'external/Detours/src')
$fixture = Resolve-NexusProjectPath -Root $root -Path ('tmp/detours-build-tests-' + [guid]::NewGuid().ToString('N'))
$fixtureSource = Join-Path $fixture 'src'
[void][IO.Directory]::CreateDirectory($fixtureSource)
# This small writable fixture is required to exercise changed inputs without
# editing the pinned dependency or disturbing the shared production library.
Get-ChildItem -LiteralPath $source -File | ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination $fixtureSource }
Copy-Item -LiteralPath (Join-Path (Split-Path -Parent $source) 'system.mak') -Destination $fixture
$vsWhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vsRoot = & $vsWhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if ($LASTEXITCODE -ne 0 -or -not $vsRoot) { throw 'Missing Visual Studio 2022 C++ tools.' }
$vc = Join-Path $vsRoot 'VC/Auxiliary/Build/vcvarsall.bat'
$oldTemp = @($env:TEMP, $env:TMP, $env:TMPDIR)
$oldCl = $env:CL
$results = [Collections.Generic.List[object]]::new()

function Test-DetoursBuild([string]$Case, [bool]$ShouldRebuild) {
    $result = Invoke-NexusDetoursBuild -Root $root -SourceDirectory $fixtureSource -VcVarsAll $vc
    $library = Join-Path $fixture 'lib.X64/detours.lib'
    if ($result.Rebuilt -ne $ShouldRebuild -or $result.LibrarySha256 -cne (Get-FileHash -LiteralPath $library).Hash) {
        throw "Unexpected Detours result: $Case"
    }
    foreach ($header in @('detours.h', 'detver.h')) {
        if ((Get-FileHash -LiteralPath (Join-Path $fixtureSource $header)).Hash -cne (Get-FileHash -LiteralPath (Join-Path $fixture "include/$header")).Hash) {
            throw "Generated header mismatch: $Case/$header"
        }
    }
    if (-not $ShouldRebuild -and $results.Count -and $results[$results.Count - 1].LibrarySha256 -cne $result.LibrarySha256) {
        throw "Reused Detours archive changed: $Case"
    }
    $results.Add([pscustomobject]@{ Case = $Case; Rebuilt = $result.Rebuilt; Reason = $result.Reason; LibrarySha256 = $result.LibrarySha256 })
}

try {
    $env:TEMP = $env:TMP = $env:TMPDIR = $fixture
    Test-DetoursBuild 'first build' $true
    Test-DetoursBuild 'same inputs' $false
    $sourceFile = Get-Item -LiteralPath (Join-Path $fixtureSource 'detours.cpp')
    $sourceFile.LastWriteTimeUtc = [DateTime]::UtcNow
    Test-DetoursBuild 'timestamp-only source change' $false

    $extraHeader = Join-Path $fixture 'test-include.h'
    [IO.File]::WriteAllText($extraHeader, '// transitive input v1')
    $sourceHeader = Join-Path $fixtureSource 'detours.h'
    [IO.File]::AppendAllText($sourceHeader, "`r`n#include `"../test-include.h`"`r`n")
    Test-DetoursBuild 'changed source header' $true
    [IO.File]::WriteAllText($extraHeader, '// transitive input v2')
    Test-DetoursBuild 'changed transitive header' $true
    Test-DetoursBuild 'unchanged transitive header' $false

    $generatedHeader = Resolve-NexusProjectPath -Root $root -Path (Join-Path $fixture 'include/detver.h')
    Remove-Item -LiteralPath $generatedHeader
    Test-DetoursBuild 'missing generated header' $true
    [IO.File]::AppendAllText((Join-Path $fixture 'lib.X64/detours.lib'), 'corrupt')
    Test-DetoursBuild 'corrupt archive' $true
    $env:CL = ($oldCl + ' /DNR_NEXUS_DETOURS_TEST=1').Trim()
    Test-DetoursBuild 'changed compiler arguments' $true
    Test-DetoursBuild 'same compiler arguments' $false
    $results | Format-Table Case, Rebuilt, Reason
    $results | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $fixture 'result.json') -Encoding UTF8
    Write-Host "Detours build regression passed: $($results.Count) checks. $fixture"
} finally {
    $env:CL = $oldCl
    $env:TEMP, $env:TMP, $env:TMPDIR = $oldTemp
}
