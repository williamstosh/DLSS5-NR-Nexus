[CmdletBinding()]
param(
    [string]$BinaryPath = (Join-Path $PSScriptRoot '../build/Release/renodx-dlss5.addon64'),
    [string]$HostRoot = (Join-Path $PSScriptRoot '../.local/renodx'),
    [string]$ReShadePackageDirectory = (Join-Path $PSScriptRoot '../.local/reshade-package/stage'),
    [string]$OutputDirectory = (Join-Path $PSScriptRoot ('../tmp/package-tests-' + [guid]::NewGuid().ToString('N'))),
    [string]$XeFgTensorDirectory = '.local/xefg-tensor',
    [string]$XeFgStreamlineDirectory = '.local/xefg-streamline',
    [string]$DlssNrArchivePath = (Join-Path $PSScriptRoot '../tmp/release-package/dlssnr-runtime.zip'),
    [switch]$RhiCore,
    [ValidateNotNullOrEmpty()][string]$NvidiaVfgWheelPath
)

$ErrorActionPreference = 'Stop'
& (Join-Path $PSScriptRoot 'test-package-identity.ps1')
$taskRoot = Split-Path -Parent $PSScriptRoot
$taskPackage = Join-Path $taskRoot 'tools/package.ps1'
$taskBinary = (Resolve-Path -LiteralPath $BinaryPath).Path
$taskHost = (Resolve-Path -LiteralPath $HostRoot).Path
$taskVersion = & (Join-Path $taskRoot 'tools/check-version.ps1') -BinaryPath $taskBinary
$taskTemporalLock = Get-Content -LiteralPath (Join-Path $taskRoot 'host/temporal-lock.json') -Raw | ConvertFrom-Json
$taskTemporalRuntimes = @($taskTemporalLock.redistributables) + @($taskTemporalLock.inference_runtime.runtime_files)
$taskReShadeNotices = Get-Content -LiteralPath (Join-Path $taskRoot 'host/reshade-notices.lock.json') -Raw | ConvertFrom-Json
$taskCompanionName = 'NR-Nexus/nexus-temporal.dll'
$taskCompanionPath = Join-Path (Split-Path $taskBinary -Parent) $taskCompanionName
$taskMonitorLock = Get-Content -LiteralPath (Join-Path $taskRoot 'tools/presentmon/upstream.lock.json') -Raw | ConvertFrom-Json
$taskMonitorExe = 'NR-Nexus/monitor/nexus-presentmon.exe'
$taskMonitorLicense = 'NR-Nexus/monitor/LICENSE-PresentMon.txt'
$taskMonitorProviderLock = Get-Content -LiteralPath (Join-Path $taskRoot 'tools/presentmon/provider-sources.json') -Raw | ConvertFrom-Json
$taskMonitorProviderLicenses = @{}
foreach ($entry in $taskMonitorProviderLock.files | Where-Object { $_.path -match '^vendor/([^/]+)/LICENSE$' }) {
    $name = 'NR-Nexus/monitor/licenses/' + $entry.path.Split('/')[1].ToUpperInvariant() + '.txt'
    $taskMonitorProviderLicenses[$name] = $entry.sha256
}
$taskDatabasePaths = @(Get-Content -LiteralPath (Join-Path $taskRoot 'tools/scene-database-files.txt') |
    ForEach-Object { "NR-Nexus/Database/$_" })
$taskFrayxelLock = Get-Content -LiteralPath (Join-Path $taskRoot 'host/frayxel-lock.json') -Raw | ConvertFrom-Json
$taskFrayxelDll = 'NR-Nexus/frayxel/frayxel_d3d12.dll'
. (Join-Path $taskRoot 'tools/frayxel-build-identity.ps1')
$taskFrayxelReceipt = 'frayxel-build.json'
$taskFrayxelIdentity = Read-FrayxelBuildIdentity $taskRoot (Join-Path (Split-Path -Parent $taskBinary) $taskFrayxelDll) (Join-Path (Split-Path -Parent $taskBinary) $taskFrayxelReceipt)
$taskFrayxelLicense = 'NR-Nexus/frayxel/LICENSE'
. (Join-Path $taskRoot 'tools/vfg-portable-package.ps1')
$taskVfgWorker = Read-VfgPortableBuildIdentity $taskRoot (Split-Path -Parent $taskBinary)
$taskVfgWorkerPaths = @($taskVfgWorker.files | ForEach-Object { "NR-Nexus/vfg-portable/$($_.path)" })
$taskMonitorExePath = Join-Path (Split-Path $taskBinary -Parent) $taskMonitorExe
# 仅在新项目的隔离输出下生成测试夹具；不替换真实输入或安装环境。
. (Join-Path $PSScriptRoot 'test-support.ps1')
$taskOutput = Initialize-TestOutput $OutputDirectory
$taskPassed = 0

function Assert-Test {
    param([bool]$Condition, [string]$Message)
    if (-not $Condition) { throw $Message }
}

function Assert-PackageRejected {
    param([hashtable]$Arguments, [string]$MessagePattern)
    $rejected = $false
    try { & $taskPackage @Arguments | Out-Null }
    catch {
        if (($_.Exception.Message + ' ' + $_.FullyQualifiedErrorId) -notmatch $MessagePattern) { throw "Wrong rejection: $($_.Exception.Message)" }
        $rejected = $true
    }
    Assert-Test $rejected "Package was not rejected: $MessagePattern"
    $script:taskPassed++
}

function Read-ZipText([string]$Name) {
    $reader = [IO.StreamReader]::new($taskZip.GetEntry($Name).Open(), [Text.UTF8Encoding]::new($false, $true))
    try { return $reader.ReadToEnd() } finally { $reader.Dispose() }
}

