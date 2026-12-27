[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateSet('portal2','portal2-vulkan','just-cause-2','tomb-raider-2013',
        'crysis-dx9','crysis-dx10','crysis64-dx9','crysis64-dx10','batman-dx9','batman-dx11')][string]$Game,
    [Parameter(Mandatory)][string]$BridgeRoot,
    [ValidateSet('window','benchmark','gpu-benchmark','laser-intro')][string]$Scene = 'window',
    [switch]$Windowed,
    [switch]$Fullscreen,
    [switch]$Borderless,
    [ValidateRange(320,16384)][int]$Width,
    [ValidateRange(200,16384)][int]$Height,
    [switch]$CompleteBenchmark,
    [switch]$CrysisFloatExceptionsOff,
    [switch]$CrysisWin8Compatibility,
    [ValidateSet('WIN8RTM','VISTASP2')][string]$CrysisCompatibility,
    [switch]$PortalExeProxy,
    [switch]$PortalNoMSAA,
    [switch]$Native,
    [switch]$ReShadeOnly,
    [switch]$DevControl,
    [ValidateRange(0,2)][int]$SourceDepthDX9 = 0,
    [ValidateRange(0,2)][int]$SourceDepthDX10 = 0,
    [ValidateRange(0,2)][int]$SourceDepthDX11 = 0,
    [switch]$DevDepthDX10,
    [switch]$DevDepthDX11,
    [switch]$DevDepthDX11Gpu,
    [switch]$UpgradeD3D9,
    [ValidateRange(0,16)][int]$SourceMaxFrameLatency = 0,
    [switch]$SourceWindowed,
    [switch]$SourceBorderless,
    [switch]$PreserveSourceSize,
    [ValidateSet('Follow','Borderless')][string]$FullscreenMode,
    [ValidateRange(0,1)][int]$SourceSyncInterval = -1,
    [switch]$BridgeSupport,
    [string]$ReShadeBridgeDirectory,
    [string]$ReShadePackageDirectory,
    [string]$CandidateDirectory,
    [string]$ReShade32PackageDirectory,
    [string]$RhiServicePlan,
    [string]$CarrierIni,
    [hashtable]$Settings = @{},
    [ValidateNotNullOrEmpty()][string[]]$HotSettings = @(),
    [string]$CaptureScript,
    [string]$HdrRegionDll,
    [ValidateRange(0,360)][int]$CaptureSeconds = 0,
    [string]$Python,
    [switch]$Preflight,
    [switch]$Recover,
    [ValidatePattern('^(?:0[xX][0-9a-fA-F]{1,8}|[0-9]{1,10})$')][string]$TestAffinityMask,
    [ValidateSet('common','mixed')][string]$Jc2SizeSyntax,
    [switch]$Jc2LongExit
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$project = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
. (Join-Path $project 'tests/test-support.ps1')
. (Join-Path $project 'tests/cross_api/runtime.ps1')
. (Join-Path $project 'tools/reshade-package/bridge-rules.ps1')
. (Join-Path $project 'tools/reshade-package/official.ps1')
. (Join-Path $project 'tests/cross_api/bridge-components.ps1')

function Get-VerifiedBridgeHost([string]$Stage, [string]$Architecture) {
    if ([IO.Path]::GetRelativePath($project, $Stage) -notmatch '^(\.local|tmp)[\\/]') {
        throw 'Use a project-owned ReShade stage below .local/ or tmp/.'
    }
    Assert-TestArtifactPath (Join-Path $Stage 'SOURCE.json')
    Assert-TestArtifactPath (Join-Path $Stage 'dxgi.dll')
    $source = Get-Content -LiteralPath (Join-Path $Stage 'SOURCE.json') -Raw | ConvertFrom-Json
    $hash = (Get-FileHash -LiteralPath (Join-Path $Stage 'dxgi.dll')).Hash
    $lockPath = Join-Path $project 'host/reshade-build.lock.json'
    $lock = Get-Content -LiteralPath $lockPath -Raw | ConvertFrom-Json
    # GitHub Windows checkouts can materialize the pinned lock with CRLF while
    # a local checkout uses LF. Accept only the SHA of the same lock bytes,
    # including either newline representation; all other source checks remain.
    $lockText = [Text.Encoding]::UTF8.GetString([IO.File]::ReadAllBytes($lockPath))
    $lockLf = $lockText.Replace("`r`n", "`n")
    $lockCrLf = $lockLf.Replace("`n", "`r`n")
    $lockHashes = @((Get-FileHash -LiteralPath $lockPath).Hash)
    foreach ($body in $lockLf, $lockCrLf) {
        $lockHashes += [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($body)))
    }
    if ($source.schema -cne 'nr-nexus-reshade-source/1' -or $source.architecture -cne $Architecture -or
        $source.configuration -cne $lock.configuration -or $source.fullAddonLevel -ne $lock.fullAddonLevel -or
        $source.addonApi -ne $lock.addonApi -or $source.dll -cne 'dxgi.dll' -or
        $source.sourceTag -cne $lock.source.tag -or $source.sourceTree -cne $lock.source.tree -or
        $source.sourceRevision -cne $lock.source.revision -or $source.dllSha256 -ine $hash -or
        $source.buildLockSha256 -notin $lockHashes) {
        throw "ReShade $Architecture does not match its build and source lock."
    }
    Assert-BridgeReShadeRules -Receipt $source -RequireBridge:$BridgeSupport
    return [ordered]@{
        sha256=$hash; sourceRevision=$source.sourceRevision
        compatibility=$(if ($source.PSObject.Properties['compatibility']) { $source.compatibility })
        bridgeHdr=$(if ($source.PSObject.Properties['bridgeHdr']) { $source.bridgeHdr })
    }
}

