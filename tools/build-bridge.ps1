[CmdletBinding()]
param(
    [string]$RenodxRoot = (Join-Path $PSScriptRoot '../.local/renodx'),
    [string]$BuildDirectory,
    [ValidateSet('Debug', 'Release', 'RelWithDebInfo')][string]$Configuration = 'Release',
    [switch]$DevControl
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $PSScriptRoot 'project-paths.ps1')
$build = Resolve-NexusBuildDirectory -Root $root -Path $BuildDirectory -DevControl:$DevControl
$target = Resolve-NexusProjectPath $root (Join-Path $build "$Configuration/bridge")
$intermediate = Resolve-NexusProjectPath $root (Join-Path $build "bridge/$Configuration")
$sdk = (Resolve-Path -LiteralPath (Join-Path $RenodxRoot 'external/reshade/include')).Path
$vulkan = & (Join-Path $PSScriptRoot 'setup-vulkan-headers.ps1')
. (Join-Path $PSScriptRoot 'reshade-package/dx9-headers.ps1')
$dx9Headers = Resolve-BridgeD3D9Headers -Root $root
$version = (& (Join-Path $PSScriptRoot 'check-version.ps1')).Version
if ($version -notmatch '^(\d+)\.(\d+)\.(\d+)') { throw 'Missing bridge product version.' }
$tuple = "$($Matches[1]),$($Matches[2]),$($Matches[3]),0"
$commit = & git --no-optional-locks -C $root rev-parse HEAD
if ($LASTEXITCODE -or $commit -cnotmatch '^[a-f0-9]{40}$') { throw 'Cannot identify bridge source.' }
$vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if ($LASTEXITCODE -or -not $vs) { throw 'MSVC x86/x64 C++ tools are required for the bridge.' }