function Assert-DocumentLinks([string]$Name, [string]$Text, [hashtable]$Documents) {
    $chineseStart = $Text.IndexOf('## 简体中文', [StringComparison]::Ordinal)
    $englishStart = $Text.IndexOf('## English', [StringComparison]::Ordinal)
    Assert-Test ([regex]::Matches($Text, '(?m)^## 简体中文\r?$').Count -eq 1 -and
        [regex]::Matches($Text, '(?m)^## English\r?$').Count -eq 1 -and
        $englishStart -lt $chineseStart) "Expected one English section followed by one Chinese section in $Name"
    Assert-Test ($Text.Substring(0, $englishStart).Contains('[English](#english) · [简体中文](#简体中文)')) "Language navigation missing in $Name"
    $englishImages = @()
    $chineseImages = @()
    foreach ($image in [regex]::Matches($Text, '!\[[^\]]*\]\(([^\s)]+)\)')) {
        $imageTarget = $image.Groups[1].Value
        $file = [IO.Path]::GetFileName($imageTarget)
        $chinese = $image.Index -gt $chineseStart
        # Game comparison images are language-neutral; both sections reuse the same asset.
        if ($imageTarget -cmatch '^(?:https://github\.com/williamstosh/RenoDX-DLSSNR-Nexus/blob/[a-f0-9]{40}/)?docs/compare/assets/[a-z0-9/-]+/(?:preview|readme)\.(?:webp|png|jpg)$') {
            if ($chinese) { $chineseImages += $imageTarget } else { $englishImages += $imageTarget }
            continue
        }
        Assert-Test (($file -cmatch '-zh\.webp$') -eq $chinese) "Image language mismatch in ${Name}: $file"
        if ($chinese) { $chineseImages += $file -creplace '-zh\.webp$', '.webp' }
        else { $englishImages += $file }
    }
    Assert-Test ($englishImages.Count -gt 0 -and $englishImages.Count -eq $chineseImages.Count -and
        -not (Compare-Object $englishImages $chineseImages -CaseSensitive)) "Unpaired language images in $Name"
    foreach ($link in [regex]::Matches($Text, '\]\(([^\s)]+)\)')) {
        $target = $link.Groups[1].Value
        if ($target -match '^(?:[a-zA-Z][a-zA-Z0-9+.-]*:|//)') { continue }
        $parts = $target -split '#', 2
        $path = if ($parts[0]) {
            [IO.Path]::GetRelativePath($taskRoot, [IO.Path]::GetFullPath(
                (Join-Path (Split-Path (Join-Path $taskRoot $Name) -Parent) $parts[0]))) -replace '\\', '/'
        } else { $Name }
        $exists = Test-Path -LiteralPath (Join-Path $taskRoot $path)
        Assert-Test $exists "Broken relative link in ${Name}: $target"
        if ($parts.Count -ne 2 -or -not $parts[1]) { continue }
        if (-not $Documents.ContainsKey($path)) {
            $Documents[$path] = [IO.File]::ReadAllText((Join-Path $taskRoot $path), [Text.UTF8Encoding]::new($false, $true))
        }
        $anchors = [Collections.Generic.List[string]]::new()
        $duplicates = @{}
        foreach ($heading in [regex]::Matches($Documents[$path], '(?m)^#{1,6}\s+(.+?)\s*#*\r?$')) {
            $slug = $heading.Groups[1].Value.ToLowerInvariant()
            $slug = [regex]::Replace($slug, '\[([^\]]+)\]\([^)]*\)', '$1')
            $slug = [regex]::Replace($slug, '<[^>]+>', '')
            $slug = [regex]::Replace($slug, '[^\p{L}\p{M}\p{N}_\-\s]', '') -replace '\s', '-'
            $base = $slug
            if ($duplicates.ContainsKey($base)) { $duplicates[$base]++; $slug += '-' + $duplicates[$base] }
            else { $duplicates[$base] = 0 }
            $anchors.Add($slug)
        }
        foreach ($anchor in [regex]::Matches($Documents[$path], '<(?:a|h[1-6])\b[^>]*(?:id|name)=["'']([^"'']+)["'']')) {
            $anchors.Add($anchor.Groups[1].Value)
        }
        Assert-Test ($anchors -ccontains [Uri]::UnescapeDataString($parts[1])) "Broken anchor in ${Name}: $target"
    }
}

