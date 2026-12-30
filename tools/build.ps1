[CmdletBinding()]
param(
    [string]$RenodxRoot = (Join-Path $PSScriptRoot '../.local/renodx'),
    [Parameter(Mandatory)][string]$ToolRoot,
    [string]$BuildDirectory,
    [ValidateSet('Debug', 'Release', 'RelWithDebInfo')][string]$Configuration = 'Release',
    [switch]$ImeDiagnostics,
    [switch]$DevControl,
    [switch]$LookChainExit,
    [switch]$ForTest
)

$ErrorActionPreference = 'Stop'
$taskRoot = Split-Path -Parent $PSScriptRoot
. (Join-Path $PSScriptRoot 'project-paths.ps1')
$taskBuild = Resolve-NexusBuildDirectory -Root $taskRoot -Path $BuildDirectory -DevControl:$DevControl
$taskTestMarker = Join-Path $taskBuild '.nr-nexus-test-build'
if ($ForTest) {
    $taskTmpPrefix = (Join-Path $taskRoot 'tmp') + [IO.Path]::DirectorySeparatorChar
    if (-not $BuildDirectory -or -not $taskBuild.StartsWith($taskTmpPrefix, [StringComparison]::OrdinalIgnoreCase)) {
        throw '-ForTest requires a dedicated -BuildDirectory below this checkout tmp/.'
    }
    if ((Test-Path -LiteralPath $taskBuild) -and
        (Get-ChildItem -LiteralPath $taskBuild -Force | Select-Object -First 1) -and
        -not (Test-Path -LiteralPath $taskTestMarker -PathType Leaf)) {
        throw '-ForTest cannot reuse a nonempty ordinary or release build directory.'
    }
} elseif (Test-Path -LiteralPath $taskTestMarker) {
    throw 'A test-only build tree cannot be reused for distribution.'
}
& (Join-Path $PSScriptRoot 'check-version.ps1') | Format-List
& (Join-Path $PSScriptRoot 'check-branding.ps1')
$taskSource = (Resolve-Path -LiteralPath $RenodxRoot).Path
# The host is not read-only: nmake writes next to its Detours sources.
$taskDetours = Resolve-NexusProjectPath -Root $taskRoot -Path (Join-Path $taskSource 'external/Detours/src')
$taskTools = (Resolve-Path -LiteralPath $ToolRoot).Path
$taskAddon = Join-Path $taskSource 'src/addons/dlss5'
$taskLock = Get-Content -LiteralPath (Join-Path $taskRoot 'host/lock.json') -Raw | ConvertFrom-Json
if ((& git --no-optional-locks -C $taskSource rev-parse HEAD) -cne $taskLock.host.commit) {
    throw 'The build requires the RenoDX commit pinned in host/lock.json.'
}
foreach ($taskInput in $taskLock.compatibility.files.PSObject.Properties) {
    if ((Get-FileHash -LiteralPath (Join-Path $taskSource $taskInput.Name)).Hash -cne $taskInput.Value) {
        throw "Host compatibility input differs from host/lock.json: $($taskInput.Name). Apply the current host/renodx-compat.patch."
    }
}
$taskHostChanges = @(& git --no-optional-locks -C $taskSource diff --name-only --ignore-submodules=all HEAD -- . ':(exclude)external' ':(exclude)src/addons/dlss5')
if ($LASTEXITCODE -ne 0 -or (Compare-Object ($taskHostChanges | Sort-Object) @($taskLock.compatibility.files.PSObject.Properties.Name | Sort-Object))) {
    throw 'Host modifications must be limited to the pinned compatibility files.'
}
foreach ($taskDependency in $taskLock.dependencies) {
    $taskDependencyRoot = Join-Path $taskSource $taskDependency.path
    if ((& git --no-optional-locks -C $taskDependencyRoot rev-parse HEAD) -cne $taskDependency.commit) {
        throw "Dependency commit differs from host/lock.json: $($taskDependency.path)"
    }
    & git --no-optional-locks -C $taskDependencyRoot diff --quiet --ignore-submodules=all HEAD
    if ($LASTEXITCODE -ne 0) { throw "Dependency inputs are modified: $($taskDependency.path)" }
}
$taskSourceFiles = @(Get-ChildItem -LiteralPath $taskRoot -File | Where-Object Extension -In @('.cpp','.hpp','.h') | ForEach-Object Name)
$taskSourceFiles += @(Get-ChildItem -LiteralPath (Join-Path $taskRoot 'shaders'),(Join-Path $taskRoot 'ui'),(Join-Path $taskRoot 'sr'),(Join-Path $taskRoot 'temporal'),(Join-Path $taskRoot 'bridge') -File -Recurse | ForEach-Object { [IO.Path]::GetRelativePath($taskRoot, $_.FullName) })
foreach ($taskFile in $taskSourceFiles + @('version.h', 'cmake/nexus-version.cmake')) {
    if ((Get-FileHash -LiteralPath (Join-Path $taskAddon $taskFile)).Hash -cne
        (Get-FileHash -LiteralPath (Join-Path $taskRoot $taskFile)).Hash) {
        throw "The host's dlss5 source differs from this checkout: $taskFile"
    }
}
$taskVsWhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$taskVsRoot = & $taskVsWhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if ($LASTEXITCODE -ne 0 -or -not $taskVsRoot) { throw 'Visual Studio 2022 C++ BuildTools are required.' }
$taskCmake = Join-Path $taskVsRoot 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe'
$taskVcVars = Join-Path $taskVsRoot 'VC/Auxiliary/Build/vcvarsall.bat'
$taskTmp = Resolve-NexusBuildTemp -Root $taskRoot -Preferred $env:TMPDIR
[void][IO.Directory]::CreateDirectory($taskTmp)
$taskOldTemp = @($env:TEMP, $env:TMP, $env:TMPDIR)
try {
    $env:TEMP = $env:TMP = $env:TMPDIR = $taskTmp
    if ($ForTest) {
        [void][IO.Directory]::CreateDirectory($taskBuild)
        [IO.File]::WriteAllText($taskTestMarker, 'test-only: runtime assets are staged per fixture')
    }
    . (Join-Path $PSScriptRoot 'detours-build.ps1')
    $null = Invoke-NexusDetoursBuild -Root $taskRoot -SourceDirectory $taskDetours -VcVarsAll $taskVcVars
    $taskCxx = '/DWIN32 /D_WINDOWS /W3 /GR /EHsc /utf-8'
    if ($LookChainExit) { $taskCxx += ' /DNR_NEXUS_CHAIN_EXIT_DEFAULT' }
    $taskArguments = @(
        '-S', $taskSource, '-B', $taskBuild, '-G', 'Visual Studio 17 2022', '-A', 'x64',
        ('-DCMAKE_PROJECT_renodx_INCLUDE=' + (Join-Path $taskRoot 'cmake/nexus-version.cmake')),
        ('-DRENODX_SHADER_SOURCE_ROOT_dlss5:PATH=' + (Join-Path $taskRoot 'shaders')),
        ('-DFXC_BIN=' + (Join-Path $taskTools 'fxc.exe')),
        ('-DDXC_BIN=' + (Join-Path $taskTools 'dxc.exe')),
        ('-DSLANGC_BIN=' + (Join-Path $taskTools 'slangc.exe')),
        '-DRENODX_BUILD_TESTS=OFF',
        ('-DNR_NEXUS_IME_DIAGNOSTICS=' + $(if ($ImeDiagnostics) { 'ON' } else { 'OFF' })),
        ('-DNR_NEXUS_DEV_CONTROL=' + $(if ($DevControl) { 'ON' } else { 'OFF' })),
        '-DCMAKE_SYSTEM_VERSION=10.0.26100.0',
        ('-DCMAKE_CXX_FLAGS=' + $taskCxx),
        '-DCMAKE_MODULE_LINKER_FLAGS=/DELAYLOAD:winhttp.dll'
    )
    & $taskCmake @taskArguments
    if ($LASTEXITCODE -ne 0) { throw "CMake configure failed: $LASTEXITCODE" }
    $taskBuildArguments = @('--build', $taskBuild, '--config', $Configuration, '--target', 'dlss5', '--parallel', '2')
    if ($ForTest) {
        # The VS dlss5 post-build event only deploys the distribution runtime.
        $taskBuildArguments += @('--', '/p:PostBuildEventUseInBuild=false')
    }
    & $taskCmake @taskBuildArguments
    if ($LASTEXITCODE -ne 0) { throw "dlss5 build failed: $LASTEXITCODE" }
    & (Join-Path $PSScriptRoot 'build-bridge.ps1') -RenodxRoot $taskSource -BuildDirectory $taskBuild -Configuration $Configuration -DevControl:$DevControl
    if (-not $ForTest) {
        . (Join-Path $PSScriptRoot 'gameinput-package.ps1')
        $null = Install-GameInputBuild -Root $taskRoot -OutputDirectory (Join-Path $taskBuild $Configuration)
        # Both ordinary and DEV candidates carry the same native, portable ETW collector.
        $taskMonitorDirectory = Resolve-NexusProjectPath -Root $taskRoot -Path (Join-Path $taskBuild "$Configuration/NR-Nexus/monitor")
        & (Join-Path $PSScriptRoot 'presentmon/build.ps1') -OutputDirectory $taskMonitorDirectory | Out-Null
        & $taskCmake -E copy_if_different (Join-Path $PSScriptRoot 'presentmon/LICENSE-PresentMon.txt') (Join-Path $taskMonitorDirectory 'LICENSE-PresentMon.txt')
        if ($LASTEXITCODE -ne 0) { throw 'PresentMon license deployment failed.' }
        foreach ($taskName in Get-Content -LiteralPath (Join-Path $PSScriptRoot 'scene-database-files.txt')) {
            $taskDestination = Join-Path $taskBuild "$Configuration/NR-Nexus/Database/$taskName"
            [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($taskDestination))
            & $taskCmake -E copy_if_different (Join-Path $taskRoot "database/$taskName") $taskDestination
            if ($LASTEXITCODE -ne 0) { throw "Scene Feed database deployment failed: $taskName" }
        }
        # A clean ReShade installation searches the base directory for effects.
        & $taskCmake -E copy_if_different (Join-Path $taskRoot 'distribution/NR Nexus.fx') (Join-Path $taskBuild "$Configuration/NR Nexus.fx")
        if ($LASTEXITCODE -ne 0) { throw "NR Nexus.fx deployment failed: $LASTEXITCODE" }
        $taskFrayxel = & (Join-Path $PSScriptRoot 'setup-frayxel.ps1') -ToolRoot $taskTools
        $taskFrayxelDir = Resolve-NexusProjectPath -Root $taskRoot -Path (Join-Path $taskBuild "$Configuration/NR-Nexus/frayxel")
        [void][IO.Directory]::CreateDirectory($taskFrayxelDir)
        & $taskCmake -E copy_if_different $taskFrayxel (Join-Path $taskFrayxelDir 'frayxel_d3d12.dll')
        if ($LASTEXITCODE -ne 0) { throw 'Frayxel runtime deployment failed.' }
        & $taskCmake -E copy_if_different (Join-Path $taskRoot 'third_party/temporal/Frayxel/LICENSE') (Join-Path $taskFrayxelDir 'LICENSE')
        if ($LASTEXITCODE -ne 0) { throw 'Frayxel license deployment failed.' }
        $taskFrayxelReceipt = Join-Path $taskBuild "$Configuration/frayxel-build.json"
        & $taskCmake -E copy_if_different (Join-Path (Split-Path -Parent $taskFrayxel) 'frayxel-build.json') $taskFrayxelReceipt
        if ($LASTEXITCODE -ne 0) { throw 'Frayxel provenance deployment failed.' }
        . (Join-Path $PSScriptRoot 'frayxel-build-identity.ps1')
        $null = Read-FrayxelBuildIdentity $taskRoot (Join-Path $taskFrayxelDir 'frayxel_d3d12.dll') $taskFrayxelReceipt
        # Both ordinary and DEV builds ship the same standalone performance worker.
        # Its SDK inputs are already prepared by setup-temporal; deploy only the
        # two shared private inference runtimes.
        $taskTemporalLock = Get-Content -LiteralPath (Join-Path $taskRoot 'host/temporal-lock.json') -Raw | ConvertFrom-Json
        foreach ($taskRuntime in @($taskTemporalLock.inference_runtime.runtime_files)) {
            $taskRuntimeSource = Join-Path $taskRoot ".local/temporal/$($taskRuntime.source)"
            if (-not (Test-Path -LiteralPath $taskRuntimeSource -PathType Leaf) -or (Get-FileHash -LiteralPath $taskRuntimeSource).Hash -ine $taskRuntime.sha256) {
                throw "Missing or changed VFG Performance runtime: $($taskRuntime.source). Run setup-temporal.ps1."
            }
            & $taskCmake -E copy_if_different $taskRuntimeSource (Join-Path $taskBuild "$Configuration/$($taskRuntime.package)")
            if ($LASTEXITCODE -ne 0) { throw "VFG Performance runtime deployment failed: $($taskRuntime.package)" }
        }
        . (Join-Path $PSScriptRoot 'vfg-portable-package.ps1')
        Install-VfgPortableBuild $taskRoot $taskTools (Join-Path $taskBuild $Configuration) (Join-Path $taskBuild 'vfg-portable-worker')
        # The optional VFX wheel may be prepared after an otherwise up-to-date build.
        $taskVfxLock = Get-Content -LiteralPath (Join-Path $taskRoot 'host/nvidia-vfg-lock.json') -Raw | ConvertFrom-Json
        foreach ($taskFeature in @($taskVfxLock.videoSuperResolution, $taskVfxLock.trueHdr)) {
            $taskFeatureSource = Join-Path $taskRoot ".local/temporal/nvidia-vfx-python-$($taskVfxLock.wheel.version)/nvvfx/libs/$($taskFeature.dll)"
            if (-not (Test-Path -LiteralPath $taskFeatureSource -PathType Leaf)) { continue }
            if ((Get-FileHash -LiteralPath $taskFeatureSource -Algorithm SHA256).Hash -ine $taskFeature.sha256) {
                throw "$($taskFeature.dll) SHA-256 does not match host/nvidia-vfg-lock.json."
            }
            & $taskCmake -E copy_if_different $taskFeatureSource (Join-Path $taskBuild "$Configuration/NR-Nexus/$($taskFeature.dll)")
            if ($LASTEXITCODE -ne 0) { throw "$($taskFeature.dll) deployment failed: $LASTEXITCODE" }
        }
    }
} finally {
    $env:TEMP = $taskOldTemp[0]
    $env:TMP = $taskOldTemp[1]
    $env:TMPDIR = $taskOldTemp[2]
}
