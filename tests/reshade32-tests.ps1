#Requires -Version 7.4
# Run after tools/setup-bundled-reshade.ps1 -Architecture x86. No registry or game installation is used.
[CmdletBinding()]
param(
    [string]$ReShadePackageDirectory = '.local/reshade-package/stage32',
    [string]$OutputDirectory = ('tmp/tests/reshade32-' + [guid]::NewGuid().ToString('N')),
    [ValidateSet('Standard','Full','Acceptance')][string]$RetentionMode = 'Standard'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $PSScriptRoot 'test-support.ps1')
. (Join-Path $root 'tools/project-paths.ps1')
$stage = Resolve-NexusProjectPath -Root $root -Path $ReShadePackageDirectory
$receipt = Get-Content -LiteralPath (Join-Path $stage 'SOURCE.json') -Raw | ConvertFrom-Json
$dll = Join-Path $stage 'dxgi.dll'
$manifest = Join-Path $stage 'Vulkan/ReShade32.json'
if ($receipt.architecture -cne 'x86' -or $receipt.solutionPlatform -cne '32-bit' -or
    $receipt.fullAddonLevel -ne 2 -or $receipt.configuration -cne 'Release' -or
    $receipt.buildLockSha256 -cne (Get-FileHash -LiteralPath (Join-Path $root 'host/reshade-build.lock.json')).Hash -or
    $receipt.noticeLockSha256 -cne (Get-FileHash -LiteralPath (Join-Path $root 'host/reshade-notices.lock.json')).Hash -or
    $receipt.dllSha256 -cne (Get-FileHash -LiteralPath $dll).Hash -or
    $receipt.vulkanManifest.sha256 -cne (Get-FileHash -LiteralPath $manifest).Hash) {
    throw 'Use the verified ReShade Win32 stage matching the current source and notice locks.'
}
$saved = @{}
foreach ($name in 'PATH','INCLUDE','LIB','LIBPATH','WindowsSdkDir','WindowsSDKVersion','VCToolsInstallDir','TEMP','TMP','TMPDIR') {
    $saved[$name] = [Environment]::GetEnvironmentVariable($name, 'Process')
}
$directory = Initialize-TestOutput $OutputDirectory -RetentionMode $RetentionMode
$outcome = 'Failed'
try {
    $env:TEMP = $env:TMP = $env:TMPDIR = $directory
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
    $vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if ($LASTEXITCODE -or !$vs) { throw 'MSVC discovery failed.' }
    Initialize-TestBuild (Join-Path $vs 'VC/Auxiliary/Build/vcvarsamd64_x86.bat')
    $vulkan = & (Join-Path $root 'tools/setup-vulkan-headers.ps1')
    $include = Join-Path $root '.local/renodx/external/reshade/include'
    $addon = Join-Path $directory 'probe.addon32'
    $exe = Join-Path $directory 'host.exe'
    $layer = Join-Path $directory 'layer'
    Add-TestReadOnlyInputLink $directory $dll (Join-Path $directory 'd3d9.dll')
    Add-TestReadOnlyInputLink $directory $dll (Join-Path $layer 'ReShade32.dll')
    Add-TestReadOnlyInputLink $directory $manifest (Join-Path $layer 'ReShade32.json')
    $addonSource = Join-Path $PSScriptRoot 'reshade32_addon.cpp'
    $hostSource = Join-Path $PSScriptRoot 'reshade32_host.cpp'
    $addonObj = Join-Path $directory 'probe.obj'
    $hostObj = Join-Path $directory 'host.obj'
    Register-TestCompilerOutput $directory @($addonObj,$hostObj) $addon
    Register-TestDisposable $directory $addon
    Register-TestDisposable $directory $exe
    $options = @('/nologo','/std:c++20','/W4','/EHsc','/MT','/O2','/utf-8','/DNOMINMAX')
    & cl.exe @options /LD "/I$include" "/Fo$addonObj" $addonSource /link "/OUT:$addon" "/IMPLIB:$directory/probe.lib" /INCREMENTAL:NO user32.lib *> (Join-Path $directory 'addon-build.log')
    if ($LASTEXITCODE) { throw "Win32 add-on fixture build failed. See $directory/addon-build.log" }
    & cl.exe @options "/I$vulkan" "/Fo$hostObj" "/Fe$exe" $hostSource /link /INCREMENTAL:NO user32.lib *> (Join-Path $directory 'host-build.log')
    if ($LASTEXITCODE) { throw "Win32 host fixture build failed. See $directory/host-build.log" }
    Get-FileHash -LiteralPath @($PSCommandPath,$addonSource,$hostSource,$addon,$exe,$dll,$manifest) |
        ConvertTo-Json | Set-Content -LiteralPath (Join-Path $directory 'inputs.json') -Encoding utf8NoBOM
    foreach ($mode in 'd3d9','upgrade','vulkan','implicit') {
        # The layer is discovered by the child process only. ReShade needs the application INI for Vulkan.
        "[GENERAL]`r`nNoReloadOnInit=1" | Set-Content -LiteralPath (Join-Path $directory 'ReShade.ini') -Encoding ascii
        $environment = @{ NR_TEST_REQUEST_9EX=$null }
        if ($mode -eq 'upgrade') { $environment.NR_TEST_REQUEST_9EX = '1' }
        if ($mode -eq 'vulkan') {
            $environment.VK_LAYER_PATH = $layer
            $environment.VK_LOADER_LAYERS_DISABLE = '~implicit~'
        } elseif ($mode -eq 'implicit') {
            $environment.VK_LAYER_PATH = $null
            $environment.VK_IMPLICIT_LAYER_PATH = $null
            $environment.VK_INSTANCE_LAYERS = $null
            $environment.VK_ADD_IMPLICIT_LAYER_PATH = $layer
        }
        Invoke-TestProcess $exe $directory $mode @($mode) -Environment $environment
        $output = Get-Content -LiteralPath (Join-Path $directory "$mode.stdout.log")
        $expected = if ($mode -in 'vulkan','implicit') { 'create api=20000 version=1100' } else { 'create api=9000 version=9000' }
        if (@($output -cmatch '^registered addon32 sdk=\d+$').Count -ne 1 -or
            @($output -ceq $expected).Count -ne 1 -or @($output -ceq 'unregistered addon32').Count -ne 1) {
            throw "Unexpected add-on lifecycle in $mode."
        }
        $log = Join-Path $directory 'ReShade.log'
        if (Test-Path -LiteralPath $log) { Rename-Item -LiteralPath $log -NewName "$mode.ReShade.log" }
    }
    $outcome = 'Passed'
} finally {
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
    Complete-TestOutput $directory -Outcome $outcome
    Write-Host "ReShade Win32 evidence: $directory"
}