$taskArguments = @{
    DlssNrArchivePath = (Resolve-Path -LiteralPath $DlssNrArchivePath).Path
    BinaryPath = $taskBinary
    HostRoot = $taskHost
    ReShadePackageDirectory = $ReShadePackageDirectory
    OutputDirectory = (Join-Path $taskOutput 'valid')
    ExpectedTag = $taskVersion.Tag
    XeFgTensorDirectory = $XeFgTensorDirectory
    XeFgStreamlineDirectory = $XeFgStreamlineDirectory
}
$taskTensorLock = Get-Content -Raw -LiteralPath (Join-Path $taskRoot 'host/xefg-tensor-lock.json') | ConvertFrom-Json
$taskStreamlineLock = Get-Content -Raw -LiteralPath (Join-Path $taskRoot 'host/xefg-streamline-lock.json') | ConvertFrom-Json
$taskXeFgExpected = [ordered]@{}
$taskXeFgExpected["NR-Nexus/$($taskTensorLock.fatbin.file)"] = $taskTensorLock.fatbin.sha256
foreach ($taskEntry in $taskStreamlineLock.runtime + $taskStreamlineLock.licenses) {
    $taskXeFgExpected["NR-Nexus/streamline/$([IO.Path]::GetFileName($taskEntry.path))"] = $taskEntry.sha256
}
$taskVfgExpected = [ordered]@{}
$taskVfgLock = $null
if ($PSBoundParameters.ContainsKey('NvidiaVfgWheelPath')) {
    $taskArguments.NvidiaVfgWheelPath = (Resolve-Path -LiteralPath $NvidiaVfgWheelPath).Path
    $taskVfgLock = Get-Content -LiteralPath (Join-Path $taskRoot 'host/nvidia-vfg-lock.json') -Raw | ConvertFrom-Json
    foreach ($taskName in $taskVfgLock.runtime) {
        $taskVfgExpected["NR-Nexus/nvidia-vfg/nvvfx/libs/$taskName"] = "nvvfx/libs/$taskName"
    }
    $taskVfgExpected['NR-Nexus/nvngx_vsr.dll'] = 'nvvfx/libs/nvngx_vsr.dll'
    $taskVfgExpected['NR-Nexus/nvngx_truehdr.dll'] = 'nvvfx/libs/nvngx_truehdr.dll'
    foreach ($taskName in $taskVfgLock.licenses) {
        $taskVfgExpected["NR-Nexus/licenses/temporal/NVIDIA-VFG/$taskName"] = "nvidia_vfx-$($taskVfgLock.wheel.version).dist-info/licenses/packaging/$taskName"
    }
}
if ($RhiCore) { $taskArguments.RhiCore = $true }
$taskResult = & $taskPackage @taskArguments
if ($RhiCore) {
    & (Join-Path $taskRoot 'tools/check-rhi-package.ps1') -ManifestPath $taskResult.RhiAssets.ManifestPath
    $taskManifest = Get-Content -LiteralPath $taskResult.RhiAssets.ManifestPath -Raw | ConvertFrom-Json
    $taskTrueHdr = @($taskManifest.files | Where-Object path -CEQ 'NR-Nexus/nvngx_truehdr.dll')
    Assert-Test ($taskTrueHdr.Count -eq 1 -and -not $taskTrueHdr[0].PSObject.Properties['source'] -and
        $taskTrueHdr[0].sha256 -ceq $taskVfgLock.trueHdr.sha256) 'TrueHDR must ship in Core for existing Maxine caches.'
    $taskMaxine = @($taskManifest.files | Where-Object { $_.PSObject.Properties['source'] -and $_.source -ceq 'maxine' })
    $taskMaxineCache = @('NR-Nexus/nvngx_vsr.dll') + @($taskVfgLock.runtime | ForEach-Object { "NR-Nexus/nvidia-vfg/nvvfx/libs/$_" })
    Assert-Test (-not (Compare-Object $taskMaxineCache @($taskMaxine.path) -CaseSensitive) -and
        $taskManifest.sources.maxine.archiveSha256 -ceq $taskVfgLock.wheel.sha256) 'Maxine cache changed while adding TrueHDR.'
    Assert-Test (-not ($taskManifest.files | Where-Object { $_.destination -clike 'NR-Nexus/licenses/*' -and $_.PSObject.Properties['source'] })) 'RHI license documents must ship in Core.'
    $databaseCore = @($taskManifest.files | Where-Object { $_.path -clike 'NR-Nexus/Database/*' -and -not $_.PSObject.Properties['source'] })
    Assert-Test (-not (Compare-Object $taskDatabasePaths @($databaseCore.path) -CaseSensitive)) 'Scene Feed database and notices must ship in Core.'
    $expectedWorkerCore = @($taskVfgWorkerPaths) + @('NR-Nexus/onnxruntime.dll','NR-Nexus/DirectML.dll')
    $workerCore = @($taskManifest.files | Where-Object { $_.path -cin $expectedWorkerCore -and -not $_.PSObject.Properties['source'] })
    Assert-Test (-not (Compare-Object $expectedWorkerCore @($workerCore.path) -CaseSensitive)) 'VFG worker, corresponding source and shared DirectML/ORT runtimes must travel in RHI Core.'
    $taskPassed++
    Assert-Test (-not $taskResult.LatestCore -and -not $taskResult.LatestCoreError) 'Isolated package touched the fixed local Core directory.'
    & (Join-Path $PSScriptRoot 'run-local-core-tests.ps1') -ManifestPath $taskResult.RhiAssets.ManifestPath -OutputDirectory (Join-Path $taskOutput 'local-core-tests')
    $taskArguments.Remove('RhiCore')
}
Assert-Test ($taskResult.Version -ceq $taskVersion.Version -and $taskResult.Tag -ceq $taskVersion.Tag) 'Package version mismatch.'
Assert-Test ([IO.Path]::GetFileName($taskResult.ArchivePath) -ceq ($taskVersion.ArchiveStem + '-windows-x64.zip')) 'ArchiveStem was not reused.'
$taskZip = [IO.Compression.ZipFile]::OpenRead($taskResult.ArchivePath)
try {
    $taskNames = @($taskZip.Entries | ForEach-Object FullName)
    $taskExpected = @('renodx-dlss5.addon64', 'licenses/LICENSE', 'licenses/THIRD_PARTY_NOTICES.md', 'NR-Nexus-Quick-Start.txt', 'NR-Nexus/VERSION.txt', 'NR-Nexus/nvngx_dlssnr.dll',
        'licenses/RenoDX/LICENSE', 'licenses/RenoDX/NOTICE.txt', 'NR-Nexus/licenses/RenoFX/LICENSE', 'licenses/Detours/LICENSE.md',
        'licenses/ReShade/LICENSE.md', 'licenses/DearImGui/LICENSE.txt', 'licenses/nlohmann-json/LICENSE.MIT',
        'licenses/nlohmann-json/NOTICE.txt', 'licenses/Streamline/license.txt', 'licenses/Streamline/NOTICE.txt',
        'licenses/NVIDIA-DLSS/LICENSE.txt')
    $taskExpected += @($taskMonitorProviderLicenses.Keys)
    $taskExpected += @($taskCompanionName, $taskMonitorExe, $taskMonitorLicense, 'NR-Nexus/DEPENDENCIES.json', 'dxgi.dll', 'reshade-shaders/Shaders/NR Nexus.fx', 'licenses/ReShade/SOURCE.json')
    $taskExpected += $taskDatabasePaths
    $taskExpected += @('mfg-unlocker','visage-dlss','stray-dlss','reno-mfg-unlock' | ForEach-Object { "NR-Nexus/licenses/$_/LICENSE" })
    $taskVulkanEntries = @('Install.cmd','Uninstall.cmd','Manage.ps1','GameFiles.ps1','Layer.ps1','FindLayer.ps1')
    $taskExpected += @('Vulkan/Compatibility.ini')
    $taskExpected += @('Vulkan/ReShade64.json','Vulkan/PAYLOAD.json') + @($taskVulkanEntries | ForEach-Object { "Vulkan/$_" })
    $taskExpected += @($taskReShadeNotices.notices | ForEach-Object { "licenses/ReShade/Runtime/$($_.name)" })
    $taskExpected += @($taskTemporalRuntimes | ForEach-Object package)
    $taskExpected += @($taskTemporalLock.licenses | ForEach-Object package)
    $taskExpected += @($taskFrayxelDll, $taskFrayxelLicense) + $taskVfgWorkerPaths
    $taskExpected += @($taskXeFgExpected.Keys)
    $taskExpected += @($taskVfgExpected.Keys)
    if ($taskVfgLock) { $taskExpected += 'NR-Nexus/licenses/temporal/NVIDIA-VFG/Notice.txt' }
    Assert-Test ($taskNames.Count -eq $taskExpected.Count -and
        -not (Compare-Object $taskExpected $taskNames -CaseSensitive)) 'Complete ZIP whitelist mismatch.'
    Assert-Test ((Read-ZipText 'NR-Nexus/licenses/RenoFX/LICENSE') -ceq [IO.File]::ReadAllText((Join-Path $taskRoot 'third_party/renofx/LICENSE'))) 'RenoFX license differs from the source.'
    $taskEffectText = Read-ZipText 'reshade-shaders/Shaders/NR Nexus.fx'
    Assert-Test ($taskEffectText -ceq [IO.File]::ReadAllText((Join-Path $taskRoot 'distribution/NR Nexus.fx')) -and
        $taskEffectText -cmatch '\btechnique\s+NRNexus_Present\b' -and $taskEffectText -cmatch '\bui_label\s*=\s*"NR Nexus \(Drag to Set NR Position\)"' -and
        $taskEffectText -cmatch '>\s*\{\s*\}\s*$' -and
        $taskEffectText -cnotmatch '(?m)#\s*include|^\s*pass\b') 'Invalid Present NR ordering marker.'
    $taskBinaries = @($taskNames | Where-Object { $_ -match '(?i)\.(addon64|dll|exe|pdb|lib|exp|ini|bin|fatbin|onnx|safetensors)$' })
    $taskExpectedBinaries = @('Vulkan/Compatibility.ini', 'renodx-dlss5.addon64', 'dxgi.dll', 'NR-Nexus/nvngx_dlssnr.dll', $taskCompanionName, $taskMonitorExe) + @($taskTemporalRuntimes | ForEach-Object package)
    $taskExpectedBinaries += @($taskFrayxelDll, 'NR-Nexus/vfg-portable/nexus-vfg-worker.exe')
    $taskExpectedBinaries += @($taskXeFgExpected.Keys | Where-Object { $_ -cmatch '\.(dll|fatbin)$' })
    $taskExpectedBinaries += @($taskVfgExpected.Keys | Where-Object { $_ -clike '*.dll' })
    Assert-Test ($taskBinaries.Count -eq $taskExpectedBinaries.Count -and
        -not (Compare-Object $taskBinaries $taskExpectedBinaries -CaseSensitive)) 'Unexpected binary/config/model in ZIP.'
    $compatibilityStream = $taskZip.GetEntry('Vulkan/Compatibility.ini').Open()
    try {
        Assert-Test ([Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($compatibilityStream)) -ceq
            (Get-FileHash -LiteralPath (Join-Path $taskRoot 'distribution/installer/data/Compatibility.ini')).Hash) 'Vulkan installer compatibility table mismatch.'
    } finally { $compatibilityStream.Dispose() }
    $taskReShadeReceipt = Read-ZipText 'licenses/ReShade/SOURCE.json' | ConvertFrom-Json
    $taskReShadeStream = $taskZip.GetEntry('dxgi.dll').Open()
    try { $taskReShadeHash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($taskReShadeStream)) }
    finally { $taskReShadeStream.Dispose() }
    Assert-Test ($taskReShadeHash -ceq $taskReShadeReceipt.dllSha256 -and
        $taskReShadeHash -ceq (Get-FileHash -LiteralPath (Join-Path $ReShadePackageDirectory 'dxgi.dll')).Hash -and
        $taskReShadeReceipt.fullAddonLevel -eq 2) 'Archived ReShade differs from the verified full add-on source build.'
    foreach ($taskVulkanName in @('ReShade64.json') + $taskVulkanEntries) {
        $taskStream = $taskZip.GetEntry("Vulkan/$taskVulkanName").Open()
        try { $taskHash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($taskStream)) }
        finally { $taskStream.Dispose() }
        $taskExpectedHash = switch ($taskVulkanName) {
            'ReShade64.json' { $taskReShadeNotices.vulkanManifest.sha256 }
            default { (Get-FileHash -LiteralPath (Join-Path $taskRoot "distribution/vulkan/$taskVulkanName")).Hash }
        }
        Assert-Test ($taskHash -ceq $taskExpectedHash) "Unexpected Vulkan payload: $taskVulkanName"
    }
    $taskPayload = @(Read-ZipText 'Vulkan/PAYLOAD.json' | ConvertFrom-Json)
    $taskGamePayloadNames = @($taskNames | Where-Object { $_ -cin 'renodx-dlss5.addon64', 'reshade-shaders/Shaders/NR Nexus.fx' -or $_ -clike 'NR-Nexus/*' })
    Assert-Test ($taskPayload.Count -eq $taskGamePayloadNames.Count -and
        -not (Compare-Object $taskGamePayloadNames @($taskPayload.path) -CaseSensitive)) 'Vulkan game payload whitelist mismatch.'
    foreach ($entry in $taskPayload) {
        $stream = $taskZip.GetEntry($entry.path).Open()
        try { $hash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($stream)) }
        finally { $stream.Dispose() }
        Assert-Test ($hash -ceq $entry.sha256) "Wrong Vulkan game payload hash: $($entry.path)"
        if ($entry.path -cin $taskDatabasePaths) {
            $source = Join-Path $taskRoot ('database/' + $entry.path.Substring('NR-Nexus/Database/'.Length))
            Assert-Test ($hash -ceq (Get-FileHash -LiteralPath $source).Hash) "Scene Feed database input changed: $($entry.path)"
        }
    }
    $taskManifest = Read-ZipText 'Vulkan/ReShade64.json' | ConvertFrom-Json
    Assert-Test ($taskReShadeReceipt.vulkanManifest.sha256 -ceq $taskReShadeNotices.vulkanManifest.sha256 -and
        $taskReShadeReceipt.vulkanManifest.path -ceq 'Vulkan/ReShade64.json' -and
        $taskManifest.layer.name -ceq 'VK_LAYER_reshade' -and
        $taskManifest.layer.library_path -ceq '.\ReShade64.dll') 'Invalid Vulkan layer provenance or relative DLL path.'
    $taskDa2Files = @($taskNames | Where-Object { $_ -match '(?i)\.onnx$|(^|/)onnxruntime_providers_shared\.dll$' })
    Assert-Test ($taskDa2Files.Count -eq 0) 'The ZIP contains a DA2 graph or unnecessary separate ORT provider.'
    foreach ($taskPrivateDll in @('nvngx_dlss.dll', 'nvngx_dlssnr.dll', 'msvcp140.dll', 'msvcp140_1.dll', 'vcruntime140.dll', 'vcruntime140_1.dll', 'WinPixEventRuntime.dll', 'onnxruntime.dll', 'DirectML.dll')) {
        Assert-Test ($taskNames -ccontains "NR-Nexus/$taskPrivateDll" -and $taskNames -notcontains $taskPrivateDll) "Temporal dependency must stay out of the game root: $taskPrivateDll"
    }
    foreach ($taskTemporalInput in @($taskTemporalRuntimes) + @($taskTemporalLock.licenses)) {
        $taskInputStream = $taskZip.GetEntry($taskTemporalInput.package).Open()
        $taskHasher = [Security.Cryptography.SHA256]::Create()
        try { $taskHash = [Convert]::ToHexString($taskHasher.ComputeHash($taskInputStream)) }
        finally { $taskHasher.Dispose(); $taskInputStream.Dispose() }
        Assert-Test ($taskHash -ieq $taskTemporalInput.sha256) "Temporal input identity changed: $($taskTemporalInput.package)"
    }
    $taskTemporalSummary = Read-ZipText 'NR-Nexus/DEPENDENCIES.json' | ConvertFrom-Json
    $taskNrLock = Get-Content -LiteralPath (Join-Path $taskRoot 'host/dlssnr-runtime-lock.json') -Raw | ConvertFrom-Json
    $taskNrEntry = $taskZip.GetEntry('NR-Nexus/nvngx_dlssnr.dll')
    $taskNrStream = $taskNrEntry.Open()
    try { $taskNrHash = (Get-FileHash -InputStream $taskNrStream -Algorithm SHA256).Hash }
    finally { $taskNrStream.Dispose() }
    Assert-Test ($taskNrHash -ceq $taskNrLock.dll.sha256 -and $taskTemporalSummary.DlssNR.Sha256 -ceq $taskNrHash -and
        $taskTemporalSummary.DlssNR.Package -ceq $taskNrEntry.FullName -and $taskTemporalSummary.DlssNR.Version -ceq $taskNrLock.version -and
        $taskTemporalSummary.DlssNR.Archive.url -ceq $taskNrLock.archive.url -and
        $taskTemporalSummary.DlssNR.Archive.sha256 -ceq $taskNrLock.archive.sha256) 'Archived DLSS NR runtime does not match the release input lock.'
    Assert-Test ($taskTemporalSummary.FidelityFX.Commit -ceq $taskTemporalLock.fidelityfx.commit -and
        $taskTemporalSummary.DlssSR.Commit -ceq $taskTemporalLock.dlss_sr.commit -and
        $taskTemporalSummary.DlssSR.Version -ceq $taskTemporalLock.dlss_sr.version -and
        $taskTemporalSummary.Depth.Missing -ceq 'fixed-plane' -and
        $taskTemporalSummary.Depth.ModelBundled -eq $false -and
        $taskTemporalSummary.VisualCRuntime -ceq $taskTemporalLock.msvc.version) 'Temporal source metadata mismatch.'
    Assert-Test ($taskTemporalSummary.Frayxel.revision -ceq $taskFrayxelIdentity.revision -and
        $taskTemporalSummary.Frayxel.variant -ceq $taskFrayxelIdentity.variant -and
        $taskTemporalSummary.Frayxel.sourceLockSha256 -ceq $taskFrayxelIdentity.sourceLockSha256 -and
        $taskTemporalSummary.Frayxel.patchSha256 -ceq $taskFrayxelIdentity.patchSha256 -and
        $taskTemporalSummary.Frayxel.hudPatchSha256 -ceq $taskFrayxelIdentity.hudPatchSha256 -and
        $taskTemporalSummary.Frayxel.sha256 -ceq $taskFrayxelIdentity.sha256) 'Frayxel source build provenance mismatch.'
    foreach ($entry in @{ $taskFrayxelDll = $taskFrayxelIdentity.sha256; $taskFrayxelLicense = $taskFrayxelLock.licenseSha256 }.GetEnumerator()) {
        $inputStream = $taskZip.GetEntry($entry.Key).Open()
        try { $hash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($inputStream)) } finally { $inputStream.Dispose() }
        Assert-Test ($hash -ceq $entry.Value) "Unexpected Frayxel asset: $($entry.Key)"
    }
    Assert-Test ($taskTemporalSummary.VfgPerformanceWorker.revision -ceq $taskVfgWorker.revision -and
        $taskTemporalSummary.VfgPerformanceWorker.sourceLockSha256 -ceq $taskVfgWorker.sourceLockSha256 -and
        $taskTemporalSummary.VfgPerformanceWorker.intelPatchSha256 -ceq $taskVfgWorker.intelPatchSha256) 'VFG Performance worker source metadata mismatch.'
    foreach ($row in $taskVfgWorker.files) {
        $entry = "NR-Nexus/vfg-portable/$($row.path)"
        $stream = $taskZip.GetEntry($entry).Open()
        try { $hash = (Get-FileHash -InputStream $stream).Hash } finally { $stream.Dispose() }
        Assert-Test ($hash -ieq $row.sha256) "VFG Performance worker asset identity mismatch: $entry"
    }
    $taskMonitorSummary = $taskTemporalSummary.PresentMon
    $taskMonitorPackages = @($taskMonitorExe, $taskMonitorLicense) + @($taskMonitorProviderLicenses.Keys)
    Assert-Test ($taskMonitorSummary.Version -ceq $taskMonitorLock.version -and
        $taskMonitorSummary.Commit -ceq $taskMonitorLock.commit -and
        $taskMonitorSummary.Inputs.Count -eq $taskMonitorPackages.Count -and
        -not (Compare-Object $taskMonitorPackages @($taskMonitorSummary.Inputs.package) -CaseSensitive)) 'PresentMon package receipt mismatch.'
    foreach ($taskMonitorInput in $taskMonitorSummary.Inputs) {
        $taskActualMonitorInput = $taskZip.GetEntry($taskMonitorInput.package).Open()
        try { $taskActualMonitorHash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($taskActualMonitorInput)) }
        finally { $taskActualMonitorInput.Dispose() }
        $taskExpectedMonitorHash = if ($taskMonitorInput.package -ceq $taskMonitorExe) {
            (Get-FileHash -LiteralPath $taskMonitorExePath -Algorithm SHA256).Hash
        } elseif ($taskMonitorInput.package -ceq $taskMonitorLicense) { $taskMonitorLock.files.'LICENSE.txt' }
        else { $taskMonitorProviderLicenses[$taskMonitorInput.package] }
        Assert-Test ($taskActualMonitorHash -ieq $taskExpectedMonitorHash -and
            $taskActualMonitorHash -ieq $taskMonitorInput.sha256) "PresentMon bytes or receipt differ: $($taskMonitorInput.package)"
    }
    $taskXeFgSummary = $taskTemporalSummary.XeFg
    Assert-Test ($taskXeFgSummary.TensorNvccVersion -ceq $taskTensorLock.nvcc -and
        $taskXeFgSummary.StreamlineSdkVersion -ceq $taskStreamlineLock.sdkVersion -and
        $taskXeFgSummary.Inputs.Count -eq $taskXeFgExpected.Count -and
        -not (Compare-Object @($taskXeFgExpected.Keys) @($taskXeFgSummary.Inputs.package) -CaseSensitive)) 'XeFG package receipt mismatch.'
    foreach ($taskInput in $taskXeFgSummary.Inputs) {
        $taskPackedInput = $taskZip.GetEntry($taskInput.package).Open()
        try { $taskInputHash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($taskPackedInput)) }
        finally { $taskPackedInput.Dispose() }
        Assert-Test ($taskInputHash -ieq $taskXeFgExpected[$taskInput.package] -and
            $taskInputHash -ieq $taskInput.sha256) "XeFG bytes or receipt differ from the lock: $($taskInput.package)"
    }
    $taskPassed++
    $taskVfgSummary = $taskTemporalSummary.NvidiaVfg
    if ($taskVfgLock) {
        Assert-Test ($taskVfgSummary.SdkVersion -ceq $taskVfgLock.sdkVersion -and
            $taskVfgSummary.VideoSuperResolution.dll -ceq 'nvngx_vsr.dll' -and
            $taskVfgSummary.VideoSuperResolution.version -ceq $taskVfgLock.videoSuperResolution.version -and
            $taskVfgSummary.TrueHDR.dll -ceq 'nvngx_truehdr.dll' -and
            $taskVfgSummary.TrueHDR.version -ceq $taskVfgLock.trueHdr.version -and
            $taskVfgSummary.TrueHDR.sha256 -ceq $taskVfgLock.trueHdr.sha256 -and
            $taskVfgSummary.Wheel.filename -ceq $taskVfgLock.wheel.filename -and
            $taskVfgSummary.Wheel.url -ceq $taskVfgLock.wheel.url -and
            $taskVfgSummary.Wheel.version -ceq $taskVfgLock.wheel.version -and
            $taskVfgSummary.Wheel.sha256 -ceq $taskVfgLock.wheel.sha256 -and
            $taskVfgSummary.EmbeddedModelPackage -ceq 'NR-Nexus/nvidia-vfg/nvvfx/libs/nvVFXVideoFrameGeneration.dll') 'NVIDIA VFG source metadata mismatch.'
        Assert-Test ($taskVfgSummary.Inputs.Count -eq $taskVfgExpected.Count -and
            -not (Compare-Object @($taskVfgExpected.Keys) @($taskVfgSummary.Inputs.package) -CaseSensitive)) 'NVIDIA VFG receipt whitelist mismatch.'
        Assert-Test ((Read-ZipText 'NR-Nexus/licenses/temporal/NVIDIA-VFG/Notice.txt').Trim() -ceq
            'Licensed by NVIDIA Corporation under the NVIDIA Open Model License') 'Missing NVIDIA model attribution.'
        $taskVfgWheelZip = [IO.Compression.ZipFile]::OpenRead($taskArguments.NvidiaVfgWheelPath)
        try {
            foreach ($taskVfgInput in $taskVfgSummary.Inputs) {
                $taskName = $taskVfgInput.package
                Assert-Test ($taskVfgInput.source -ceq $taskVfgExpected[$taskName]) "NVIDIA VFG wheel path mismatch: $taskName"
                $taskVfgSource = $taskVfgWheelZip.GetEntry($taskVfgInput.source).Open()
                $taskVfgPacked = $taskZip.GetEntry($taskName).Open()
                try {
                    $taskVfgSourceHash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($taskVfgSource))
                    $taskVfgPackedHash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($taskVfgPacked))
                    Assert-Test ($taskVfgPackedHash -ceq $taskVfgSourceHash -and
                        $taskVfgPackedHash -ceq $taskVfgInput.sha256) "NVIDIA VFG bytes changed: $taskName"
                } finally { $taskVfgPacked.Dispose(); $taskVfgSource.Dispose() }
            }
        } finally { $taskVfgWheelZip.Dispose() }
        $taskPassed++
    } else {
        Assert-Test ($null -eq $taskVfgSummary) 'Default archive gained optional NVIDIA VFG metadata.'
    }
    $taskCompanionStream = $taskZip.GetEntry($taskCompanionName).Open()
    $taskHasher = [Security.Cryptography.SHA256]::Create()
    try { $taskCompanionHash = [Convert]::ToHexString($taskHasher.ComputeHash($taskCompanionStream)) }
    finally { $taskHasher.Dispose(); $taskCompanionStream.Dispose() }
    Assert-Test ($taskCompanionHash -ceq (Get-FileHash -LiteralPath $taskCompanionPath).Hash) 'Archived companion differs from this candidate.'
    foreach ($taskEntry in $taskZip.Entries) {
        Assert-Test ($taskEntry.FullName -notmatch '\\|(^|/)\.\.(/|$)|^/') 'Invalid archive path.'
        Assert-Test ($taskEntry.Length -gt 0) "Empty ZIP entry: $($taskEntry.FullName)"
    }
    $taskAddonStream = $taskZip.GetEntry('renodx-dlss5.addon64').Open()
    $taskHasher = [Security.Cryptography.SHA256]::Create()
    try { $taskAddonHash = [Convert]::ToHexString($taskHasher.ComputeHash($taskAddonStream)) }
    finally { $taskHasher.Dispose(); $taskAddonStream.Dispose() }
    Assert-Test ($taskAddonHash -ceq (Get-FileHash -LiteralPath $taskBinary).Hash) 'Archived add-on differs from real build.'
    $taskQuickStart = Read-ZipText 'NR-Nexus-Quick-Start.txt'
    Assert-Test ($taskQuickStart -ceq [IO.File]::ReadAllText((Join-Path $taskRoot 'distribution/NR-Nexus-Quick-Start.txt'))) 'Quick-start text changed in ZIP.'
    Assert-Test ($taskQuickStart.IndexOf("English") -ge 0 -and $taskQuickStart.IndexOf("English") -lt $taskQuickStart.IndexOf("简体中文") -and
        $taskQuickStart.Contains('https://github.com/williamstosh/DLSS5-NR-Nexus/wiki') -and
        $taskQuickStart.Contains('Vulkan/Install.cmd') -and $taskQuickStart.Contains('F10')) 'Quick-start instructions are incomplete.'
    foreach ($taskDocument in @('LICENSE', 'THIRD_PARTY_NOTICES.md')) {
        $taskReader = [IO.StreamReader]::new($taskZip.GetEntry("licenses/$taskDocument").Open())
        try { $taskText = $taskReader.ReadToEnd() } finally { $taskReader.Dispose() }
        Assert-Test ($taskText -ceq [IO.File]::ReadAllText((Join-Path $taskRoot $taskDocument))) "Document changed: $taskDocument"
    }
    $taskCommit = & git --no-optional-locks -C $taskRoot rev-parse HEAD
    if ($LASTEXITCODE -ne 0) { throw 'Cannot identify package source commit.' }
    Assert-Test ((Read-ZipText 'NR-Nexus/VERSION.txt') -ceq "Version: $($taskVersion.Version)`nTag: $($taskVersion.Tag)`nSource: $taskCommit`n") 'Package source identity mismatch.'
    $taskSourceDocuments = @{}
    foreach ($taskSourceDocument in @('README.md', 'docs/USER_GUIDE.md')) {
        $taskSourceDocuments[$taskSourceDocument] = [IO.File]::ReadAllText(
            (Join-Path $taskRoot $taskSourceDocument), [Text.UTF8Encoding]::new($false, $true))
    }
    foreach ($taskSourceDocument in @('README.md', 'docs/USER_GUIDE.md')) {
        $taskSourceText = $taskSourceDocuments[$taskSourceDocument]
        Assert-DocumentLinks $taskSourceDocument $taskSourceText $taskSourceDocuments
        # The summarized README uses language-neutral game screenshots. The
        # versioned Wiki source still has language-specific UI screenshots.
        if ($taskSourceDocument -ceq 'docs/USER_GUIDE.md') {
            $taskWrongLanguage = $taskSourceText -creplace '-zh\.webp', '.webp'
            $taskRejectedLanguage = $false
            try { Assert-DocumentLinks $taskSourceDocument $taskWrongLanguage $taskSourceDocuments }
            catch {
                if ($_.Exception.Message -notmatch 'Image language mismatch') { throw }
                $taskRejectedLanguage = $true
            }
            Assert-Test $taskRejectedLanguage "Mixed-language screenshots were accepted in $taskSourceDocument"
        }
    }
    $taskReader = [IO.StreamReader]::new($taskZip.GetEntry('licenses/nlohmann-json/NOTICE.txt').Open())
    try { $taskJsonNotice = $taskReader.ReadToEnd() } finally { $taskReader.Dispose() }
    foreach ($taskCopyright in @('Niels Lohmann', 'Björn Hoehrmann', 'Florian Loitsch', 'Evan Nemerson', 'The Abseil Authors')) {
        Assert-Test $taskJsonNotice.Contains($taskCopyright) "Missing JSON copyright: $taskCopyright"
    }
    $taskReader = [IO.StreamReader]::new($taskZip.GetEntry('licenses/Streamline/NOTICE.txt').Open())
    try { $taskStreamlineNotice = $taskReader.ReadToEnd() } finally { $taskReader.Dispose() }
    Assert-Test ($taskStreamlineNotice -match 'Copyright \(c\) 2022-2023 NVIDIA CORPORATION') 'Streamline header copyright lost.'
} finally { $taskZip.Dispose() }
$taskArchiveHash = (Get-FileHash -LiteralPath $taskResult.ArchivePath).Hash.ToLowerInvariant()
$taskChecksumText = [IO.File]::ReadAllText($taskResult.ChecksumPath)
Assert-Test ($taskChecksumText -ceq "$taskArchiveHash  $([IO.Path]::GetFileName($taskResult.ArchivePath))`n") 'SHA256 sidecar mismatch.'
$taskPassed++