[void][IO.Directory]::CreateDirectory($target)
[void][IO.Directory]::CreateDirectory($intermediate)
$files = @()
foreach ($arch in 'x86','x64') {
    $vcvars = Join-Path $vs 'VC/Auxiliary/Build/vcvarsall.bat'
    $toolArch = if ($arch -eq 'x86') { 'amd64_x86' } else { 'amd64' }
    $environment = & $env:ComSpec /d /s /c "call ""$vcvars"" $toolArch 10.0.26100.0 >nul && set"
    if ($LASTEXITCODE) { throw "MSVC environment unavailable for $arch." }
    $saved = @{}
    try {
        foreach ($line in $environment) {
            if ($line -match '^(PATH|LIB|LIBPATH|INCLUDE|VCToolsInstallDir|WindowsSdkDir|WindowsSDKVersion)=(.*)$') {
                $name = $Matches[1]
                $saved[$name] = [Environment]::GetEnvironmentVariable($name)
                [Environment]::SetEnvironmentVariable($name, $Matches[2], 'Process')
            }
        }
        foreach ($name in 'TEMP','TMP','TMPDIR') {
            $saved[$name] = [Environment]::GetEnvironmentVariable($name)
            [Environment]::SetEnvironmentVariable($name, $intermediate, 'Process')
        }
        $outputs = if ($arch -eq 'x86') { @('renodx-dlss5-bridge.addon32') }
                   else { @('renodx-dlss5-bridge.addon64','nexus-carrier.exe') }
        foreach ($file in $outputs) {
            $carrier = $file -ceq 'nexus-carrier.exe'
            $source = if ($carrier) { 'carrier.cpp' } else { 'frontend.cpp' }
            $base = Join-Path $intermediate $file
            $path = Join-Path $target $file
            $resource = @('/nologo', "/dVER_FILEVERSION=$tuple", "/fo$base.res")
            if ($arch -eq 'x64') { $resource += '/d_WIN64' }
            if ($carrier) { $resource += '/dNR_NEXUS_CARRIER_HOST' }
            if ($Configuration -eq 'Debug') { $resource += '/dRENODX_DLSS5_DEBUG' }
            & rc.exe @resource (Join-Path $root 'bridge/version.rc')
            if ($LASTEXITCODE) { throw "Version resource failed for $file." }
            $compile = @('/nologo','/std:c++20','/utf-8','/EHsc','/permissive-','/W4','/WX','/external:W0',
                         "/external:I$sdk", "/external:I$vulkan", '/DUNICODE', '/D_UNICODE', '/DNOMINMAX',
                         "/Fo$base.obj", "/Fe$path", '/Zc:__cplusplus', "/I$(Join-Path $build 'dlss5.include')")
            if (!$carrier) {
                $compile += @("/external:I$dx9Headers", "/external:I$(Join-Path $RenodxRoot 'src')",
                              "/external:I$(Join-Path $RenodxRoot 'external/json/include')", "/external:I$(Join-Path $RenodxRoot 'external/reshade')",
                              "/external:I$(Join-Path $RenodxRoot 'external/Detours/src')")
            }
            if ($Configuration -eq 'Debug') { $compile += @('/Od','/MTd','/DRENODX_DLSS5_DEBUG') }
            else { $compile += @('/O2','/MT','/DNDEBUG') }
            if ($DevControl) { $compile += '/DNR_NEXUS_DEV_CONTROL' }
            $link = @('/INCREMENTAL:NO','/OPT:REF','/OPT:ICF',"/IMPLIB:$base.lib",
                      "$base.res",'user32.lib','dxgi.lib','d3d12.lib','version.lib')
            if ($Configuration -ne 'Release') {
                $compile += '/Z7'
                $link += @('/DEBUG',"/PDB:$base.pdb")
            }
            if ($carrier) { $link += @('/SUBSYSTEM:WINDOWS','dwmapi.lib') }
            else {
                $link += @('/DLL','gdi32.lib','opengl32.lib','d3d11.lib','d3dcompiler.lib','dxguid.lib','delayimp.lib',
                           '/DELAYLOAD:opengl32.dll','/DELAYLOAD:d3d11.dll','/DELAYLOAD:d3d12.dll','/DELAYLOAD:dxgi.dll',
                           '/DELAYLOAD:winhttp.dll')
            }
            if (!$carrier) {
                # The core build embeds the same managed URP target for both widths.
                # Only the frontend runs in the application's process.
                $native = Join-Path $root 'third_party/mfg-unlocker/source/native'
                $controllers = @((Join-Path $root 'temporal/scene_engine_runtime.cpp'), (Join-Path $native 'scene_feed/unity_screen.cpp'))
                if ($arch -eq 'x64') {
                    foreach ($unit in 'unreal_cvars','creation_screen','dunia_screen','respawn_screen','fromsoft_screen','ue3_screen') {
                        $controllers += Join-Path $native "scene_feed/$unit.cpp"
                    }
                }
                $objectDir = Join-Path $intermediate "engines-$arch"
                [void][IO.Directory]::CreateDirectory($objectDir)
                $argsEngine = @($compile | Where-Object { $_ -notmatch '^/F[oe]' })
                $argsEngine += @('/c','/DSCENEFEED_URP_PAYLOAD=1',"/I$native","/I$root/temporal/scene_host","/Fo$objectDir/")
                & cl.exe @argsEngine @controllers
                if ($LASTEXITCODE) { throw "Scene Feed engine build failed for $file." }
                foreach ($unit in $controllers) {
                    $link += Join-Path $objectDir ([IO.Path]::GetFileNameWithoutExtension($unit) + '.obj')
                }
                # The frontend embeds the source readers and the catalog decoder.
                # Their x64 COMDATs exceed the regular COFF section count.
                $compile += '/bigobj'
            }
            & cl.exe @compile (Join-Path $root "bridge/$source") /link @link
            if ($LASTEXITCODE) { throw "Bridge build failed for $file." }
            $identity = [Diagnostics.FileVersionInfo]::GetVersionInfo($path)
            if ($identity.OriginalFilename -cne $file -or $identity.ProductVersion -cne $version) {
                throw "Bridge PE identity mismatch for $file."
            }
            $files += [ordered]@{ name = $file; sha256 = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash }
        }
    } finally {
        foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
    }
}
$files += @(& "$PSScriptRoot/build-bridge-vulkan.ps1" -BuildDirectory $build -Configuration $Configuration -DevControl:$DevControl)
$files += @(& "$PSScriptRoot/build-bridge-wgl.ps1" -BuildDirectory $build -Configuration $Configuration -DevControl:$DevControl -AsFiles)
$files += @(& "$PSScriptRoot/build-bridge-dx10.ps1" -BuildDirectory $build -Configuration $Configuration -DevControl:$DevControl)
[ordered]@{
    schema = 'nr-nexus-bridge-build/1'; version = $version; configuration = $Configuration
    devControl = [bool]$DevControl; commit = $commit; files = $files
} | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $target 'bridge-build.json') -Encoding utf8NoBOM
Write-Host "Bridge frontend and carrier built in $target"
