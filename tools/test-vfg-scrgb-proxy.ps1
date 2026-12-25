[CmdletBinding()]
param(
    [string]$ReShadeHostPath = (Join-Path $PSScriptRoot '../.local/reshade-package/stage/dxgi.dll'),
    [string]$OutputDirectory = (Join-Path $PSScriptRoot ('../tmp/tests/vfg-scrgb-proxy-' + [guid]::NewGuid().ToString('N'))),
    [string]$VcVars64,
    [ValidateSet('Standard','Full','Acceptance')][string]$RetentionMode = 'Standard'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
. (Join-Path $root 'tests/test-support.ps1')
$directory = Initialize-TestOutput $OutputDirectory -RetentionMode $RetentionMode
$outcome = 'Failed'
try {
    $env:TEMP = $env:TMP = $env:TMPDIR = $directory
    Initialize-TestBuild $VcVars64
    $source = Join-Path $root 'tests/vfg_scrgb_proxy_tests.cpp'
    $include = Join-Path $root '.local/renodx/src'
    $exe = Join-Path $directory 'vfg-scrgb-proxy-tests.exe'
    $obj = Join-Path $directory 'vfg-scrgb-proxy-tests.obj'
    $localHost = Join-Path $directory 'ReShade64.dll'
    Add-TestReadOnlyInputLink -Directory $directory -Source $ReShadeHostPath -Destination $localHost
    Register-TestCompilerOutput -Directory $directory -ObjectPath $obj -ExecutablePath $exe
    & cl.exe /nologo /std:c++20 /EHsc /MT /W4 /utf-8 /DNOMINMAX "/I$include" $source "/Fo$obj" "/Fe$exe" /link d3d12.lib d3dcompiler.lib dxgi.lib dxguid.lib user32.lib *> (Join-Path $directory 'compile.log')
    if ($LASTEXITCODE) { throw "VFG real ReShade codec build failed: $directory/compile.log" }
    @{source=(Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash
        codec=(Get-FileHash (Join-Path $root 'temporal/vfg_scrgb_codec_dx12.hpp') -Algorithm SHA256).Hash
        reshade=(Get-FileHash -LiteralPath $localHost -Algorithm SHA256).Hash } |
        ConvertTo-Json | Set-Content (Join-Path $directory 'inputs.json') -Encoding utf8
    Invoke-TestProcess $exe $directory 'vfg-scrgb-proxy' @($localHost) -TimeoutMilliseconds 120000
    $outcome = 'Passed'
} finally {
    Complete-TestOutput $directory -Outcome $outcome
}