$taskNegative = $taskArguments.Clone()
$taskNegative.Remove('NvidiaVfgWheelPath')
Assert-PackageRejected $taskNegative 'Refusing to overwrite'
Assert-Test ((Get-FileHash -LiteralPath $taskResult.ArchivePath).Hash.ToLowerInvariant() -ceq $taskArchiveHash) 'Existing ZIP changed.'
Assert-Test ([IO.File]::ReadAllText($taskResult.ChecksumPath) -ceq $taskChecksumText) 'Existing checksum changed.'
$taskNegative.OutputDirectory = Join-Path $taskOutput 'rejected'
$taskNegative.ExpectedTag = 'v999.0.0-package-mismatch'
Assert-PackageRejected $taskNegative 'Tag must equal'
$taskNegative.ExpectedTag = $taskVersion.Tag
$taskNegative.BinaryPath = Join-Path $taskOutput 'missing.addon64'
Assert-PackageRejected $taskNegative 'PathNotFound'
$taskNegative.BinaryPath = $taskBinary
$taskNegative.HostRoot = Join-Path $taskOutput 'missing-host'
Assert-PackageRejected $taskNegative 'PathNotFound'
$taskNegative.HostRoot = $taskHost
$taskNegative.ReShadePackageDirectory = Join-Path $taskOutput 'missing-reshade'
Assert-PackageRejected $taskNegative 'Missing the source-built ReShade package'
$taskNegative.ReShadePackageDirectory = $ReShadePackageDirectory

