[CmdletBinding()]
param(
    [switch]$Run,
    [ValidateSet('x86','x64')][string[]]$Arch = @('x86','x64'),
    [ValidateSet('0','1','2')][string[]]$Profile = @('0','1','2')
)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../..')).Path
. (Join-Path $root 'tests/test-support.ps1')
$vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs -or $LASTEXITCODE) { throw 'MSVC x86/x64 build tools missing.' }
$saved = @{}
foreach ($key in 'PATH','INCLUDE','LIB','LIBPATH','WindowsSdkDir','WindowsSDKVersion','VCToolsInstallDir','TEMP','TMP','TMPDIR') {
    $saved[$key] = [Environment]::GetEnvironmentVariable($key)
}
$source = Join-Path $PSScriptRoot 'depth_gl_transfer.cpp'
$bridge = Join-Path $root 'bridge/gl.hpp'
$output = Initialize-TestOutput (Join-Path $root "tmp/cross-api/depth-gl-transfer/$([guid]::NewGuid().ToString('N'))")
$mode = if ($Run) { 'NATIVE_GPU' } else { 'COMPILE_ONLY' }
Write-Host "OpenGL depth transfer $mode $output"
$trace = [ordered]@{
    mode=$mode; source=(Get-FileHash -LiteralPath $source).Hash; gl=(Get-FileHash -LiteralPath $bridge).Hash
    script=(Get-FileHash -LiteralPath $PSCommandPath).Hash; status='Failed'; executables=@{}
    profile=$Profile; cases=@(); headers=@{}
}
try {
    foreach ($header in 'gl.hpp','gl_api.hpp','depth_gl.hpp','depth_gl_source.hpp') {
        $trace.headers[$header] = (Get-FileHash -LiteralPath (Join-Path "$root/bridge" $header)).Hash
    }
    $failures = @()
    foreach ($cpu in $Arch) {
        foreach ($key in $saved.Keys) { [Environment]::SetEnvironmentVariable($key,$saved[$key],'Process') }
        $env:TEMP = $env:TMP = $env:TMPDIR = $output
        $vcvars = if ($cpu -eq 'x64') { 'vcvars64.bat' } else { 'vcvarsamd64_x86.bat' }
        Initialize-TestBuild (Join-Path $vs "VC/Auxiliary/Build/$vcvars")
        $exe = Join-Path $output "$cpu.exe"
        $obj = Join-Path $output "$cpu.obj"
        Register-TestCompilerOutput $output $obj $exe
        Register-TestDisposable $output $exe 'fixture'
        Register-TestFixtureExecutable $output $exe
        $flags = @('/nologo','/std:c++20','/EHsc','/permissive-','/W4','/WX','/utf-8','/O2','/MT','/DNDEBUG',
            '/Zc:__cplusplus','/DUNICODE','/D_UNICODE','/DNOMINMAX','/external:W0','/external:anglebrackets',
            "/I$root/bridge","/Fo$obj","/Fe$exe")
        & cl.exe @flags $source /link /INCREMENTAL:NO user32.lib gdi32.lib opengl32.lib d3d12.lib dxgi.lib 2>&1 |
            Tee-Object -FilePath (Join-Path $output "$cpu.build.log")
        if ($LASTEXITCODE) { throw "Compile failed for $cpu." }
        $trace.executables[$cpu] = (Get-FileHash -LiteralPath $exe).Hash
        if (!$Run) { continue }
        foreach ($case in $Profile) {
            $context = if ($case -eq "0") { "legacy" } else { 43 }
            $name = "$cpu-$context-$case"
            $caseExit = $false
            try {
                $null = @(Invoke-TestProcess -Executable $exe -Directory $output -Name $name -Arguments @($case) -TimeoutMilliseconds 45000 -DeferFailureCleanup)
                $caseExit = $true
            } catch {
                Write-Warning ("{0} failed: {1}" -f $name,$_.Exception.Message)
            }
            $log = Join-Path $output "$name.stdout.log"
            $bits = if ($cpu -eq 'x86') { 32 } else { 64 }
            $passed = $caseExit -and (Select-String -LiteralPath $log -Pattern "^PASS gl-depth-v8 profile=$case bits=$bits frames=42 pairs=24 color_only=18 gl_errors=0$" -Quiet)
            $trace.cases += @{ arch=$cpu; context=$context; profile=$case; passed=$passed }
            if (!$passed) { $failures += "$cpu/$case" }
        }
    }
    if ($failures.Count) { throw "Failed GPU receipts $($failures -join ', ')" }
    $trace.status = 'Passed'
} finally {
    foreach ($key in $saved.Keys) { [Environment]::SetEnvironmentVariable($key,$saved[$key],'Process') }
    $trace | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $output 'receipt.json') -Encoding utf8NoBOM
    Complete-TestOutput $output -Outcome $trace.status
}
