[CmdletBinding()]
param(
    [string]$OutputDirectory = (Join-Path $PSScriptRoot "../../tmp/cross-api/official-dxgi/$([guid]::NewGuid().ToString('N'))"),
    [string]$RenodxRoot = (Join-Path $PSScriptRoot '../../.local/renodx'),
    [switch]$DevControl
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '../test-support.ps1')
$sdk = (Resolve-Path -LiteralPath (Join-Path $RenodxRoot 'external/reshade/include')).Path
$vulkanId = (Get-Content (Join-Path $PSScriptRoot '../../host/tools.lock.json') -Raw | ConvertFrom-Json).vulkan_headers.commit
$vulkan = (Resolve-Path (Join-Path $PSScriptRoot "../../.local/vulkan-headers/Vulkan-Headers-$vulkanId/include")).Path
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
    foreach ($arch in 'x86','x64') {
        foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
        $env:TEMP = $env:TMP = $env:TMPDIR = $output
        $vcvars = if ($arch -eq 'x64') { 'vcvars64.bat' } else { 'vcvarsamd64_x86.bat' }
        Initialize-TestBuild (Join-Path $vs "VC/Auxiliary/Build/$vcvars")
        $exe = Join-Path $output "official-dxgi-$arch.exe"
        $obj = Join-Path $output "official-dxgi-$arch.obj"
        Register-TestCompilerOutput $output $obj $exe
        Register-TestDisposable $output $exe 'fixture'
        Register-TestFixtureExecutable $output $exe
        $flags = @('/nologo','/std:c++20','/utf-8','/EHsc','/W4','/WX','/permissive-','/O2','/MT','/DNDEBUG','/DNOMINMAX',
            '/DUNICODE','/D_UNICODE','/external:W0',"/external:I$sdk", "/external:I$vulkan",'/sourceDependencies',"$output/$arch-dependencies.json")
        if ($DevControl) { $flags += '/DNR_NEXUS_DEV_CONTROL' }
        & cl.exe @flags (Join-Path $PSScriptRoot 'official_dxgi.cpp') "/Fo$obj" "/Fe$exe" /link /INCREMENTAL:NO user32.lib
        if ($LASTEXITCODE) { throw "Official DXGI compilation failed for $arch." }
        Invoke-TestProcess $exe $output $arch -TimeoutMilliseconds 5000 -DeferFailureCleanup
    }
    $outcome = 'Passed'
} finally {
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
    Complete-TestOutput $output -Outcome $outcome
}
