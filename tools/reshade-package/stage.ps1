[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$WorkDirectory,
    [Parameter(Mandatory)][string]$BuildRun,
    [ValidatePattern('^[A-Za-z0-9_-]+$')][string]$StageName = 'stage',
    [string[]]$ArchiveCache = @()
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = (Resolve-Path -LiteralPath $WorkDirectory).Path
$run = (Resolve-Path -LiteralPath $BuildRun).Path
$runPrefix = (Join-Path $root 'runs') + [IO.Path]::DirectorySeparatorChar
if (-not $run.StartsWith($runPrefix, [StringComparison]::OrdinalIgnoreCase)) {
    throw 'Use a completed build under the assigned ReShade runs directory.'
}
$lockPath = Join-Path $PSScriptRoot '../../host/reshade-build.lock.json'
$noticeLockPath = Join-Path $PSScriptRoot '../../host/reshade-notices.lock.json'
$lock = Get-Content -Raw -LiteralPath $lockPath | ConvertFrom-Json
$noticeLock = Get-Content -Raw -LiteralPath $noticeLockPath | ConvertFrom-Json
if ($noticeLock.sourceRevision -cne $lock.source.revision) { throw 'Notice lock does not match the ReShade source.' }
$build = Get-Content -Raw -LiteralPath (Join-Path $run 'build-inputs.json') | ConvertFrom-Json
$inputs = Get-Content -Raw -LiteralPath (Join-Path $run 'source-inputs.json') | ConvertFrom-Json
$lockHash = (Get-FileHash -LiteralPath $lockPath).Hash
if ($build.lockSha256 -cne $lockHash -or $build.revision -cne $lock.source.revision) { throw 'Build lock does not match the run.' }
# Earlier build receipts only recorded the solution platform in the MSBuild arguments.
$architecture = if ($build.PSObject.Properties['architecture']) { $build.architecture } else { $lock.architecture }
$win32 = $architecture -ceq 'x86'
if (-not $win32 -and $architecture -cne 'x64') { throw 'Unsupported ReShade architecture.' }
$solutionPlatform = if ($win32) { '32-bit' } else { $lock.solutionPlatform }
$platformArgs = @($build.buildArgs | Where-Object { $_ -like '/p:Platform=*' })
if ($platformArgs.Count -ne 1 -or $platformArgs[0] -cne "/p:Platform=$solutionPlatform" -or
    ($build.PSObject.Properties['solutionPlatform'] -and $build.solutionPlatform -cne $solutionPlatform)) {
    throw 'ReShade solution platform does not match the requested architecture.'
}
if ($win32 -and -not $PSBoundParameters.ContainsKey('StageName')) { $StageName = 'stage32' }
if (($win32 -and $StageName -eq 'stage') -or (-not $win32 -and $StageName -eq 'stage32')) {
    throw 'The default stage names are reserved for their matching architectures.'
}
$stage = Join-Path $root $StageName
if (Test-Path -LiteralPath $stage) { throw "Choose an unused stage name: $stage" }
foreach ($dependency in @(@{name='ReShade';archive=$lock.source.archive}) + @($lock.dependencies)) {
    $used = @($inputs | Where-Object name -CEQ $dependency.name)
    if ($used.Count -ne 1 -or $used[0].sha256 -cne $dependency.archive.sha256) {
        throw "Staging requires the byte-exact official archive for $($dependency.name). Build without the git-archive caches."
    }
}
foreach ($registry in $lock.generatorRegistries) {
    $inputRecord = @($inputs | Where-Object name -CEQ $registry.name)
    $generatedFrom = @($build.khronos | Where-Object name -CEQ $registry.filename)
    if ($inputRecord.Count -ne 1 -or $inputRecord[0].revision -cne $registry.revision -or
        $inputRecord[0].filename -cne $registry.filename -or $inputRecord[0].sha256 -cne $registry.sha256 -or
        $generatedFrom.Count -ne 1 -or $generatedFrom[0].sha256 -cne $registry.sha256) {
        throw "GLAD registry does not match the locked build input: $($registry.name)"
    }
}

$savedTemp = @{}
foreach ($name in 'TEMP','TMP','TMPDIR') { $savedTemp[$name] = [Environment]::GetEnvironmentVariable($name, 'Process') }
try {
    $env:TEMP = $env:TMP = $env:TMPDIR = Join-Path $run 'temp'
    $source = Join-Path $run 'source'
    . (Join-Path $PSScriptRoot 'bridge-rules.ps1')
    $compatibility = if ($build.PSObject.Properties['compatibility']) { $build.compatibility }
    $bridgeHdr = if ($build.PSObject.Properties['bridgeHdr']) { $build.bridgeHdr }
    Assert-BridgeReShadeRules -Receipt $build -SourceDirectory $source -RequireBridgeV6:([bool]$bridgeHdr)
    $platform = if ($win32) { 'Win32' } else { 'x64' }
    $target = if ($win32) { 'ReShade32' } else { 'ReShade64' }
    $dll = Join-Path $source "bin/$platform/Release/$target.dll"
    $pe = & $build.dumpbin /nologo /headers /exports /dependents $dll
    if ($LASTEXITCODE -ne 0) { throw 'dumpbin PE inspection failed.' }
    $pe | Set-Content -LiteralPath (Join-Path $run 'pe-inspection.txt') -Encoding utf8NoBOM
    $peText = $pe -join "`n"
    $machine = if ($win32) { '14C machine \(x86\)' } else { '8664 machine \(x64\)' }
    if ($peText -notmatch $machine -or $peText -notmatch 'File Type: DLL') { throw "Expected a $architecture DLL." }
    $exports = @('CreateDXGIFactory','CreateDXGIFactory1','CreateDXGIFactory2','D3D11CreateDevice',
        'Direct3DCreate9','Direct3DCreate9Ex','Direct3DCreate9On12','Direct3DCreate9On12Ex',
        'D3D10CreateDevice','D3D10CreateDevice1','wglCreateContext','wglSwapBuffers',
        'vkNegotiateLoaderLayerInterfaceVersion','vkGetInstanceProcAddr','vkGetDeviceProcAddr',
        'D3D11CreateDeviceAndSwapChain','D3D12CreateDevice','ReShadeRegisterAddon','ReShadeUnregisterAddon',
        'ReShadeRegisterEvent','ReShadeGetImGuiFunctionTable')
    if ($bridgeHdr) {
        $exports += Get-BridgeFullscreenExports -Rule $bridgeHdr.rule
        Assert-BridgeReShadeFullscreenImage -Rule $bridgeHdr.rule -Bytes ([IO.File]::ReadAllBytes($dll))
    }
    foreach ($export in $exports) {
        if ($peText -notmatch "(?m)\b$export\s*$") { throw "Missing DLL export $export." }
    }
    if ($peText -match 'PresentContinuation') { throw 'Unexpected private host export.' }
    $version = (Get-Item -LiteralPath $dll).VersionInfo
    $release = $lock.source.tag.TrimStart('v')
    if ($version.FileVersion -cne "$release.1" -or $version.ProductVersion -cne "$release UNOFFICIAL") { throw 'Unexpected PE version.' }
    $api = [int]([regex]::Match((Get-Content -Raw -LiteralPath (Join-Path $source 'include/reshade.hpp')),
            '(?m)^#define RESHADE_API_VERSION (\d+)').Groups[1].Value)
    $compilerLog = Get-Content -Raw -LiteralPath (Join-Path $source "intermediate/ReShade/$platform/Release/ReShade.tlog/CL.command.1.tlog")
    $flags = @("RESHADE_ADDON=$($lock.fullAddonLevel)", 'RESHADE_API_LIBRARY_EXPORT', 'RESHADE_GUI', 'NDEBUG')
    if ($api -ne $lock.addonApi -or @($flags | Where-Object { $compilerLog -notmatch "\b$_\b" }).Count -ne 0) {
        throw 'The built target must use the locked add-on API and full add-on release flags.'
    }
    $noticePayloads = foreach ($notice in $noticeLock.notices) {
        if ($notice.name -notmatch '^[A-Za-z0-9][A-Za-z0-9._-]+$') { throw 'Notice names must be flat.' }
        $originRoot = if ($notice.location -ceq 'source') { $source } else { Join-Path $root 'archives' }
        $file = [IO.Path]::GetFullPath((Join-Path $originRoot $notice.file))
        if (-not $file.StartsWith($originRoot + '\', [StringComparison]::OrdinalIgnoreCase)) { throw 'Notice source escaped its root.' }
        $cachedFile = $null
        if ($notice.location -ceq 'archives') {
            foreach ($cache in $ArchiveCache) {
                $candidate = Join-Path $cache $notice.file
                if ((Test-Path -LiteralPath $candidate -PathType Leaf) -and
                    (Get-FileHash -LiteralPath $candidate).Hash -ceq $notice.sourceSha256) {
                    $cachedFile = (Resolve-Path -LiteralPath $candidate).Path
                    break
                }
            }
        }
        if ($notice.location -ceq 'archives' -and !$cachedFile -and -not (Test-Path -LiteralPath $file)) {
            & curl.exe --fail --silent --show-error --location --retry 2 --output $file $notice.url
            if ($LASTEXITCODE -ne 0) { throw "Could not retrieve $($notice.name)." }
        }
        $bytes = [IO.File]::ReadAllBytes($cachedFile ?? $file)
        $sourceHash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($bytes))
        if ($sourceHash -cne $notice.sourceSha256) { throw "Notice source hash mismatch: $($notice.name)." }
        if ($notice.PSObject.Properties['offset']) {
            $bytes = [byte[]]$bytes[$notice.offset..($notice.offset + $notice.length - 1)]
        }
        $hash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($bytes))
        if ($hash -cne $notice.sha256) { throw "Notice payload hash mismatch: $($notice.name)." }
        [ordered]@{path="licenses/ReShade/Runtime/$($notice.name)"; sha256=$hash; bytes=$bytes;
            source=$notice.url; sourceSha256=$sourceHash}
    }

    $sourceManifest = $noticeLock.vulkanManifest.file
    $stagedManifest = "Vulkan/$target.json"
    $manifestBytes = [IO.File]::ReadAllBytes((Join-Path $source $sourceManifest))
    $manifestHash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($manifestBytes))
    if ($manifestHash -cne $noticeLock.vulkanManifest.sha256) { throw 'Vulkan manifest differs from locked ReShade source.' }
    # Both manifests ship in the pinned source archive. Only the DLL name and
    # description differ. Check the upstream bytes without rewriting the payload.
    if ($win32) {
        $expected = [Text.Encoding]::UTF8.GetString($manifestBytes).Replace('ReShade64.dll','ReShade32.dll').Replace('64-bit','32-bit')
        $sourceManifest = "setup/$target.json"
        $manifestBytes = [IO.File]::ReadAllBytes((Join-Path $source $sourceManifest))
        $manifestHash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($manifestBytes))
        if ($manifestHash -cne [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($expected))) -or
            ($expected | ConvertFrom-Json).layer.library_path -cne '.\ReShade32.dll') {
            throw 'Unexpected Win32 Vulkan manifest.'
        }
    }
    [void][IO.Directory]::CreateDirectory((Join-Path $stage 'Vulkan'))
    [IO.File]::WriteAllBytes((Join-Path $stage $stagedManifest), $manifestBytes)
    [void][IO.Directory]::CreateDirectory((Join-Path $stage 'licenses/ReShade/Runtime'))
    foreach ($notice in $noticePayloads) { [IO.File]::WriteAllBytes((Join-Path $stage $notice.path), $notice.bytes) }
    Copy-Item -LiteralPath $dll -Destination (Join-Path $stage 'dxgi.dll')
    $dllHash = (Get-FileHash -LiteralPath (Join-Path $stage 'dxgi.dll')).Hash
    if ($dllHash -cne (Get-FileHash -LiteralPath $dll).Hash) { throw 'Staged DLL differs from the build.' }
    $shader = Get-Item -LiteralPath (Join-Path $source 'res/shaders/imgui_ps_4_0.cso')
    . (Join-Path $PSScriptRoot 'source-receipt.ps1')
    $receipt = [ordered]@{schema='nr-nexus-reshade-source/1'; repository=$lock.source.repository; sourceTag=$lock.source.tag;
        sourceRevision=$lock.source.revision; sourceTree=$lock.source.tree; buildLockSha256=$lockHash;
        noticeLockSha256=(Get-FileHash -LiteralPath $noticeLockPath).Hash; configuration=$lock.configuration;
        architecture=$architecture; solutionPlatform=$solutionPlatform; dll='dxgi.dll'; dllSha256=$dllHash;
        dllBytes=(Get-Item -LiteralPath $dll).Length; fileVersion=$version.FileVersion; productVersion=$version.ProductVersion;
        addonApi=$api; fullAddonLevel=$lock.fullAddonLevel; compilerDefinitions=$flags;
        toolchain=@{msvc=$lock.toolchain.msvc; windowsSdk=$lock.toolchain.windowsSdk; python=$lock.toolchain.python;
            msbuild=$build.msbuildFileVersion};
        inputs=$inputs; khronos=$build.khronos; verifiedExports=$exports;
        generatedGuiShader=@{name=$shader.Name; bytes=$shader.Length; sha256=(Get-FileHash -LiteralPath $shader.FullName).Hash};
        vulkanManifest=@{path=$stagedManifest; sourcePath=$sourceManifest; sha256=$manifestHash};
        notices=@($noticePayloads | ForEach-Object { @{path=$_.path; sha256=$_.sha256; source=$_.source; sourceSha256=$_.sourceSha256} })
    }
    ConvertTo-ReShadeSourceReceiptJson -Receipt $receipt -Compatibility $compatibility -BridgeHdr $bridgeHdr |
        Set-Content -LiteralPath (Join-Path $stage 'SOURCE.json') -Encoding utf8NoBOM
    Write-Output "Verified stage: $stage"
    Write-Output "DLL SHA-256: $dllHash"
} finally {
    foreach ($name in $savedTemp.Keys) { [Environment]::SetEnvironmentVariable($name, $savedTemp[$name], 'Process') }
}