function Assert-BridgeCaptureBudget {
    if (!$CaptureScript) { return }
    $actual = (Resolve-Path -LiteralPath $CaptureScript).Path
    $carrier = (Resolve-Path -LiteralPath (Join-Path $project 'tools/game-test/carrier_capture.py')).Path
    # static_capture.CARRIER_CAPTURE_MIN_HOLD: 25 seconds remaining at
    # collector entry plus five seconds for launching the Python process.
    # A different capture script owns its own measurement and budget.
    if ($actual -ieq $carrier -and $CaptureSeconds -lt 30) {
        throw 'carrier_capture.py requires at least 30 seconds of protected hold (25 seconds remaining plus startup time).'
    }
}

function Get-BridgeDisplayRequest {
    if ([bool]$Width -ne [bool]$Height) { throw 'Supply both Width and Height or leave both unspecified.' }
    $launch = @{}
    if ($Windowed) { $launch.Windowed = $true }
    if ($Fullscreen) { $launch.Fullscreen = $true }
    if ($Borderless) { $launch.Borderless = $true }
    if ($launch.Count -gt 1) { throw 'Windowed, Fullscreen and Borderless are mutually exclusive.' }
    if ($Width) { $launch.Width = $Width; $launch.Height = $Height }
    if ($PortalNoMSAA) {
        if ($Recover -or $Game -ne 'portal2') { throw 'PortalNoMSAA requires a new Portal 2 Direct3D launch.' }
        $launch.PortalNoMSAA = $true
    }

    # A game can start in its own fullscreen mode and still request a windowed source chain.
    $source = [ordered]@{}
    if ($PreserveSourceSize) {
        if ($Native -or $ReShadeOnly -or $Recover -or $FullscreenMode -ne 'Borderless' -or
            $Game -notin 'just-cause-2','crysis-dx10','crysis64-dx10','tomb-raider-2013','batman-dx11') {
            throw 'PreserveSourceSize requires a new forced-borderless DXGI bridge session.'
        }
        $source.SourcePreserveSize = 1
    }
    if ($SourceDepthDX9) {
        if ($Native -or $ReShadeOnly -or $Recover -or $Game -notin 'portal2','crysis-dx9','crysis64-dx9','batman-dx9') {
            throw 'SourceDepthDX9 requires a new DX9 source bridge session.'
        }
        $source.SourceDepthDX9 = $SourceDepthDX9
    }
    if ($SourceDepthDX11) {
        if ($Native -or $ReShadeOnly -or $Recover -or $Game -notin 'tomb-raider-2013','batman-dx11') {
            throw 'SourceDepthDX11 requires a new DX11 source bridge session.'
        }
        $source.SourceDepthDX11 = $SourceDepthDX11
    }
    if ($SourceDepthDX10 -or $DevDepthDX10) {
        if ($Native -or $ReShadeOnly -or $Recover -or $Game -notin 'just-cause-2','crysis-dx10','crysis64-dx10') {
            throw 'DX10 depth needs a new DX10 source bridge session.'
        }
        if ($DevDepthDX10 -and !$DevControl) { throw 'DevDepthDX10 requires the DEV front end.' }
        if ($SourceDepthDX10) { $source.SourceDepthDX10 = $SourceDepthDX10 }
        if ($DevDepthDX10) { $source.DevDepthDX10 = 1 }
    }
    if ($DevDepthDX11 -or $DevDepthDX11Gpu) {
        if (!$DevControl -or $Native -or $ReShadeOnly -or $Recover -or $Game -notin 'tomb-raider-2013','batman-dx11') {
            throw 'DevDepthDX11 requires a new DEV DX11 source bridge session.'
        }
        $source.DevDepthDX11 = 1
        if ($DevDepthDX11Gpu) { $source.DevDepthDX11Gpu = 1 }
    }
    if (($SourceWindowed -or $SourceBorderless -or $SourceSyncInterval -ge 0) -and
        ($Native -or $ReShadeOnly -or $Game -eq 'portal2-vulkan')) {
        throw 'SourceWindowed, SourceBorderless and SourceSyncInterval require the Direct3D bridge.'
    }
    if ($SourceMaxFrameLatency -and ($Native -or $ReShadeOnly -or $Game -notin 'just-cause-2','crysis-dx10','crysis64-dx10','tomb-raider-2013','batman-dx11')) {
        throw 'SourceMaxFrameLatency requires the DX10 or DX11 bridge.'
    }
    $request = @{ launch=$launch; source=$source }
    if ($FullscreenMode) {
        if ($Native -or $ReShadeOnly) { throw 'FullscreenMode requires a bridge front end.' }
        if ($SourceWindowed -or $SourceBorderless) { throw 'Choose FullscreenMode or legacy source window switches.' }
        $request.NRFullscreenMode = [int]($FullscreenMode -eq 'Borderless')
    }
    if (!$Native -and !$ReShadeOnly) {
        $source.SourceMaxFrameLatency = $SourceMaxFrameLatency
        if (!$FullscreenMode) { $source.SourceWindowed = [int]($SourceWindowed -or $SourceBorderless) }
        if ($SourceBorderless) { $source.SourceBorderless = 1 }
        if ($SourceSyncInterval -ge 0) { $source.SourceSyncInterval = $SourceSyncInterval }
    }
    return $request
}

