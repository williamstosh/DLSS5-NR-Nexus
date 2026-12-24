# CPU-only verification of the pinned NVIDIA Streamline MFG unlock profiles.
[CmdletBinding()]
param(
    [switch]$BuildOnly,
    [string[]]$ExtraProvider,
    [string[]]$ExtraPlugin,
    [string]$OutputDirectory = (Join-Path $PSScriptRoot ('../tmp/tests/nvidia-streamline-unlock-' + [guid]::NewGuid().ToString('N'))),
    [string]$VcVars64
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
. (Join-Path $PSScriptRoot 'test-support.ps1')
$output = Initialize-TestOutput $OutputDirectory
$priorTemp = @{ TEMP = $env:TEMP; TMP = $env:TMP }
$outcome = 'Failed'
try {
    $env:TEMP = $env:TMP = $output
    Initialize-TestBuild $VcVars64
    $sdk = Join-Path $root '.local/xefg-streamline'
    $lock = Get-Content -LiteralPath (Join-Path $root 'host/xefg-streamline-lock.json') -Raw | ConvertFrom-Json
    $hashes = [ordered]@{}
    foreach ($image in $lock.runtime) {
        $path = Join-Path $sdk ([IO.Path]::GetFileName($image.path))
        $hashes[$path] = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash
        if ($hashes[$path] -ne $image.sha256) { throw "Streamline runtime identity mismatch at $path" }
    }
    $exe = Join-Path $output 'nvidia_streamline_unlock_tests.exe'
    $obj = [IO.Path]::ChangeExtension($exe, '.obj')
    $source = Join-Path $PSScriptRoot 'nvidia_streamline_unlock_tests.cpp'
    $deps = Join-Path $output 'dependencies.json'
    $arguments = @('/nologo','/std:c++20','/EHsc','/W4','/O2','/MT','/utf-8','/DNOMINMAX','/DWIN32_LEAN_AND_MEAN',
        "/I$root", $source, "/Fo$obj", "/Fe$exe", '/sourceDependencies', $deps,
        '/link','user32.lib','advapi32.lib')
    Register-TestCompilerOutput $output -ObjectPath $obj -ExecutablePath $exe
    if (-not $BuildOnly) { Register-TestDisposable $output $exe 'test-executable' }
    & cl.exe @arguments *> (Join-Path $output 'compile.log')
    if ($LASTEXITCODE -ne 0) { throw "unlock profile test compilation failed. See $output/compile.log" }
    $includes = (Get-Content -LiteralPath $deps -Raw | ConvertFrom-Json).Data.Includes
    foreach ($path in @($source, $PSCommandPath, (Join-Path $PSScriptRoot 'nvidia_streamline_unlock_cases.hpp'),
            (Join-Path $root 'temporal/nvidia_streamline_unlock.hpp'), $exe) + $includes) {
        if ($path.StartsWith($root, [StringComparison]::OrdinalIgnoreCase)) {
            $hashes[$path] = (Get-FileHash -LiteralPath $path).Hash
        }
    }
    $hashes | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $output 'hashes.json') -Encoding utf8
    if (-not $BuildOnly) {
        $extraFiles = @()
        if ($ExtraProvider) {
            $extraFiles += @($ExtraProvider | Where-Object { -not [string]::IsNullOrWhiteSpace($_) })
        }
        if ($ExtraPlugin) {
            $extraFiles += @($ExtraPlugin | Where-Object { -not [string]::IsNullOrWhiteSpace($_) })
        }
        $testArguments = @('"' + $sdk + '"')
        foreach ($path in $extraFiles) { $testArguments += '"' + $path + '"' }
        $lines = Invoke-TestProcess -Executable $exe -Directory $output -Name 'unlock' -Arguments $testArguments
        $lines | Where-Object { $_ -match '^(nvidia_unlock |FAIL: )' }
        if (@($lines | Where-Object { $_ -match '^FAIL: ' }).Count -gt 0) { throw 'unlock profile checks failed' }
    }
    $outcome = 'Passed'
} finally {
    $env:TEMP = $priorTemp.TEMP
    $env:TMP = $priorTemp.TMP
    Complete-TestOutput $output -Outcome $outcome
    Write-Output "Unlock profile test $output"
}
