[CmdletBinding(DefaultParameterSetName='Run')]
param(
    [Parameter(Mandatory)][ValidateSet('x86','x64')][string]$Architecture,
    [Parameter(Mandatory,ParameterSetName='Build')][switch]$BuildOnly,
    [Parameter(Mandatory,ParameterSetName='Run')][string]$Fixture,
    [Parameter(Mandatory,ParameterSetName='Run')][string]$ReShadeDirectory,
    [Parameter(ParameterSetName='Run')][ValidateSet('nvidia','amd')][string]$Vendor = 'nvidia',
    [Parameter(ParameterSetName='Run')][switch]$LocalFence,
    [string]$OutputDirectory = (Join-Path $PSScriptRoot "../../tmp/cross-api/vulkan-lifetime/$([guid]::NewGuid().ToString('N'))"),
    [string]$RenodxRoot = (Join-Path $PSScriptRoot '../../.local/renodx')
)

# NATIVE_GPU on a driver supporting independent D3D12 devices. Pass the
# architecture-matched source_build.ps1 output and the root containing stage
# and stage32. The source only renders a hidden window. No Carrier is started.
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '../test-support.ps1')
$sdk = (Resolve-Path -LiteralPath (Join-Path $RenodxRoot 'external/reshade/include')).Path
$vulkan = & (Join-Path $PSScriptRoot '../../tools/setup-vulkan-headers.ps1')
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs -or $LASTEXITCODE) { throw 'Missing x86/x64 C++ toolchain.' }
$saved = @{}
foreach ($name in 'PATH','INCLUDE','LIB','LIBPATH','WindowsSdkDir','WindowsSDKVersion','VCToolsInstallDir','TEMP','TMP','TMPDIR') {
    $saved[$name] = [Environment]::GetEnvironmentVariable($name)
}
$bits = if ($Architecture -eq 'x86') { 32 } else { 64 }
$outcome = 'Failed'
$output = Initialize-TestOutput $OutputDirectory
try {
    $env:TEMP = $env:TMP = $env:TMPDIR = $output
    $vcvars = if ($bits -eq 32) { 'vcvarsamd64_x86.bat' } else { 'vcvars64.bat' }
    Initialize-TestBuild (Join-Path $vs "VC/Auxiliary/Build/$vcvars")
    $code = Join-Path $PSScriptRoot 'vulkan_lifetime.cpp'
    $addon = Join-Path $output "probe.addon$bits"
    $obj = Join-Path $output 'probe.obj'
    Register-TestCompilerOutput $output $obj $addon
    Register-TestDisposable $output $addon 'fixture'
    $flags = @('/nologo','/std:c++20','/EHsc','/permissive-','/W4','/WX','/utf-8','/O2','/MT','/DNDEBUG',
        '/Zc:__cplusplus','/DUNICODE','/D_UNICODE','/DNOMINMAX','/external:W0',"/external:I$sdk",
        "/external:I$vulkan",'/sourceDependencies',"$output/dependencies.json",'/LD')
    $libs = @('user32.lib','d3d12.lib','dxgi.lib','uuid.lib','delayimp.lib','/DELAYLOAD:d3d12.dll','/DELAYLOAD:dxgi.dll')
    & cl.exe @flags $code "/Fo$obj" "/Fe$addon" /link /INCREMENTAL:NO "/IMPLIB:$output/probe.lib" @libs
    if ($LASTEXITCODE) { throw "Vulkan lifetime compilation failed for $Architecture." }
    $inputs = @($addon, $code, (Join-Path $PSScriptRoot '../../bridge/vulkan.hpp'))
    if (!$BuildOnly) {
        $stage = if ($bits -eq 32) { 'stage32' } else { 'stage' }
        $root = (Resolve-Path -LiteralPath (Join-Path $ReShadeDirectory $stage)).Path
        $exe = Join-Path $output 'source_app.exe'
        $layer = Join-Path $output 'layer'
        Add-TestReadOnlyInputLink $output $Fixture $exe
        Add-TestReadOnlyInputLink $output "$root/dxgi.dll" "$layer/ReShade$bits.dll"
        Add-TestReadOnlyInputLink $output "$root/Vulkan/ReShade$bits.json" "$layer/ReShade$bits.json"
        $inputs += @($exe, "$layer/ReShade$bits.dll", "$layer/ReShade$bits.json")
    }
    Get-FileHash -LiteralPath $inputs | Select-Object Path,Hash | ConvertTo-Json | Set-Content "$output/identity.json"
    if (!$BuildOnly) {
        @('[GENERAL]','NoReloadOnInit=1','PerformanceMode=1','[OVERLAY]','ShowSplash=0','TutorialProgress=4') |
            Set-Content "$output/ReShade.ini" -Encoding ascii
        $parameters = @('--api','vk','--vendor',$Vendor,'--width','480','--height','320','--frames','12',
            '--resize-at','6','--resize-width','528','--resize-height','296','--fps','60','--hidden')
        if ($LocalFence) { $parameters += '--no-vk-semaphore' }
        $environment = @{TEMP=$output;TMP=$output;TMPDIR=$output;VK_ADD_IMPLICIT_LAYER_PATH=$layer}
        Invoke-TestProcess $exe $output 'probe' $parameters -Environment $environment -TimeoutMilliseconds 12000 -DeferFailureCleanup
        $log = Get-Content -LiteralPath "$output/probe.stdout.log"
        $hostLog = Get-Content -LiteralPath "$output/ReShade.log" -Raw
        $route = if ($LocalFence) { 'local' } else { 'semaphore' }
        $vendorId = if ($Vendor -eq 'nvidia') { 0x10DE } else { 0x1002 }
        $start = ($log -match '^\{"event":"started"') | ConvertFrom-Json
        $end = ($log -match '^\{"event":"finished"') | ConvertFrom-Json
        if ($start.api -ne 'vk' -or $start.hidden -ne 1 -or $start.bits -ne $bits -or $start.vendor_id -ne $vendorId -or
            $start.vk_external_semaphore_requested -ne [int](!$LocalFence) -or
            $end.frames -ne 12 -or $end.vk_swapchain_generation -ne 2 -or
            @($log -match "^published generation=[12] frame=[1-6] route=$route$").Count -ne 12 -or
            @($log -match '^retired generation=[12] resources=0 devices=1$').Count -ne 2 -or
            $log -notcontains 'destroy_device devices=0' -or $log -notcontains 'PASS Vulkan lifetime' -or
            $hostLog -notmatch 'vkDestroyDevice' -or $hostLog -notmatch 'Finished exiting' -or
            $hostLog -match 'Reference count for ID3D12Device') {
            throw "Vulkan lifetime evidence incomplete ($Architecture, $Vendor, $route)."
        }
    }
    $outcome = 'Passed'
} finally {
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
    Complete-TestOutput $output -Outcome $outcome
}