$taskNoTensor = $taskNegative.Clone()
$taskNoTensor.XeFgTensorDirectory = Join-Path $taskOutput 'missing-xefg-tensor'
Assert-PackageRejected $taskNoTensor 'Missing or mismatched XeFG tensor module'
$taskWrongStreamlineDirectory = Join-Path $taskOutput 'wrong-xefg-streamline'
[void][IO.Directory]::CreateDirectory($taskWrongStreamlineDirectory)
[IO.File]::WriteAllText((Join-Path $taskWrongStreamlineDirectory 'sl.interposer.dll'), 'Not the pinned production DLL.')
$taskWrongStreamline = $taskNegative.Clone()
$taskWrongStreamline.XeFgStreamlineDirectory = $taskWrongStreamlineDirectory
Assert-PackageRejected $taskWrongStreamline 'Streamline input differs from the lock'

$taskFakePath = Join-Path $taskOutput 'fake.addon64'
[IO.File]::WriteAllText($taskFakePath, 'This is not a plugin.')
$taskVfgNegative = $taskNegative.Clone()
$taskVfgNegative.NvidiaVfgWheelPath = $taskFakePath
Assert-PackageRejected $taskVfgNegative 'NVIDIA VFG wheel SHA-256 does not match'
$taskNegative.BinaryPath = $taskFakePath
Assert-PackageRejected $taskNegative 'not a PE DLL'

