[CmdletBinding()]
param(
    [ValidateSet('x86','x64')][string[]]$Architecture = @('x86','x64'),
    [ValidateSet('nvidia','amd')][string[]]$Vendor = @('nvidia'),
    [string]$OutputDirectory,
    [string]$RenodxRoot = (Join-Path $PSScriptRoot '../../.local/renodx'),
    [string]$ToolRoot = (Join-Path $PSScriptRoot '../../.local/shader-tools'),
    [string]$EmbedTool = (Join-Path $PSScriptRoot '../../build/Release/embed_file.exe'),
    [switch]$Native
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '../test-support.ps1')
$root = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs -or $LASTEXITCODE) { throw 'MSVC unavailable.' }
$saved = @{}
foreach ($name in 'PATH','INCLUDE','LIB','LIBPATH','WindowsSdkDir','WindowsSDKVersion','VCToolsInstallDir','TEMP','TMP','TMPDIR') {
    $saved[$name] = [Environment]::GetEnvironmentVariable($name)
}
$mode = if ($Native) { 'NATIVE_GPU' } else { 'CPU' }
if (!$OutputDirectory) { $OutputDirectory = Join-Path $root "tmp/cross-api/depth9/$mode-$([guid]::NewGuid().ToString('N'))" }
$out = Initialize-TestOutput $OutputDirectory
$outcome = 'Failed'
try {
    $env:TEMP = $env:TMP = $env:TMPDIR = $out
    $shader = Join-Path $root 'shaders/bridge_depth_sm3_ps.ps_3_0.hlsl'
    $cso = Join-Path $out 'bridge_depth_sm3_ps.cso'
    $header = Join-Path $out 'bridge_depth_sm3_ps.h'
    $fxc = (Resolve-Path (Join-Path $ToolRoot 'fxc.exe')).Path
    if (!(Test-Path -LiteralPath $EmbedTool -PathType Leaf)) {
        Initialize-TestBuild
        $EmbedTool = Join-Path $out 'embed_file.exe'
        $obj = Join-Path $out 'embed_file.obj'
        Register-TestCompilerOutput $out $obj $EmbedTool
        Register-TestDisposable $out $EmbedTool 'fixture'
        & cl.exe /nologo /std:c++20 /EHsc /MT /utf-8 /FIvector (Join-Path $RenodxRoot 'src/embed_file.cpp') "/Fo$obj" "/Fe$EmbedTool" /link /INCREMENTAL:NO
        if ($LASTEXITCODE) { throw 'Host embed_file compilation failed.' }
    }
    Register-TestDisposable $out $cso
    Register-TestDisposable $out $header
    & $fxc $shader -T ps_3_0 /D __SHADER_TARGET_MAJOR=3 /D __SHADER_TARGET_MINOR=0 /Gec /nologo /O3 /Qstrip_reflect -E main -Fo $cso
    if ($LASTEXITCODE) { throw 'PS 3 compilation failed.' }
    & $EmbedTool $cso $header
    if ($LASTEXITCODE -or !(Test-Path -LiteralPath $header -PathType Leaf)) { throw 'Shader embedding failed.' }
    $source = Join-Path $PSScriptRoot 'depth9.cpp'
    $inputs = @($source,$PSCommandPath,$shader,$cso,$fxc,$EmbedTool,(Join-Path $root 'bridge/dx9.hpp'),(Join-Path $root 'bridge/depth_source_dx9.hpp'))
    Get-FileHash -LiteralPath $inputs | ConvertTo-Json | Set-Content -LiteralPath "$out/inputs.json" -Encoding utf8
    foreach ($arch in $Architecture) {
        foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name,$saved[$name],'Process') }
        $env:TEMP = $env:TMP = $env:TMPDIR = $out
        $vc = if ($arch -eq 'x64') { 'vcvars64.bat' } else { 'vcvarsamd64_x86.bat' }
        Initialize-TestBuild (Join-Path $vs "VC/Auxiliary/Build/$vc")
        $obj = Join-Path $out "$arch.obj"
        $exe = Join-Path $out "$arch.exe"
        Register-TestCompilerOutput $out $obj $exe
        Register-TestDisposable $out $exe 'fixture'
        $opts = @('/nologo','/std:c++20','/EHsc','/O2','/MT','/W4','/WX','/external:W0','/external:anglebrackets',
           '/DNOMINMAX','/DWIN32_LEAN_AND_MEAN','/DUNICODE','/D_UNICODE','/utf-8','/permissive-', "/I$out", $source,
           "/Fo$obj","/Fe$exe",'/link','/INCREMENTAL:NO','d3d9.lib','d3d11.lib','dxgi.lib','d3d12.lib',
           'user32.lib','delayimp.lib','/DELAYLOAD:d3d9.dll','/DELAYLOAD:d3d11.dll','/DELAYLOAD:dxgi.dll')
        $opts | ConvertTo-Json | Set-Content -LiteralPath "$out/$arch.arguments.json" -Encoding utf8
        & cl.exe @opts *> "$out/$arch.build.log"
        if ($LASTEXITCODE) { Get-Content -LiteralPath "$out/$arch.build.log" | Select-Object -First 10; throw "compile $arch failed" }
        $cases = if ($Native) { $Vendor } else { 'cpu' }
        foreach ($case in $cases) {
            Invoke-TestProcess $exe $out "$arch-$case" -Arguments @($case) -TimeoutMilliseconds 10000 -DeferFailureCleanup
        }
    }
    Write-Host "$mode receipts: $out"
    $outcome = 'Passed'
} finally {
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name,$saved[$name],'Process') }
    Complete-TestOutput $out -Outcome $outcome
}
