[CmdletBinding()]
param(
    [string]$BuildDirectory,
    [ValidateSet('Debug', 'Release', 'RelWithDebInfo')][string]$Configuration = 'Release',
    [switch]$DevControl
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $PSScriptRoot 'project-paths.ps1')
$build = Resolve-NexusBuildDirectory -Root $root -Path $BuildDirectory -DevControl:$DevControl
$source = Join-Path $root 'bridge/vulkan_wsi'
$camera = Join-Path $root 'third_party/mfg-unlocker/source/native/scene_feed/vulkan_camera.cpp'
$vulkan = & (Join-Path $PSScriptRoot 'setup-vulkan-headers.ps1')
$version = (& (Join-Path $PSScriptRoot 'check-version.ps1')).Version
if ($version -notmatch '^(\d+)\.(\d+)\.(\d+)') { throw 'Missing Vulkan layer product version.' }
$tuple = "$($Matches[1]),$($Matches[2]),$($Matches[3]),0"
$vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if ($LASTEXITCODE -or !$vs) { throw 'Missing x86/x64 C++ toolchain.' }
$vcvars = Join-Path $vs 'VC/Auxiliary/Build/vcvarsall.bat'
$files = @()
foreach ($arch in 'x86','x64') {
    $bits = if ($arch -eq 'x86') { '32' } else { '64' }
    $toolArch = if ($arch -eq 'x86') { 'amd64_x86' } else { 'amd64' }
    $subdirectory = "VulkanWSI/$arch"
    $target = Resolve-NexusProjectPath $root (Join-Path $build "$Configuration/bridge/$subdirectory")
    $work = Resolve-NexusProjectPath $root (Join-Path $build "bridge/$Configuration/$subdirectory")
    [void][IO.Directory]::CreateDirectory($target)
    [void][IO.Directory]::CreateDirectory($work)
    $base = Join-Path $work 'layer'
    $name = "nexus-vulkan-wsi$bits"
    $dll = Resolve-NexusProjectPath $root (Join-Path $target "$name.dll")
    $manifest = Resolve-NexusProjectPath $root (Join-Path $target "$name.json")
    $environment = & $env:ComSpec /d /s /c "call ""$vcvars"" $toolArch 10.0.26100.0 >nul && set"
    if ($LASTEXITCODE) { throw "MSVC environment unavailable for $arch." }
    $saved = @{}
    try {
        foreach ($line in $environment) {
            if ($line -match '^(PATH|LIB|LIBPATH|INCLUDE|VCToolsInstallDir|WindowsSdkDir|WindowsSDKVersion)=(.*)$') {
                $key = $Matches[1]
                $saved[$key] = [Environment]::GetEnvironmentVariable($key)
                [Environment]::SetEnvironmentVariable($key, $Matches[2], 'Process')
            }
        }
        foreach ($key in 'TEMP','TMP','TMPDIR') {
            $saved[$key] = [Environment]::GetEnvironmentVariable($key)
            [Environment]::SetEnvironmentVariable($key, $work, 'Process')
        }
        $resource = @('/nologo', "/dVER_FILEVERSION=$tuple", "/fo$base.res")
        if ($bits -eq '64') { $resource += '/d_WIN64' }
        if ($Configuration -eq 'Debug') { $resource += '/dRENODX_DLSS5_DEBUG' }
        & rc.exe @resource (Join-Path $source 'version.rc') | Out-Host
        if ($LASTEXITCODE) { throw "Resource compilation failed for $name." }
        $compile = @('/nologo','/std:c++20','/utf-8','/EHsc','/permissive-','/W4','/WX','/external:W0',
                     "/external:I$vulkan",'/DUNICODE','/D_UNICODE','/DNOMINMAX','/Zc:__cplusplus')
        if ($Configuration -eq 'Debug') { $compile += @('/Od','/MTd','/DRENODX_DLSS5_DEBUG') }
        else { $compile += @('/O2','/MT','/DNDEBUG') }
        if ($DevControl) { $compile += '/DNR_NEXUS_DEV_CONTROL' }
        $link = @('/DLL','/INCREMENTAL:NO','/OPT:REF','/OPT:ICF',"/IMPLIB:$base.lib","$base.res",'user32.lib')
        if ($Configuration -ne 'Release') {
            $compile += '/Z7'
            $link += @('/DEBUG',"/PDB:$base.pdb")
        }
        $cameraObject = Join-Path $work 'vulkan_camera.obj'
        & cl.exe @compile /c $camera "/Fo$cameraObject" /sourceDependencies (Join-Path $work 'vulkan_camera-deps.json') | Out-Host
        if ($LASTEXITCODE) { throw "Vulkan camera compilation failed for $name." }
        & cl.exe @compile (Join-Path $source 'layer.cpp') $cameraObject "/Fo$base.obj" "/Fe$dll" /link @link | Out-Host
        if ($LASTEXITCODE) { throw "Vulkan layer build failed for $name." }
        $identity = [Diagnostics.FileVersionInfo]::GetVersionInfo($dll)
        if ($identity.OriginalFilename -cne "$name.dll" -or $identity.ProductVersion -cne $version) {
            throw "Vulkan layer PE identity mismatch for $name."
        }
        [ordered]@{
            file_format_version = '1.2.1'
            layer = [ordered]@{
                name = 'VK_LAYER_NR_Nexus_WSI'; type = 'GLOBAL'; library_path = ".\$name.dll"; library_arch = $bits
                api_version = '1.4.321'; implementation_version = '1'; description = "$($identity.ProductName) Vulkan WSI"
            }
        } | ConvertTo-Json -Depth 3 | Set-Content -LiteralPath $manifest -Encoding utf8NoBOM
        foreach ($file in $dll, $manifest) {
            $files += [ordered]@{
                name = "$subdirectory/$([IO.Path]::GetFileName($file))"
                sha256 = (Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash
            }
        }
    } finally {
        foreach ($key in $saved.Keys) { [Environment]::SetEnvironmentVariable($key, $saved[$key], 'Process') }
    }
}
$files