$taskBytes = [IO.File]::ReadAllBytes($taskBinary)
$taskPeOffset = [BitConverter]::ToInt32($taskBytes, 0x3c)
$taskX86Bytes = [byte[]]$taskBytes.Clone()
[BitConverter]::GetBytes([uint16]0x14c).CopyTo($taskX86Bytes, $taskPeOffset + 4)
$taskX86Path = Join-Path $taskOutput 'wrong-machine.addon64'
[IO.File]::WriteAllBytes($taskX86Path, $taskX86Bytes)
$taskNegative.BinaryPath = $taskX86Path
Assert-PackageRejected $taskNegative 'requires an AMD64'

# VS_FIXEDFILEINFO 的 Debug 标志模拟误传 Debug 构建，不需另编译或加载 DLL。
$taskDebugBytes = [byte[]]$taskBytes.Clone()
$taskVersionOffsets = @(for ($taskOffset = 0; $taskOffset -le $taskDebugBytes.Length - 52; $taskOffset += 4) {
    if ([BitConverter]::ToUInt32($taskDebugBytes, $taskOffset) -eq [uint32]::Parse('FEEF04BD', [Globalization.NumberStyles]::HexNumber) -and
        [BitConverter]::ToUInt32($taskDebugBytes, $taskOffset + 4) -eq 0x10000) { $taskOffset }
})
Assert-Test ($taskVersionOffsets.Count -eq 1) 'Expected one VS_FIXEDFILEINFO for Debug fixture.'
[BitConverter]::GetBytes([uint32]0x3f).CopyTo($taskDebugBytes, $taskVersionOffsets[0] + 24)
[BitConverter]::GetBytes([uint32]1).CopyTo($taskDebugBytes, $taskVersionOffsets[0] + 28)
$taskDebugPath = Join-Path $taskOutput 'debug.addon64'
[IO.File]::WriteAllBytes($taskDebugPath, $taskDebugBytes)
$taskNegative.BinaryPath = $taskDebugPath
Assert-PackageRejected $taskNegative 'Debug binaries cannot'
Assert-Test (-not (Test-Path -LiteralPath $taskNegative.OutputDirectory)) 'Rejected inputs left package output.'

