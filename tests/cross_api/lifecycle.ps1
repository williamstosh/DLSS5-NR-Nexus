[CmdletBinding()]
param(
    [string]$OutputDirectory = (Join-Path $PSScriptRoot "../../tmp/cross-api/lifecycle/$([guid]::NewGuid().ToString('N'))"),
    [string]$RenodxRoot = (Join-Path $PSScriptRoot '../../.local/renodx'),
    [string]$ToolRoot = (Join-Path $PSScriptRoot '../../.local/shader-tools'),
    [string]$EmbedTool = (Join-Path $PSScriptRoot '../../build/Release/embed_file.exe'),
    [switch]$DevControl
)

$ErrorActionPreference = 'Stop'
$buildMissingTool = !$PSBoundParameters.ContainsKey('EmbedTool')
. (Join-Path $PSScriptRoot '../test-support.ps1')
. (Join-Path $PSScriptRoot 'depth-shaders.ps1')
$sdk = (Resolve-Path -LiteralPath (Join-Path $RenodxRoot 'external/reshade/include')).Path
$hostSrc = (Resolve-Path -LiteralPath (Join-Path $RenodxRoot 'src')).Path
. (Join-Path $PSScriptRoot '../../tools/reshade-package/dx9-headers.ps1')
$dx9Headers = Resolve-BridgeD3D9Headers -Root (Join-Path $PSScriptRoot '../..')
$vulkan = & (Join-Path $PSScriptRoot '../../tools/setup-vulkan-headers.ps1')
$tests = Split-Path $PSScriptRoot -Parent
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
    $env:TEMP = $env:TMP = $env:TMPDIR = $output
    $inputs = [ordered]@{ mode='CPU+MOCK'; dev=[bool]$DevControl }
    New-CrossApiDepthShaders $output $hostSrc $ToolRoot $EmbedTool $inputs -BuildMissingTool:$buildMissingTool -Sm3 -Sm4 -Sm5 -Vulkan -Scene
    $inputs | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $output 'inputs.json') -Encoding utf8
    foreach ($arch in 'x86','x64') {
        foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
        $env:TEMP = $env:TMP = $env:TMPDIR = $output
        $vcvars = if ($arch -eq 'x64') { 'vcvars64.bat' } else { 'vcvarsamd64_x86.bat' }
        Initialize-TestBuild (Join-Path $vs "VC/Auxiliary/Build/$vcvars")
        $exe = Join-Path $output "lifecycle-$arch.exe"
        $obj = Join-Path $output "lifecycle-$arch.obj"
        Register-TestCompilerOutput $output $obj $exe
        Register-TestDisposable $output $exe 'fixture'
        Register-TestFixtureExecutable $output $exe
        $flags = @('/nologo','/std:c++20','/EHsc','/permissive-','/W4','/WX','/utf-8','/O2','/MT','/DNDEBUG',
            '/Zc:__cplusplus','/DUNICODE','/D_UNICODE','/DNOMINMAX','/external:W0',"/external:I$sdk",
            "/external:I$vulkan","/external:I$tests","/external:I$dx9Headers","/external:I$hostSrc","/I$output",
            "/external:I$(Join-Path $RenodxRoot 'external/json/include')", "/external:I$(Join-Path $RenodxRoot 'external/reshade')", "/external:I$(Join-Path $RenodxRoot 'external/Detours/src')",
            '/sourceDependencies',"$output/$arch-dependencies.json")
        $flags += if ($DevControl) { '/DNR_NEXUS_DEV_CONTROL' } else { '/UNR_NEXUS_DEV_CONTROL' }
        $libs = @('user32.lib','gdi32.lib','opengl32.lib','d3d11.lib','d3dcompiler.lib','dxguid.lib','d3d12.lib','dxgi.lib','version.lib','delayimp.lib',
            '/DELAYLOAD:opengl32.dll','/DELAYLOAD:d3d11.dll','/DELAYLOAD:d3d12.dll','/DELAYLOAD:dxgi.dll')
        & cl.exe @flags (Join-Path $PSScriptRoot 'lifecycle.cpp') "/Fo$obj" "/Fe$exe" /link /INCREMENTAL:NO @libs
        if ($LASTEXITCODE) { throw "Lifecycle test compilation failed for $arch." }
        & $exe | Tee-Object -FilePath (Join-Path $output "$arch.log")
        if ($LASTEXITCODE) { throw "Lifecycle test failed for $arch." }
    }
    $outcome = 'Passed'
} finally {
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
    Complete-TestOutput $output -Outcome $outcome
}