function New-BridgePayload([string]$Directory, [string]$Build, [hashtable]$DisplayRequest, [hashtable]$Installed = $null) {
    $bits = if ($Game -like 'crysis64-*') { 64 } else { 32 }
    $official = $false
    $base = @('[GENERAL]', 'NoReloadOnInit=1', 'PerformanceMode=1', '[OVERLAY]', 'ShowFPS=0',
              'ShowClock=0', 'ShowFrameTime=0', 'ShowSplash=0', 'TutorialProgress=4')
    $inputs = [ordered]@{ runId=$global:NexusTestOutputs[$Directory].runId; game=$Game; candidate=$Build
        sourceBits=$bits; portalBinProxy=($Game -eq 'portal2' -and -not $PortalExeProxy)
        control='bridge'; displayRequest=$DisplayRequest; sha256=[ordered]@{} }
    if ($Native -and ($BridgeSupport -or $ReShadePackageDirectory -or $ReShade32PackageDirectory)) {
        throw 'A native control cannot select a ReShade package.'
    }
    if ($ReShade32PackageDirectory -and $bits -ne 32) { throw 'A Win32 host requires a Win32 proxy or layer.' }
    if ($ReShadePackageDirectory -and $ReShadeOnly -and $bits -eq 32) {
        throw 'A Win32 ReShade-only run uses -ReShade32PackageDirectory.'
    }
    if (-not $Native) {
        $depot = if ($ReShadeBridgeDirectory) { [IO.Path]::GetFullPath($ReShadeBridgeDirectory, $project) }
                 elseif ($BridgeSupport) { Join-Path $project '.local/reshade-bridge' }
                 else { Join-Path $project '.local/reshade-package' }
        $stage = if ($ReShadePackageDirectory) { [IO.Path]::GetFullPath($ReShadePackageDirectory, $project) }
                 else { Join-Path $depot 'stage' }
        $stage32 = if ($ReShade32PackageDirectory) { [IO.Path]::GetFullPath($ReShade32PackageDirectory, $project) }
                   else { Join-Path $depot 'stage32' }
        $official = $ReShadeBridgeDirectory -and (Test-OfficialReShadeLayout $depot)
        if ($official) {
            $stage = $stage32 = $depot
            $inputs.hosts = Get-OfficialReShadeInput $depot
            $inputs.official = $true
            foreach ($image in $inputs.hosts.Values) { $image.sha256 = $image.dllSha256 }
        } else {
            $inputs.hosts = [ordered]@{}
            if (-not $ReShadeOnly -or $bits -eq 64) { $inputs.hosts.x64 = Get-VerifiedBridgeHost $stage 'x64' }
            if ($bits -eq 32) { $inputs.hosts.x86 = Get-VerifiedBridgeHost $stage32 'x86' }
        }
        $inputs.requireBridgeSupport = [bool]$BridgeSupport -and !$official
        $inputs.sourceStage = if ($bits -eq 32) { $stage32 } else { $stage }
        $inputs.proxySha256 = if ($bits -eq 32) { $inputs.hosts.x86.sha256 } else { $inputs.hosts.x64.sha256 }
        if (-not $ReShadeOnly) { $inputs.carrierStage = $stage }
    }
    $inputFile = Join-Path $Directory 'bridge-inputs.json'
    if ($Native -or $ReShadeOnly) {
        $inputs.control = if ($Native) { 'native' } else { 'reshade-only' }
        if ($ReShadeOnly) {
            $ini = Join-Path $Directory 'ReShade.ini'
            $base | Set-Content -LiteralPath $ini -Encoding ascii
            $inputs.sha256['ReShade.ini'] = (Get-FileHash -LiteralPath $ini).Hash
        }
        $inputs | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $inputFile -Encoding utf8NoBOM
        return
    }
    $frontend = if ($bits -eq 32) { 'renodx-dlss5-bridge.addon32' } else { 'renodx-dlss5-bridge.addon64' }
    $receipt = Get-Content -LiteralPath (Join-Path $Build 'bridge/bridge-build.json') -Raw | ConvertFrom-Json
    $version = (Get-Item -LiteralPath (Join-Path $Build 'renodx-dlss5.addon64')).VersionInfo.ProductVersion
    if ($receipt.schema -cne 'nr-nexus-bridge-build/1' -or $receipt.configuration -cne 'Release' -or
        $receipt.devControl -isnot [bool] -or $receipt.devControl -ne $DevControl.IsPresent -or
        $receipt.version -cne $version -or $receipt.commit -cnotmatch '^[0-9a-f]{40}$') {
        throw 'Bridge and backend must use matching Release builds.'
    }
    $carrier = Join-Path $Directory 'NR-Nexus-Carrier'
    $paths = [ordered]@{
        $frontend = Join-Path $Build "bridge/$frontend"
        'NR-Nexus-Carrier/nexus-carrier.exe' = Join-Path $Build 'bridge/nexus-carrier.exe'
        'NR-Nexus-Carrier/dxgi.dll' = Join-Path $stage $(if ($official) { $inputs.hosts.x64.dll } else { 'dxgi.dll' })
        'NR-Nexus-Carrier/renodx-dlss5.addon64' = Join-Path $Build 'renodx-dlss5.addon64'
    }
    $dx10 = $null
    $wsi = $early = $null
    if ($official -and $Game -in 'just-cause-2','crysis-dx10','crysis64-dx10') {
        $dx10 = Get-TestBridgeSourceComponent $Build $bits DX10 -DevControl $DevControl.IsPresent
        $paths[$dx10.dll] = Join-Path $Build "bridge/$($dx10.relative)"
        $inputs.dx10 = $dx10
    }
    if ($Game -eq 'portal2-vulkan') {
        if ($official) {
            $paths['layer/ReShade32.dll'] = Join-Path $stage32 $inputs.hosts.x86.dll
            $paths['layer/ReShade32.json'] = Join-Path $stage32 $inputs.hosts.x86.manifest
            $wsi = Get-TestBridgeSourceComponent $Build 32 VulkanWSI -DevControl $DevControl.IsPresent -Offline:$Preflight
            $inputs.vulkan_wsi = $wsi
            foreach ($name in $wsi.dll, $wsi.manifest) {
                $relative = "$($wsi.directory)/$name"
                $paths[$relative] = Join-Path $Build "bridge/$relative"
            }
        } else {
            $paths['layer/ReShade32.dll'] = Join-Path $stage32 'dxgi.dll'
            $paths['layer/ReShade32.json'] = Join-Path $stage32 'Vulkan/ReShade32.json'
        }
    }
    if ($official -and $Game -in 'portal2','portal2-vulkan' -and
        $DisplayRequest.ContainsKey('NRFullscreenMode') -and $DisplayRequest.NRFullscreenMode -eq 1) {
        # Source requests its display mode before AddonInit on both D3D9 and DXVK.
        $early = Get-TestBridgeSourceComponent $Build 32 WGL -DevControl $DevControl.IsPresent
        if ($wsi -and $early.receiptSha256 -cne $wsi.receiptSha256) { throw 'Bridge build changed during Vulkan setup.' }
        $inputs.wgl_component = $early
        $paths[$early.dll] = Join-Path $Build "bridge/$($early.relative)"
    }
    foreach ($item in Get-ChildItem -LiteralPath (Join-Path $Build 'NR-Nexus') -File -Recurse) {
        if ($item.Extension -notin '.dll','.exe','.dxil','.fatbin','.onnx','.bin','.dat','.json') { continue }
        $relative = [IO.Path]::GetRelativePath($Build, $item.FullName).Replace('\','/')
        $paths['NR-Nexus-Carrier/' + $relative] = $item.FullName
    }
    Add-BridgeRuntimeInputs $paths
    $runtimeKey = 'NR-Nexus-Carrier/NR-Nexus/nvngx_dlssnr.dll'
    $runtimeLock = Get-Content -LiteralPath (Join-Path $project 'host/dlssnr-runtime-lock.json') -Raw | ConvertFrom-Json
    if ($Installed) {
        if (!$official -or $DevControl) { throw 'Service verification requires the two official hosts and a release package.' }
        $inputs.installedLayout = $Installed.identity
        $inputs.sha256 = $Installed.hashes
        if ($Game -eq 'portal2') { $paths['bin/d3d9.dll'] = Join-Path $stage32 $inputs.hosts.x86.dll }
    }
    $hashes = $inputs.sha256
    foreach ($entry in $paths.GetEnumerator()) {
        if ($Installed) {
            $relative = Resolve-InstalledBridgePath $entry.Key
            # The Full package replaces the development NR runtime with the locked one.
            $expected = if ($relative -ceq $runtimeKey) { $runtimeLock.dll.sha256 }
                        else { (Get-FileHash -LiteralPath $entry.Value).Hash }
            if ($hashes[$relative] -ine $expected) { throw "Service output differs from release input: $relative" }
            continue
        }
        $dest = Join-Path $Directory $entry.Key
        Add-TestReadOnlyInputLink $Directory $entry.Value $dest
        $hashes[$entry.Key] = (Get-FileHash -LiteralPath $dest).Hash
    }
    $runtimeSource = 'candidate'
    if ($Installed) {
        if ($hashes[$runtimeKey] -ine $runtimeLock.dll.sha256) { throw 'Expected the locked Full package NR runtime.' }
        $runtimeSource = 'installed-package'
    } elseif (-not $hashes.Contains($runtimeKey)) {
        $depot = Get-TestSharedNgxDepot
        if (-not $depot) { throw 'Missing NR runtime. Set NR_NEXUS_NGX_RUNTIME_DIR to the shared test depot.' }
        $dest = Join-Path $Directory $runtimeKey
        Add-TestReadOnlyInputLink $Directory (Join-Path $depot 'nvngx_dlssnr.dll') $dest -SharedFixtureRoot $depot
        $hashes[$runtimeKey] = (Get-FileHash -LiteralPath $dest).Hash
        $runtimeSource = 'shared-test-depot'
    }
    $runtime = [ordered]@{ source=$runtimeSource; sha256=$hashes[$runtimeKey]
        version=(Get-Item -LiteralPath (Join-Path $Directory $runtimeKey)).VersionInfo.FileVersion
        releaseSha256=$runtimeLock.dll.sha256; matchesRelease=($hashes[$runtimeKey] -eq $runtimeLock.dll.sha256) }
    Register-TestFixtureExecutable $Directory (Join-Path $carrier 'nexus-carrier.exe')
    foreach ($key in $frontend,'NR-Nexus-Carrier/nexus-carrier.exe') {
        $file = @($receipt.files | Where-Object name -CEQ ([IO.Path]::GetFileName($key)))
        if ($file.Count -ne 1 -or $file[0].sha256 -ine $hashes[$key]) { throw "Bridge receipt mismatch for $key" }
    }
    if ($inputs.hosts.x64.sha256 -ne $hashes['NR-Nexus-Carrier/dxgi.dll']) { throw 'Carrier proxy changed during setup.' }
    if ($dx10 -and $hashes[$dx10.dll] -cne $dx10.files[$dx10.relative]) {
        throw 'DX10 adapter changed during setup.'
    }
    foreach ($component in $wsi, $early) {
        if (!$component) { continue }
        foreach ($entry in $component.files.GetEnumerator()) {
            $target = if ($entry.Key -ceq 'nexus-carrier.exe') { 'NR-Nexus-Carrier/nexus-carrier.exe' } else { $entry.Key }
            if ($Installed) { $target = Resolve-InstalledBridgePath $target }
            if ($hashes[$target] -cne $entry.Value) { throw "Portal Bridge input changed during setup: $target" }
        }
    }
    if ($Game -eq 'portal2-vulkan') {
        if ($official) {
            $manifestHash = $inputs.hosts.x86.manifestSha256
        } else {
            $source = Get-Content -LiteralPath (Join-Path $stage32 'SOURCE.json') -Raw | ConvertFrom-Json
            $manifestHash = $source.vulkanManifest.sha256
        }
        $layer = if ($Installed) { 'NR-Nexus-Carrier/Vulkan' } else { 'layer' }
        if ($hashes["$layer/ReShade32.dll"] -ne $inputs.proxySha256 -or
            $hashes["$layer/ReShade32.json"] -ne $manifestHash) {
            throw 'Private ReShade Vulkan layer differs from the x86 build receipt.'
        }
    }

    $inputs.commit = $receipt.commit
    $inputs.version = $version
    $inputs.devControl = [bool]$DevControl
    $inputs.nrRuntime = $runtime
    if ($Installed) {
        # Both INIs are part of the service output. Leave their bytes intact.
        $inputs | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $inputFile -Encoding utf8NoBOM
        return
    }
    $front = $base + @('[NR-Nexus-Bridge]', 'Enabled=1', "UpgradeD3D9=$([int]$UpgradeD3D9.IsPresent)")
    foreach ($setting in $DisplayRequest.source.GetEnumerator()) { $front += "$($setting.Key)=$($setting.Value)" }
    if ($DisplayRequest.ContainsKey('NRFullscreenMode')) {
        $front += @('[RenoDX.DLSS5]', "NRFullscreenMode=$($DisplayRequest.NRFullscreenMode)")
    }
    if ($dx10) {
        # ReShade resolves PROXY relative to the redirected base. The game
        # directory only needs its ordinary official proxy and redirect.
        $front += @('[PROXY]','EnableProxyLibrary=1',"ProxyLibrary=$($dx10.dll)")
    }
    if ($early) {
        # Use the redirected source base only. Neither Portal renderer needs a GL proxy.
        $front += @('[ADDON]',"LoadFromDllMain=$($early.dll)")
    }
    $front | Set-Content -LiteralPath (Join-Path $Directory 'ReShade.ini') -Encoding ascii
    # Only import numeric Nexus settings. Do not inherit external presets, add-ons,
    # BasePath, cache paths or output locations from a supplied ReShade.ini.
    $config = [ordered]@{ NeuralUplift=0; NRHookPoint=2; NRPasses=1; EnableHooks=1 }
    if ($CarrierIni) {
        $template = [IO.Path]::GetFullPath($CarrierIni, $project)
        Assert-TestArtifactPath $template
        $section = ''
        $found = $false
        foreach ($line in Get-Content -LiteralPath $template) {
            if ($line -match '^\s*\[([^\]]+)\]\s*$') { $section = $Matches[1]; continue }
            if ($section -ine 'RenoDX.DLSS5' -or $line -match '^\s*(;|#|$)') { continue }
            if ($line -notmatch '^\s*([A-Za-z0-9_]+)\s*=\s*(.+?)\s*$') { throw 'Malformed Carrier setting.' }
            $config[$Matches[1]] = $Matches[2]
            $found = $true
        }
        if (-not $found) { throw 'The supplied INI has no [RenoDX.DLSS5] settings.' }
    }
    foreach ($key in $Settings.Keys) { $config[[string]$key] = $Settings[$key] }
    $lines = foreach ($entry in $config.GetEnumerator()) {
        if ($entry.Key -notmatch '\A[A-Za-z0-9_]+\z' -or
            [string]$entry.Value -notmatch '\A[+-]?(?:\d+\.?\d*|\.\d+)(?:[eE][+-]?\d+)?\z') {
            throw "Expected a numeric Nexus setting for $($entry.Key)."
        }
        "$($entry.Key)=$($entry.Value)"
    }
    $ini = $base + @('[RenoDX.DLSS5.Update]', 'AutoCheck=0', '[RenoDX.DLSS5]') + $lines
    if ($DevControl) { $ini += @('[NR-Nexus-Bridge]', 'Statistics=1') }
    $ini | Set-Content -LiteralPath (Join-Path $carrier 'ReShade.ini') -Encoding ascii
    foreach ($key in 'ReShade.ini','NR-Nexus-Carrier/ReShade.ini') {
        $hashes[$key] = (Get-FileHash -LiteralPath (Join-Path $Directory $key)).Hash
    }
    $inputs | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $inputFile -Encoding utf8NoBOM
}

function Write-BridgeHotSettings([string]$Directory) {
    # CaptureSeconds is the protected hold budget. The measured interval is
    # always ten seconds, including any runtime transitions in the schedule.
    $capture = Join-Path $project 'tools/game-test/carrier_capture.py'
    if (!$DevControl -or $Native -or $ReShadeOnly -or $RhiServicePlan -or $Recover -or
        $CaptureSeconds -lt 30 -or !$CaptureScript -or
        (Resolve-Path -LiteralPath $CaptureScript).Path -ine $capture) {
        throw 'HotSettings requires a new temporary DEV Carrier and a timed carrier_capture.py run.'
    }
    . (Join-Path $project 'tools/game-test/resolve-python.ps1')
    $previous = @($env:TEMP, $env:TMP, $env:TMPDIR)
    try {
        $env:TEMP = $env:TMP = $env:TMPDIR = $Directory
        $interpreter = Resolve-NrNexusPython -RequestedPath $Python -RepositoryRoot $project
        $changes = @(foreach ($change in $HotSettings) { "--hot-setting=$change" })
        & $interpreter -B $capture --validate-hot-settings --seconds 10 @changes
        if ($LASTEXITCODE) { throw 'Invalid protected DEV hot setting schedule.' }
    } finally {
        $env:TEMP, $env:TMP, $env:TMPDIR = $previous
    }
    $plan = [ordered]@{schema='nr-nexus-bridge-hot/1'; seconds=10; hot_settings=$HotSettings}
    $bytes = [Text.Encoding]::UTF8.GetBytes(($plan | ConvertTo-Json -Compress))
    $path = Join-Path $Directory 'bridge-hot-settings.json'
    $file = [IO.File]::Open($path, 'CreateNew', 'Write', 'None')
    try { $file.Write($bytes) } finally { $file.Dispose() }
    [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($bytes))
}

function Invoke-WithBridgeHotHash([string]$HotHash, [scriptblock]$Action) {
    $previous = Get-Item -LiteralPath 'Env:NR_NEXUS_BRIDGE_HOT_SHA256' -ErrorAction SilentlyContinue
    try {
        # PowerShell 7.5+ passes an empty string to the child as a present
        # variable, which the collector treats as an attempted hot capture.
        if ($HotHash) {
            $env:NR_NEXUS_BRIDGE_HOT_SHA256 = $HotHash
        } else {
            $env:NR_NEXUS_BRIDGE_HOT_SHA256 = $null
        }
        & $Action
    } finally {
        if ($null -eq $previous) {
            $env:NR_NEXUS_BRIDGE_HOT_SHA256 = $null
        } else {
            $env:NR_NEXUS_BRIDGE_HOT_SHA256 = $previous.Value
        }
    }
}

function Invoke-BridgeCaptureAnalysis([string]$Directory, [int]$RunnerCode) {
    . (Join-Path $PSScriptRoot 'resolve-python.ps1')
    $previous = @($env:TEMP, $env:TMP, $env:TMPDIR)
    try {
        $env:TEMP = $env:TMP = $env:TMPDIR = $Directory
        $interpreter = Resolve-NrNexusPython -RequestedPath $Python -RepositoryRoot $project
        & $interpreter -B (Join-Path $PSScriptRoot 'bridge_deploy.py') --summarize $Directory --runner-exit-code $RunnerCode
        if ($LASTEXITCODE -ne 0) {
            throw "Carrier capture or protected game run failed. See $Directory/bridge-analysis.json and game-test/."
        }
    } finally {
        $env:TEMP, $env:TMP, $env:TMPDIR = $previous
    }
}

$Game = $Game.ToLowerInvariant()
Assert-BridgeCaptureBudget
if ($ReShadeBridgeDirectory) {
    if ($ReShadePackageDirectory -or $ReShade32PackageDirectory) {
        throw 'Choose ReShadeBridgeDirectory or individual ReShade package directories.'
    }
    $BridgeSupport = $true
}
$directory = [IO.Path]::TrimEndingDirectorySeparator([IO.Path]::GetFullPath($BridgeRoot, $project))
if ([IO.Path]::GetPathRoot($directory) -ine 'D:\' -or
    -not $directory.StartsWith((Join-Path $project 'tmp') + '\', [StringComparison]::OrdinalIgnoreCase) -or
    $directory -match '[,;\r\n]') { throw 'Use a new bridge directory under project tmp/ on D:.' }
Assert-TestArtifactPath $directory
$displayRequest = Get-BridgeDisplayRequest
if ($RhiServicePlan -and ($Game -notin 'portal2','portal2-vulkan' -or $Scene -ne 'laser-intro' -or $Recover -or $DevControl -or
    $Native -or $ReShadeOnly -or $PortalExeProxy -or $PortalNoMSAA -or $SourceDepthDX9 -or !$ReShadeBridgeDirectory -or $Settings.Count -or
    $CarrierIni -or $FullscreenMode -ne 'Borderless' -or !$Fullscreen -or $Width -ne 3840 -or $Height -ne 2160 -or
    $SourceSyncInterval -ge 0 -or $UpgradeD3D9.IsPresent -ne ($Game -eq 'portal2'))) {
    throw 'Supply a dedicated official release Source session with matching launch parameters and no settings overrides.'
}
if ($UpgradeD3D9 -and $Game -notin 'portal2','crysis-dx9','crysis64-dx9','batman-dx9') { throw 'UpgradeD3D9 requires a DX9 profile.' }
if ($PortalExeProxy -and $Game -ne 'portal2') { throw 'PortalExeProxy requires the Portal 2 profile.' }
if (($Native -and $ReShadeOnly) -or (($Native -or $ReShadeOnly) -and
    ($Game -eq 'portal2-vulkan' -or $UpgradeD3D9 -or $Settings.Count -or $CarrierIni))) {
    throw 'Select a single non-Vulkan control without bridge or Carrier settings.'
}
$markerPath = Join-Path $directory 'artifact-lifecycle.json'
$journal = Join-Path $directory 'bridge-deployment.json'
$options = @{ Game=$Game; BridgeRoot=$directory; Carrier=$true; OutputRoot=(Join-Path $directory 'game-test') }
if ($CrysisWin8Compatibility) {
    if ($CrysisCompatibility) { throw 'Choose only one Crysis compatibility setting.' }
    $CrysisCompatibility = 'WIN8RTM'
}
if ($CrysisCompatibility) {
    if ($Recover -or $Game -notin 'crysis-dx9','crysis-dx10','crysis64-dx9','crysis64-dx10') {
        throw 'CrysisCompatibility requires a new Crysis launch.'
    }
    if ($env:__COMPAT_LAYER) { throw 'Cannot replace an existing __COMPAT_LAYER.' }
    $options.CrysisCompatibility = $CrysisCompatibility
}
if ($Jc2SizeSyntax) {
    if ($Recover -or $Game -ne 'just-cause-2' -or !$Width -or !$Height -or !($Windowed -or $Fullscreen -or $Borderless)) {
        throw 'Jc2SizeSyntax requires a new JC2 launch with a display mode, width and height.'
    }
    $options.Jc2SizeSyntax = $Jc2SizeSyntax
}
if ($Jc2LongExit) {
    if ($Recover -or $Game -ne 'just-cause-2' -or !$HdrRegionDll -or !$CaptureScript -or !$CaptureSeconds) {
        throw 'Jc2LongExit requires a new JC2 launch with HdrRegionDll, CaptureScript and CaptureSeconds.'
    }
    $options.Jc2LongExit = $true
}
if ($PSBoundParameters.ContainsKey('TestAffinityMask')) {
    if ($Recover -or $Game -notin 'just-cause-2','crysis-dx9','crysis-dx10','crysis64-dx9','crysis64-dx10') {
        throw 'TestAffinityMask is only for new JC2 or Crysis launches.'
    }
    $mask = if ($TestAffinityMask -match '^0x') { [Convert]::ToUInt32($TestAffinityMask, 16) }
        else { [Convert]::ToUInt32($TestAffinityMask, 10) }
    if (!$mask) { throw 'TestAffinityMask must be nonzero.' }
    if (!$Native -and !$ReShadeOnly) { Write-Warning 'A Carrier spawned by this game may inherit the same CPU mask.' }
    $options.TestAffinityMask = "$mask"
}
if ($Python) { $options.Python = $Python }
if ($Recover) {
    if ($HotSettings.Count) { throw 'Recovery cannot request hot settings.' }
    if ($Preflight) { throw 'Preflight cannot restore a previous deployment.' }
    Assert-TestArtifactPath $markerPath
    $state = Get-Content -LiteralPath $markerPath -Raw | ConvertFrom-Json -AsHashtable
    if ($state.schema -cne 'nr-nexus-test-output/1' -or $state.entry -ine $PSCommandPath -or
        $state.status -cne 'Running' -or (Test-TestOutputOwnerActive $state.ownerPid $state $directory) -or
        @($state.disposables | Where-Object kind -NE 'read-only-input-link').Count) {
        throw 'Expected an interrupted bridge run with no living owner or Carrier.'
    }
    & (Join-Path $PSScriptRoot 'run-steam-game.ps1') @options -RecoverBridge
    if ($LASTEXITCODE -ne 0) { throw 'Recovery failed. Preserve the deployment directory.' }
    # Reclaim only this interrupted run's hard links, never another test tree.
    if (-not $state.keepRawArtifacts) { Remove-TestRegisteredDisposables $directory $state }
    $state.status = 'Failed'
    $state.finishedUtc = [DateTime]::UtcNow.ToString('o')
    $state | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $markerPath -Encoding utf8NoBOM
    return
}
$service = $null
if ($RhiServicePlan) {
    . (Join-Path $PSScriptRoot 'bridge_service.ps1')
    $service = Open-InstalledSourceFixture $directory $RhiServicePlan $Game
    try { $directory = Initialize-TestOutput $directory -PreparedOutput }
    catch { $service.lock.Dispose(); throw }
} else {
    # Claim the final directory atomically. Never join another invocation's empty fixture.
    [void](New-Item -ItemType Directory -Path $directory -ErrorAction Stop)
    $directory = Initialize-TestOutput $directory
}
$outcome = 'Failed'
try {
    $build = Join-Path $project $(if ($DevControl) { 'build/dev-control/Release' } else { 'build/Release' })
    if ($CandidateDirectory) {
        $build = [IO.Path]::GetFullPath($CandidateDirectory, $project)
        if ([IO.Path]::GetRelativePath($project, $build) -notmatch '^tmp[\\/]' -or
                 !(Test-Path -LiteralPath $build -PathType Container)) {
            throw 'An explicit candidate must be an existing frozen test candidate below project tmp/.'
        }
        Assert-TestArtifactPath (Join-Path $build 'bridge/bridge-build.json')
    }
    $hotHash = if ($HotSettings.Count) { Write-BridgeHotSettings $directory }
    New-BridgePayload $directory $build $displayRequest $service
    $options.Scene = $Scene
    $options += $displayRequest.launch
    if ($CompleteBenchmark) { $options.CompleteBenchmark = $true }
    if ($CrysisFloatExceptionsOff) { $options.CrysisFloatExceptionsOff = $true }
    if ($CaptureScript) { $options.CaptureScript = $CaptureScript }
    if ($HdrRegionDll) { $options.HdrRegionDll = $HdrRegionDll }
    if ($CaptureSeconds) { $options.CaptureSeconds = $CaptureSeconds }
    $runnerCode = -1
    try {
        Invoke-WithBridgeHotHash $hotHash {
            & (Join-Path $PSScriptRoot 'run-steam-game.ps1') @options -CandidateDirectory $build -Preflight:$Preflight
        }
        $runnerCode = $LASTEXITCODE
    } finally {
        # Capture completion can precede a failed shutdown. Reduce any completed
        # measurements after the protected runner returns, keeping the exit status.
        if (-not $Preflight -and $CaptureScript -and (Test-Path -LiteralPath $journal -PathType Leaf)) {
            $captures = Join-Path $options.OutputRoot '*/carrier-capture/capture.json'
            if ([IO.Path]::GetFileName($CaptureScript) -ieq 'carrier_capture.py' -or (Test-Path -Path $captures)) {
                Invoke-BridgeCaptureAnalysis $directory $runnerCode
            }
        }
    }
    if ($runnerCode -ne 0) { throw "Steam bridge validation failed in $directory" }
    if (-not $Preflight -and -not (Test-Path -LiteralPath $journal -PathType Leaf)) {
        throw 'Missing deployment and restoration receipt.'
    }
    $outcome = 'Passed'
} finally {
    try {
        if ((Test-Path -LiteralPath $journal) -and
            (Get-Content -LiteralPath $journal -Raw | ConvertFrom-Json).phase -cne 'restored') {
            throw "Restoration pending. Preserve $directory and use -Recover after both processes exit."
        }
        Complete-TestOutput $directory -Outcome $outcome
        Write-Host "Bridge $outcome at $directory"
    } finally {
        if ($service) { $service.lock.Dispose() }
    }
}