# A valid add-on without its companion, or with a mismatched vendor DLL,
# must not produce a seemingly complete player package.
$taskTemporalFixture = Join-Path $taskOutput 'temporal-candidate'
[void][IO.Directory]::CreateDirectory($taskTemporalFixture)
$taskTemporalBinary = Join-Path $taskTemporalFixture 'renodx-dlss5.addon64'
Add-TestReadOnlyInputLink -Directory $taskOutput -Source $taskBinary -Destination $taskTemporalBinary
$taskNegative.BinaryPath = $taskTemporalBinary
Assert-PackageRejected $taskNegative 'Missing temporal companion'
$taskFixtureCompanion = Join-Path $taskTemporalFixture $taskCompanionName
[void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($taskFixtureCompanion))
Add-TestReadOnlyInputLink -Directory $taskOutput -Source $taskCompanionPath -Destination $taskFixtureCompanion
$taskFirstTemporalInput = $taskTemporalLock.redistributables[0]
Assert-Test ($taskFirstTemporalInput.package -ceq 'NR-Nexus/nvngx_dlss.dll') 'Expected a private DLSS SR input.'
[IO.File]::WriteAllText((Join-Path $taskTemporalFixture 'nvngx_dlss.dll'), 'Game-owned SR must not be packaged.')
Assert-PackageRejected $taskNegative 'Missing temporal candidate input: NR-Nexus/nvngx_dlss.dll'
$taskWrongRuntime = Join-Path $taskTemporalFixture $taskFirstTemporalInput.package
[void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($taskWrongRuntime))
[IO.File]::WriteAllText($taskWrongRuntime, 'Not the pinned runtime.')
Assert-PackageRejected $taskNegative 'Temporal candidate input differs'
$taskNegative.BinaryPath = $taskBinary

