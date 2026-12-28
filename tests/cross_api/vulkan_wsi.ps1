[CmdletBinding()]
param(
    [string]$OutputDirectory = (Join-Path $PSScriptRoot "../../tmp/cross-api/vulkan-wsi/$([guid]::NewGuid().ToString('N'))"),
    [string]$RenodxRoot = (Join-Path $PSScriptRoot '../../.local/renodx'),
    [switch]$DevControl
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '../test-support.ps1')
$tests = Split-Path $PSScriptRoot -Parent
$root = Split-Path $tests -Parent
$sdk = (Resolve-Path -LiteralPath (Join-Path $RenodxRoot 'external/reshade/include')).Path
$vulkan = & (Join-Path $root 'tools/setup-vulkan-headers.ps1')
$cameraRoot = Join-Path $root 'third_party/mfg-unlocker'
$cameraNative = Join-Path $cameraRoot 'source/native'
$vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs -or $LASTEXITCODE) { throw 'Missing x86/x64 C++ toolchain.' }
$saved = @{}
foreach ($name in 'PATH','INCLUDE','LIB','LIBPATH','WindowsSdkDir','WindowsSDKVersion','VCToolsInstallDir','TEMP','TMP','TMPDIR') {
    $saved[$name] = [Environment]::GetEnvironmentVariable($name)
}
$output = Initialize-TestOutput $OutputDirectory
$outcome = 'Failed'
try {
    foreach ($arch in 'x86','x64') {
        $work = Join-Path $output "bridge/Release/VulkanWSI/$arch"
        $base = Join-Path $work 'layer'
        Register-TestCompilerOutput $output @("$base.obj","$base.lib","$base.exp",(Join-Path $work 'vulkan_camera.obj'))
        Register-TestDisposable $output (Join-Path $work 'vulkan_camera-deps.json')
        Register-TestDisposable $output "$base.res"
    }
    $files = @(& (Join-Path $root 'tools/build-bridge-vulkan.ps1') -BuildDirectory $output -DevControl:$DevControl)
    if ($files.Count -ne 4) { throw 'Expected two architecture-specific Vulkan layers and manifests.' }
    $files | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $output 'files.json') -Encoding utf8NoBOM
    foreach ($arch in 'x86','x64') {
        foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
        $env:TEMP = $env:TMP = $env:TMPDIR = $output
        $vcvars = if ($arch -eq 'x64') { 'vcvars64.bat' } else { 'vcvarsamd64_x86.bat' }
        $bits = if ($arch -eq 'x64') { '64' } else { '32' }
        Initialize-TestBuild (Join-Path $vs "VC/Auxiliary/Build/$vcvars")
        $name = "nexus-vulkan-wsi$bits"
        $path = Join-Path $output "Release/bridge/VulkanWSI/$arch/$name"
        $layer = (Get-Content -LiteralPath "$path.json" -Raw | ConvertFrom-Json).layer
        if ($layer.name -cne 'VK_LAYER_NR_Nexus_WSI' -or $layer.library_path -cne ".\$name.dll" -or
            $layer.library_arch -cne $bits -or $layer.PSObject.Properties['disable_environment']) {
            throw "Incorrect explicit layer manifest for $arch."
        }
        Register-TestDisposable $output "$path.dll" 'fixture'
        $base = Join-Path $output "vulkan_wsi-$arch"
        $exe = "$base.exe"
        Register-TestCompilerOutput $output "$base.obj" $exe
        Register-TestDisposable $output $exe 'fixture'
        Register-TestFixtureExecutable $output $exe
        $flags = @('/nologo','/std:c++20','/EHsc','/permissive-','/W4','/WX','/utf-8','/O2','/MT','/DNDEBUG',
            '/Zc:__cplusplus','/DUNICODE','/D_UNICODE','/DNOMINMAX','/external:W0',"/external:I$sdk",
            "/external:I$vulkan","/external:I$tests","/external:I$cameraNative")
        $flags += if ($DevControl) { '/DNR_NEXUS_DEV_CONTROL' } else { '/UNR_NEXUS_DEV_CONTROL' }
        & cl.exe @flags (Join-Path $PSScriptRoot 'vulkan_wsi.cpp') "/Fo$base.obj" "/Fe$exe" /link /INCREMENTAL:NO user32.lib
        if ($LASTEXITCODE) { throw "Vulkan WSI mock compilation failed for $arch." }
        & $exe "$path.dll" 0 | Tee-Object -FilePath (Join-Path $output "$arch.log")
        if ($LASTEXITCODE) { throw "Vulkan WSI layer failed for $arch." }
        $window = Join-Path $output "$name.dll"
        Register-TestCompilerOutput $output "$base-window.obj" $window
        Register-TestDisposable $output $window 'fixture'
        $cameraObject = Join-Path $output "bridge/Release/VulkanWSI/$arch/vulkan_camera.obj"
        & cl.exe @flags (Join-Path $root 'bridge/vulkan_wsi/layer.cpp') $cameraObject "/Fo$base-window.obj" "/Fe$window" (
            "/FI$PSScriptRoot/vulkan_wsi_window.hpp") /link /DLL /INCREMENTAL:NO user32.lib
        if ($LASTEXITCODE) { throw "Vulkan WSI mock window compilation failed for $arch." }
        & $exe $window 1 | Tee-Object -FilePath (Join-Path $output "$arch-window.log")
        if ($LASTEXITCODE) { throw "Vulkan WSI mock window failed for $arch." }
        if ($arch -eq 'x64') {
            $cameraCases = [ordered]@{
                'vulkan_camera_policy' = (Join-Path $cameraRoot 'tests/scene_feed/vulkan_camera_tests.cpp')
                'vulkan_camera_routes' = (Join-Path $PSScriptRoot 'vulkan_camera_observation.cpp')
            }
            foreach ($case in $cameraCases.Keys) {
                $cameraBase = Join-Path $output $case
                $cameraExe = "$cameraBase.exe"
                Register-TestCompilerOutput $output "$cameraBase.obj" $cameraExe
                Register-TestDisposable $output $cameraExe 'fixture'
                Register-TestFixtureExecutable $output $cameraExe
                $objects = @(if ($case -eq 'vulkan_camera_routes') { $cameraObject })
                & cl.exe @flags $cameraCases[$case] @objects "/Fo$cameraBase.obj" "/Fe$cameraExe" /link /INCREMENTAL:NO
                if ($LASTEXITCODE) { throw "Vulkan camera CPU compilation failed for $case." }
                & $cameraExe | Tee-Object -FilePath "$cameraBase.log"
                if ($LASTEXITCODE) { throw "Vulkan camera CPU test failed for $case." }
            }
        }
    }
    $outcome = 'Passed'
} finally {
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
    Complete-TestOutput $output -Outcome $outcome
}
