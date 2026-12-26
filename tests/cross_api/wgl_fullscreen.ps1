[CmdletBinding()]
param(
    [string]$OutputDirectory = (Join-Path $PSScriptRoot "../../tmp/cross-api/wgl_fullscreen/$([guid]::NewGuid().ToString('N'))"),
    [string]$ReShadeSource,
    [switch]$DevControl
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '../test-support.ps1')
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs -or $LASTEXITCODE) { throw 'Missing x86/x64 C++ toolchain.' }
$saved = @{}
foreach ($name in 'PATH','INCLUDE','LIB','LIBPATH','WindowsSdkDir','WindowsSDKVersion','VCToolsInstallDir','TEMP','TMP','TMPDIR') {
    $saved[$name] = [Environment]::GetEnvironmentVariable($name)
}
$outcome = 'Failed'
$output = Initialize-TestOutput $OutputDirectory
try {
    if ($ReShadeSource) {
        # Only the three patched inputs need independent writable copies.
        $run = Join-Path $output "runs/$(Get-Date -Format 'yyyyMMdd-HHmmss-fff')"
        $staged = Join-Path $run 'source/source'
        [void][IO.Directory]::CreateDirectory((Join-Path $staged 'opengl'))
        foreach ($file in 'dll_main.cpp','addon.cpp','opengl/opengl_hooks_wgl.cpp','nexus_wgl_fullscreen.hpp','nexus_wgl_swap.hpp') {
            $path = Join-Path $staged $file
            Register-TestDisposable $output $path 'staging-input'
            if ($file -like '*.cpp') {
                [IO.File]::Copy((Join-Path $ReShadeSource "source/$file"), $path, $false)
            }
        }
        $patch = Join-Path $PSScriptRoot '../../tools/reshade-package/apply-bridge-wgl-fullscreen.ps1'
        $argsForPatch = @{ RunDirectory=$run; Revision='564c6c1b0c5fe5861ce3adc3ce8573ef9ecd492a' }
        $receipt = & $patch @argsForPatch
        if ($receipt.rule -cne 'bridge-wgl-fullscreen/4' -or $receipt.files.Count -ne 5) { throw 'Missing staging receipt.' }
        $receipt | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $output 'wgl-receipt.json') -Encoding utf8
        $rejected = $false
        try { & $patch @argsForPatch | Out-Null } catch { $rejected = $true }
        if (!$rejected) { throw 'Reusing patched source should fail.' }
    }
    foreach ($arch in 'x86','x64') {
        foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
        $env:TEMP = $env:TMP = $env:TMPDIR = $output
        $vcvars = if ($arch -eq 'x64') { 'vcvars64.bat' } else { 'vcvarsamd64_x86.bat' }
        Initialize-TestBuild (Join-Path $vs "VC/Auxiliary/Build/$vcvars")
        $exe = Join-Path $output "wgl_fullscreen-$arch.exe"
        $obj = Join-Path $output "wgl_fullscreen-$arch.obj"
        Register-TestCompilerOutput $output $obj $exe
        Register-TestDisposable $output $exe 'fixture'
        Register-TestFixtureExecutable $output $exe
        $flags = @('/nologo','/std:c++20','/EHsc','/permissive-','/W4','/WX','/utf-8','/O2','/MT','/DNDEBUG',
            '/Zc:__cplusplus','/DUNICODE','/D_UNICODE','/DNOMINMAX','/DWIN32_LEAN_AND_MEAN',
            '/sourceDependencies',"$output/$arch-dependencies.json")
        $flags += if ($DevControl) { '/DNR_NEXUS_DEV_CONTROL' } else { '/UNR_NEXUS_DEV_CONTROL' }
        if ($ReShadeSource) {
            # Check just the new header against the pinned ReShade declarations.
            # Do not compile or load any ReShade translation unit.
            $sdk = Join-Path $ReShadeSource 'source'
            & cl.exe /nologo /Zs /std:c++17 /permissive- /DNOMINMAX /DWIN32_LEAN_AND_MEAN /DNDEBUG /D_HAS_EXCEPTIONS=0 `
                /DNR_TEST_WGL_DECLARATIONS "/I$staged" "/I$sdk" (Join-Path $PSScriptRoot 'wgl_fullscreen.cpp')
            if ($LASTEXITCODE) { throw "WGL host contract check failed for $arch." }
            $flags += @("/I$staged", '/DNR_TEST_STAGED_WGL')
        }
        & cl.exe @flags (Join-Path $PSScriptRoot 'wgl_fullscreen.cpp') "/Fo$obj" "/Fe$exe" /link /INCREMENTAL:NO
        if ($LASTEXITCODE) { throw "WGL fullscreen mock compilation failed for $arch." }
        & $exe | Tee-Object -FilePath (Join-Path $output "$arch.log")
        if ($LASTEXITCODE) { throw "WGL fullscreen mock failed for $arch." }
    }
    $outcome = 'Passed'
} finally {
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
    Complete-TestOutput $output -Outcome $outcome
}