# A real candidate's reusable read-only runtime inputs are linked into this owned
# fixture without copying them. The helper and its license stay under test control.
$taskMonitorFixture = Join-Path $taskOutput 'monitor-candidate'
[void][IO.Directory]::CreateDirectory($taskMonitorFixture)
$taskMonitorFixtureBinary = Join-Path $taskMonitorFixture 'renodx-dlss5.addon64'
$taskCandidateDirectory = Split-Path $taskBinary -Parent
foreach ($taskInput in @('renodx-dlss5.addon64', $taskCompanionName, $taskFrayxelDll, $taskFrayxelLicense) + @($taskTemporalRuntimes | ForEach-Object package)) {
    Add-TestReadOnlyInputLink -Directory $taskOutput -Source (Join-Path $taskCandidateDirectory $taskInput) -Destination (Join-Path $taskMonitorFixture $taskInput)
}
$taskNegative.BinaryPath = $taskMonitorFixtureBinary
$taskFixtureReceipt = Join-Path $taskMonitorFixture $taskFrayxelReceipt
Assert-PackageRejected $taskNegative 'Missing Frayxel source-build receipt'
$taskWrongFrayxel = Get-Content -LiteralPath (Join-Path $taskCandidateDirectory $taskFrayxelReceipt) -Raw | ConvertFrom-Json
$taskWrongFrayxel.revision = '0000000000000000000000000000000000000000'
$taskWrongFrayxel | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $taskFixtureReceipt -Encoding UTF8
Assert-PackageRejected $taskNegative 'Frayxel build receipt differs from the locked source'
$taskWrongFrayxel.revision = $taskFrayxelIdentity.revision
$taskWrongFrayxel.sha256 = '0' * 64
$taskWrongFrayxel | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $taskFixtureReceipt -Encoding UTF8
Assert-PackageRejected $taskNegative 'Frayxel distribution input differs from its verified source build'
Copy-Item -LiteralPath (Join-Path $taskCandidateDirectory $taskFrayxelReceipt) -Destination $taskFixtureReceipt -Force
Assert-PackageRejected $taskNegative 'Missing PresentMon collector'
$taskFixtureMonitorExe = Join-Path $taskMonitorFixture $taskMonitorExe
$taskFixtureMonitorLicense = Join-Path $taskMonitorFixture $taskMonitorLicense
[void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($taskFixtureMonitorExe))
[IO.File]::WriteAllText($taskFixtureMonitorExe, 'Not a collector executable.')
Assert-PackageRejected $taskNegative 'PresentMon collector is not a PE executable'
[byte[]]$taskFakeMonitorDll = [IO.File]::ReadAllBytes($taskMonitorExePath)
$taskFakeMonitorOffset = [BitConverter]::ToInt32($taskFakeMonitorDll, 0x3c)
[BitConverter]::GetBytes([uint16]([BitConverter]::ToUInt16($taskFakeMonitorDll, $taskFakeMonitorOffset + 22) -bor 0x2000)).CopyTo($taskFakeMonitorDll, $taskFakeMonitorOffset + 22)
[IO.File]::WriteAllBytes($taskFixtureMonitorExe, $taskFakeMonitorDll)
Assert-PackageRejected $taskNegative 'PresentMon collector must be an AMD64 PE32\+ executable, not a DLL'
[IO.File]::Delete($taskFixtureMonitorExe)
Add-TestReadOnlyInputLink -Directory $taskOutput -Source $taskMonitorExePath -Destination $taskFixtureMonitorExe
Assert-PackageRejected $taskNegative 'Missing PresentMon license'
[IO.File]::WriteAllText($taskFixtureMonitorLicense, 'Not the upstream license.')
Assert-PackageRejected $taskNegative 'PresentMon license differs'
$taskNegative.BinaryPath = $taskBinary

$taskNegative.DlssNrArchivePath = Join-Path $taskOutput 'missing-nr.zip'
Assert-PackageRejected $taskNegative 'Missing the pinned DLSS NR source archive'
$taskNegative.DlssNrArchivePath = Join-Path $taskOutput 'wrong-nr.zip'
[IO.File]::WriteAllText($taskNegative.DlssNrArchivePath, 'Not the pinned archive.')
Assert-PackageRejected $taskNegative 'DLSS NR source archive SHA-256 does not match the lock'
Assert-Test (-not (Test-Path -LiteralPath $taskNegative.OutputDirectory)) 'Rejected NR input left package output.'
$taskNegative.DlssNrArchivePath = $taskArguments.DlssNrArchivePath

# 复制最小源码夹具验证 ZIP 的快速上手输入；不改写生产文档。
$taskFixture = Join-Path $taskOutput 'missing-quick-start-source'
foreach ($taskDirectory in @('tools', 'host', 'distribution')) {
    [IO.Directory]::CreateDirectory((Join-Path $taskFixture $taskDirectory)) | Out-Null
}
foreach ($taskFile in @('tools/package.ps1', 'tools/package-identity.ps1', 'tools/local-core.ps1', 'tools/check-version.ps1', 'host/lock.json', 'host/temporal-lock.json', 'host/frayxel-lock.json',
    'host/frayxel-source-lock.json', 'host/frayxel-device-identity.patch', 'host/frayxel-hud-protection.patch', 'tools/frayxel-build-identity.ps1', 'tools/build-frayxel-source.ps1',
    'version.h', 'brand.h', 'LICENSE', 'THIRD_PARTY_NOTICES.md')) {
    Copy-Item -LiteralPath (Join-Path $taskRoot $taskFile) -Destination (Join-Path $taskFixture $taskFile)
}
foreach ($taskTemporalLicense in $taskTemporalLock.licenses) {
    $taskLicenseTarget = Join-Path $taskFixture $taskTemporalLicense.source
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($taskLicenseTarget))
    Copy-Item -LiteralPath (Join-Path $taskRoot $taskTemporalLicense.source) -Destination $taskLicenseTarget
}
[IO.File]::WriteAllText((Join-Path $taskFixture 'dlssnr.hpp'), '#include "version.h"' + "`n" + 'constexpr char kAddonVersion[] = "v" NR_NEXUS_VERSION;')
$taskOriginalPackage = $taskPackage
try {
    $taskPackage = Join-Path $taskFixture 'tools/package.ps1'
    $taskNegative.BinaryPath = $taskBinary
    Assert-PackageRejected $taskNegative 'Missing package input: distribution/NR-Nexus-Quick-Start.txt'
    foreach ($taskEmptyQuickStart in @('', " `r`n`t")) {
        [IO.File]::WriteAllText((Join-Path $taskFixture 'distribution/NR-Nexus-Quick-Start.txt'), $taskEmptyQuickStart)
        Assert-PackageRejected $taskNegative 'Empty package input: distribution/NR-Nexus-Quick-Start.txt'
    }
    Assert-Test (-not (Test-Path -LiteralPath $taskNegative.OutputDirectory)) 'Missing/empty quick-start left package output.'
} finally { $taskPackage = $taskOriginalPackage }

Complete-TestOutput $taskOutput
[pscustomobject]@{ TestsPassed = $taskPassed; ArchivePath = $taskResult.ArchivePath; RhiAssets = $taskResult.RhiAssets; OutputDirectory = $taskOutput }
