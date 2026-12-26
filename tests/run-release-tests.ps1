[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$releaseTestRoot = Split-Path $PSScriptRoot -Parent
$releaseTestVersion = & (Join-Path $releaseTestRoot 'tools/check-version.ps1')
$releaseTestSource = (& git -C $releaseTestRoot rev-parse HEAD).Trim()
$releaseTestDirectory = Join-Path $releaseTestRoot ('tmp/release-tests-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $releaseTestDirectory | Out-Null
$releaseTestArchive = Join-Path $releaseTestDirectory ($releaseTestVersion.ArchiveStem + '-windows-x64.zip')
# Publishing consumes a package already verified by the build job. These tests
# exercise the HTTP publication boundary, never a real GitHub endpoint or tag.
$releaseTestCore = Join-Path $releaseTestDirectory "RHI-Nexus-v$($releaseTestVersion.Version)-core.zip"
$releaseTestManifest = Join-Path $releaseTestDirectory "RHI-Nexus-v$($releaseTestVersion.Version)-manifest.json"
function New-TestPackageZip([string]$Path, [hashtable]$Entries) {
    $zip = [IO.Compression.ZipFile]::Open($Path, [IO.Compression.ZipArchiveMode]::Create)
    try {
        foreach ($entry in $Entries.GetEnumerator()) {
            $stream = $zip.CreateEntry($entry.Key).Open()
            try { $stream.Write([byte[]]$entry.Value) } finally { $stream.Dispose() }
        }
    } finally { $zip.Dispose() }
}
function New-TestBridgeImage([int]$Bits, [bool]$Dll) {
    $bytes = [byte[]]::new(90)
    $bytes[0] = 0x4d; $bytes[1] = 0x5a; $bytes[60] = 64
    $bytes[64] = 0x50; $bytes[65] = 0x45
    [BitConverter]::GetBytes([uint16]$(if ($Bits -eq 32) { 0x14c } else { 0x8664 })).CopyTo($bytes, 68)
    [BitConverter]::GetBytes([uint16]$(if ($Dll) { 0x2002 } else { 2 })).CopyTo($bytes, 86)
    [BitConverter]::GetBytes([uint16]$(if ($Bits -eq 32) { 0x10b } else { 0x20b })).CopyTo($bytes, 88)
    return ,$bytes
}
function Test-BytesHash([byte[]]$Bytes) {
    [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($Bytes))
}
$releaseTestCoreBytes = @{
    'renodx-dlss5.addon64' = [byte[]]@(1,2,3)
    'NR-Nexus/VERSION.txt' = [Text.Encoding]::UTF8.GetBytes((("Version: $($releaseTestVersion.Version)",
        "Tag: $($releaseTestVersion.Tag)", "Source: $releaseTestSource", '') -join ([char]10)))
    'licenses/LICENSE' = [byte[]]@(10,11,12)
}
$releaseTestBytes = $releaseTestCoreBytes.Clone()
$releaseTestBytes['NR-Nexus/model.dll'] = [byte[]]@(4,5,6)
$releaseTestBytes['dxgi.dll'] = New-TestBridgeImage 64 $true
foreach ($name in 'Vulkan/PAYLOAD.json','Vulkan/ReShade64.json','Vulkan/GameFiles.ps1','Vulkan/Compatibility.ini') {
    $releaseTestBytes[$name] = [Text.Encoding]::UTF8.GetBytes("synthetic $name")
}
New-TestPackageZip $releaseTestArchive $releaseTestBytes
New-TestPackageZip $releaseTestCore $releaseTestCoreBytes
$releaseTestManifestData = @{
    schema=1; version=$releaseTestVersion.Version
    full=@{name=[IO.Path]::GetFileName($releaseTestArchive); bytes=(Get-Item $releaseTestArchive).Length; sha256=(Get-FileHash $releaseTestArchive).Hash}
    core=@{name=[IO.Path]::GetFileName($releaseTestCore); bytes=(Get-Item $releaseTestCore).Length; sha256=(Get-FileHash $releaseTestCore).Hash}
    sources=@{fixture=@{version='1'}}
    files=@(foreach ($name in @($releaseTestCoreBytes.Keys) + 'NR-Nexus/model.dll') {
        $destination = if ($name -clike 'licenses/*') { "NR-Nexus/$name" } else { $name }
        $row = @{path=$name;destination=$destination;bytes=$releaseTestBytes[$name].Length;sha256=(Test-BytesHash $releaseTestBytes[$name])}
        if ($name -ceq 'NR-Nexus/model.dll') { $row.source='fixture'; $row.entry='model.dll' }
        $row
    })
}
$releaseTestManifestJson = $releaseTestManifestData | ConvertTo-Json -Depth 6
[IO.File]::WriteAllText($releaseTestManifest, $releaseTestManifestJson)
$releaseTestHash = (Get-FileHash -LiteralPath $releaseTestArchive).Hash.ToLowerInvariant()
$releaseTestChecksum = $releaseTestArchive + '.sha256'
$releaseTestNrZip = Join-Path $releaseTestDirectory 'RTX-20-50-series-DLSSNR-DLL-310.9.16.0.zip'
[IO.File]::WriteAllBytes($releaseTestNrZip, [byte[]]@(4,5,6))
$releaseTestSourceRoot = Join-Path $releaseTestDirectory 'tag-source'
New-Item -ItemType Directory -Path (Join-Path $releaseTestSourceRoot 'tools') | Out-Null
Copy-Item -LiteralPath (Join-Path $releaseTestRoot 'tools/check-version.ps1') -Destination (Join-Path $releaseTestSourceRoot 'tools/check-version.ps1')
Copy-Item -LiteralPath (Join-Path $releaseTestRoot 'version.h') -Destination (Join-Path $releaseTestSourceRoot 'version.h')
[IO.File]::WriteAllText((Join-Path $releaseTestSourceRoot 'dlssnr.hpp'), '#include "version.h"' + "`n" + 'constexpr char kAddonVersion[] = "v" NR_NEXUS_VERSION;')
$releaseTestPolicyPath = Join-Path $releaseTestSourceRoot 'host/rhi-release-assets.json'
[IO.Directory]::CreateDirectory((Split-Path -Parent $releaseTestPolicyPath)) | Out-Null
# The source-root mock is a different checkout from the running publisher.
# Copy only the versioned Bridge validator inputs read at publication time.
[IO.Directory]::CreateDirectory((Join-Path $releaseTestSourceRoot 'distribution/bridge')) | Out-Null
foreach ($relative in 'tools/bridge-package.ps1','distribution/bridge/Inspect.ps1','distribution/bridge/Manage.ps1','host/reshade-official.lock.json') {
    Copy-Item -LiteralPath (Join-Path $releaseTestRoot $relative) -Destination (Join-Path $releaseTestSourceRoot $relative)
}
. (Join-Path $releaseTestSourceRoot 'distribution/bridge/Inspect.ps1')
$releaseTestBridge = Join-Path $releaseTestDirectory "Bridge-Nexus-v$($releaseTestVersion.Version)-$($releaseTestSource.Substring(0,8)).zip"
$releaseTestBridgeChecksum = "$releaseTestBridge.sha256"
function New-TestBridgeArchive([string]$Scenario) {
    $files = @{}
    foreach ($name in 'dxgi.dll','Vulkan/PAYLOAD.json','Vulkan/ReShade64.json','Vulkan/GameFiles.ps1','Vulkan/Compatibility.ini','licenses/LICENSE') {
        $files[$name] = $releaseTestBytes[$name]
    }
    $files['Bridge/ReShade32.dll'] = New-TestBridgeImage 32 $true
    foreach ($name in 'Bridge/ReShade32.json','Bridge/SOURCE32.json','licenses/Vulkan-Headers/Apache-2.0.txt') {
        $files[$name] = [Text.Encoding]::UTF8.GetBytes("synthetic $name")
    }
    foreach ($name in @(Get-BridgeBuildNames)) {
        $bits = Get-BridgeComponentBits "Bridge/$name"
        if ($name.EndsWith('.json')) {
            $layer = @{file_format_version='1.2.1';layer=@{name='VK_LAYER_NR_Nexus_WSI';
                library_path=".\nexus-vulkan-wsi$bits.dll";library_arch="$bits";type='GLOBAL'}}
            $files["Bridge/$name"] = [Text.Encoding]::UTF8.GetBytes(($layer | ConvertTo-Json -Depth 4))
        } else { $files["Bridge/$name"] = New-TestBridgeImage $bits ($name -cne 'nexus-carrier.exe') }
    }
    foreach ($file in 'Manage.ps1','Inspect.ps1','reshade-official.lock.json') {
        $path = if ($file -ceq 'reshade-official.lock.json') { "host/$file" } else { "distribution/bridge/$file" }
        $files["Bridge/$file"] = [IO.File]::ReadAllBytes((Join-Path $releaseTestSourceRoot $path))
    }
    if ($Scenario -eq 'bridge-shared-mismatch') { $files['Vulkan/GameFiles.ps1'] = [byte[]]@(1,2,3) }
    if ($Scenario -eq 'bridge-extra-payload') { $files['NR-Nexus/unexpected.dll'] = [byte[]]@(1,2,3) }
    if ($Scenario -eq 'bridge-wrong-arch') { $files['Bridge/nexus-wgl32.dll'] = New-TestBridgeImage 64 $true }
    if ($Scenario -eq 'bridge-source-file-mismatch') { $files['Bridge/Manage.ps1'] = [byte[]]@(65,66,67) }
    $manifest = @{schema=2;version=$releaseTestVersion.Version;tag=$releaseTestVersion.Tag;source=$releaseTestSource;
        fullSha256=$releaseTestManifestData.full.sha256; coreSha256=$releaseTestManifestData.core.sha256;
        files=@(foreach ($name in $files.Keys) { @{path=$name;bytes=$files[$name].Length;sha256=(Test-BytesHash $files[$name])} })}
    if ($Scenario -eq 'bridge-wrong-source') { $manifest.source = 'a'*40 }
    if ($Scenario -eq 'bridge-schema-string') { $manifest.schema = '2' }
    if ($Scenario -eq 'bridge-local-tag') { $manifest.tag = 'unpublished' }
    if ($Scenario -eq 'bridge-wrong-core') { $manifest.coreSha256 = '0'*64 }
    if ($Scenario -eq 'bridge-entry-mismatch') { $files['Bridge/SOURCE32.json'] = [byte[]]@(1,2,3) }
    $files['Bridge/PAYLOAD.json'] = [Text.Encoding]::UTF8.GetBytes(($manifest | ConvertTo-Json -Depth 5))
    foreach ($owned in $releaseTestBridge,$releaseTestBridgeChecksum) { [IO.File]::Delete($owned) }
    if ($Scenario -eq 'bridge-missing') { return }
    New-TestPackageZip $releaseTestBridge $files
    $hash = (Get-FileHash -LiteralPath $releaseTestBridge).Hash.ToLowerInvariant()
    [IO.File]::WriteAllText($releaseTestBridgeChecksum, "$hash  $([IO.Path]::GetFileName($releaseTestBridge))" + [char]10)
    if ($Scenario -eq 'bridge-bad-sidecar') { [IO.File]::WriteAllText($releaseTestBridgeChecksum, 'bad') }
}
$releaseTestNotesPath = Join-Path $releaseTestDirectory 'reviewed-notes.md'
$releaseTestNotes = @'
# NR Nexus TAG

[English](#english) · [简体中文](#简体中文)

<!-- Previous: none -->

## English

### Highlights

Select independent models per pass.

### Validation

Synthetic publication tests passed.

### Known Limitations

Game visuals remain unverified.

### Installation

Extract the release archive.

## 简体中文

### 版本亮点

支持独立模型。

### 验证情况

模拟发布通过。

### 已知限制

尚未验证实机。

### 安装说明

解压安装附件。
'@
$releaseTestNotes = $releaseTestNotes.Replace('TAG', $releaseTestVersion.Tag)
[IO.File]::WriteAllText($releaseTestNotesPath, $releaseTestNotes)
function Assert-TestNotes([string]$Body) {
    Assert-Test ($Body.StartsWith("[English](#user-content-nr-nexus-$($releaseTestVersion.Tag)-en) · [简体中文](#user-content-nr-nexus-$($releaseTestVersion.Tag)-zh)")) 'Reviewed navigation missing'
    Assert-Test ($Body.IndexOf('## English') -lt $Body.IndexOf('## 简体中文')) 'Language blocks reordered'
    Assert-Test ($Body.Contains('### 版本亮点') -and $Body.Contains('### Highlights') -and $Body.Contains('Select independent models per pass.')) 'Reviewed features missing'
    Assert-Test ([regex]::Matches($Body, '(?m)^## Source / 源码$').Count -eq 1) 'Generated source section must occur once'
    Assert-Test (-not $Body.Contains('## References') -and -not $Body.Contains('direct feature: add independent per-pass models')) 'Do not enumerate individual commit history'
    Assert-Test ([regex]::Matches($Body, '\[Full Changelog\]').Count -eq 1) 'Generated changelog must occur once'
    Assert-Test ([regex]::Matches($Body, '(?m)^Source: https://github.com/fixture/repository/commit/' + $releaseTestSource + '$').Count -eq 1) 'Publisher source identity changed'
}
function Reset-TestChecksum {
    [IO.File]::WriteAllText($releaseTestChecksum, "$releaseTestHash  $([IO.Path]::GetFileName($releaseTestArchive))`n")
}
function New-TestAsset([string]$Path) {
    $item = Get-Item -LiteralPath $Path
    [pscustomobject]@{name=$item.Name;state='uploaded';size=$item.Length;digest=('sha256:'+(Get-FileHash -LiteralPath $Path).Hash.ToLowerInvariant())}
}
function Assert-Test([bool]$Condition, [string]$Message) {
    if (-not $Condition) { throw $Message }
}
$releaseTestOldToken = $env:GH_TOKEN
$env:GH_TOKEN = 'synthetic-test-token'
$releaseTestResults = @()
try {
    foreach ($releaseTestScenario in @('new','draft-only','draft-only-incomplete','empty-array-response','unrelated-array-response','separate-source-root','annotated-tag','existing-exact','existing-different','existing-wrong-source','draft-wrong-source','draft-resume','draft-empty','draft-array-response','multiple-release-array','draft-page-two','duplicate-draft','draft-starter','upload-failure','wrong-remote-tag','forbidden','incomplete-assets','unexpected-draft-asset','draft-with-sidecar','draft-with-separate-nr','checksum-missing','checksum-mismatch','tag-version-mismatch','notes-missing','notes-pr-only','split-new','split-resume','split-missing-manifest','split-manifest-mismatch','split-bad-policy','bridge-new','bridge-resume','bridge-missing','bridge-bad-sidecar','bridge-wrong-source','bridge-schema-string','bridge-local-tag','bridge-wrong-core','bridge-entry-mismatch','bridge-shared-mismatch','bridge-extra-payload','bridge-wrong-arch','bridge-source-file-mismatch','bridge-bad-policy','bridge-without-core')) {
        Reset-TestChecksum
        $bridge = $releaseTestScenario.StartsWith('bridge-')
        $split = $releaseTestScenario.StartsWith('split-') -or $bridge
        $assetPaths = @($releaseTestArchive)
        if ($split) { $assetPaths += $releaseTestCore, $releaseTestManifest }
        if ($bridge) {
            New-TestBridgeArchive $releaseTestScenario
            $assetPaths += $releaseTestBridge
        }
        if ($releaseTestScenario -eq 'separate-source-root') {
            [IO.File]::Delete($releaseTestPolicyPath)
        } else {
            $policy = @{minimumReleasedRhiVersion=$(if ($split) { '2.9.7.3' } else { $null })}
            if ($releaseTestScenario -eq 'split-bad-policy') { $policy.minimumReleasedRhiVersion = '2.9.7.3-beta1' }
            if ($bridge) { $policy.bridgePayloadSchema = 2 }
            if ($releaseTestScenario -eq 'bridge-bad-policy') { $policy.bridgePayloadSchema = 1 }
            if ($releaseTestScenario -eq 'bridge-without-core') { $policy.minimumReleasedRhiVersion = $null }
            [IO.File]::WriteAllText($releaseTestPolicyPath, ($policy | ConvertTo-Json))
        }
        [IO.File]::WriteAllText($releaseTestManifest,$releaseTestManifestJson)
        if ($releaseTestScenario -eq 'split-missing-manifest') { [IO.File]::Delete($releaseTestManifest) }
        if ($releaseTestScenario -eq 'split-manifest-mismatch') {
            [IO.File]::WriteAllText($releaseTestManifest, $releaseTestManifestJson.Replace($releaseTestManifestData.full.sha256, ('0' * 64)))
        }
        & {
            $releaseTestState = @{calls=[Collections.Generic.List[object]]::new();release=$null}
            if ($releaseTestScenario -in @('existing-exact','existing-different','existing-wrong-source','draft-wrong-source','draft-resume','draft-empty','draft-array-response','multiple-release-array','draft-page-two','duplicate-draft','draft-starter','unexpected-draft-asset','draft-with-sidecar','draft-with-separate-nr')) {
                $releaseTestState.release = [pscustomobject]@{
                    id=1;tag_name=$releaseTestVersion.Tag;target_commitish=$releaseTestSource;name='Previous draft title'
                    draft=($releaseTestScenario -in @('draft-wrong-source','draft-resume','draft-empty','draft-array-response','multiple-release-array','draft-page-two','duplicate-draft','draft-starter','unexpected-draft-asset','draft-with-sidecar','draft-with-separate-nr'))
                    assets=@((New-TestAsset $releaseTestArchive))
                    html_url='https://github.com/fixture/repository/releases/example'
                    body="Source: https://github.com/fixture/repository/commit/$releaseTestSource"
                }
                if ($releaseTestScenario -eq 'existing-different') { $releaseTestState.release.assets[0].digest='sha256:wrong' }
                if ($releaseTestScenario -in @('existing-wrong-source','draft-wrong-source')) { $releaseTestState.release.body='Source: different' }
                if ($releaseTestScenario -in @('draft-resume','draft-array-response','draft-page-two')) { $releaseTestState.release.assets=@($releaseTestState.release.assets[0]) }
                if ($releaseTestScenario -eq 'draft-empty') { $releaseTestState.release.assets=@() }
                if ($releaseTestScenario -eq 'draft-starter') {
                    $releaseTestState.release.assets[0]=[pscustomobject]@{id=123;name=([IO.Path]::GetFileName($releaseTestArchive));state='starter';size=0;digest=$null}
                }
                if ($releaseTestScenario -eq 'unexpected-draft-asset') {
                    $releaseTestState.release.assets += [pscustomobject]@{name='unreviewed.dll';state='uploaded';size=1;digest='sha256:wrong'}
                }
            }
            if ($releaseTestScenario -eq 'draft-with-sidecar') { $releaseTestState.release.assets += New-TestAsset $releaseTestChecksum }
            if ($releaseTestScenario -eq 'draft-with-separate-nr') { $releaseTestState.release.assets += New-TestAsset $releaseTestNrZip }
            if ($releaseTestScenario -eq 'checksum-missing') { [IO.File]::Delete($releaseTestChecksum) }
            if ($releaseTestScenario -eq 'checksum-mismatch') { [IO.File]::WriteAllText($releaseTestChecksum,'invalid') }
            function git {
                $global:LASTEXITCODE = 0
                $sourceIndex = [array]::IndexOf($args, '-C')
                $expectedRoot = $releaseTestSourceRoot
                Assert-Test ($sourceIndex -ge 0 -and $args[$sourceIndex+1] -ceq $expectedRoot) 'Git identity must use the selected source checkout'
                if ($args -contains '--porcelain') { return }
                if ($args -contains '--short=8') { return $releaseTestSource.Substring(0,8) }
                if ($args -contains 'rev-parse') { return $releaseTestSource }
                if ($args -contains 'merge-base') { return }
                throw "Unexpected Git call in publication test: $args"
            }
            function Invoke-RestMethod {
                param([string]$Uri, [object]$Headers, [string]$Method='GET', [string]$ContentType, [string]$Body, [string]$InFile, [int]$TimeoutSec)
                $payload = if ($Body) { $Body | ConvertFrom-Json } else { $null }
                $releaseTestState.calls.Add([pscustomobject]@{uri=$Uri;method=$Method;payload=$payload})
                if ($releaseTestScenario -eq 'forbidden') { throw 'Synthetic HTTP 403; must not be treated as missing release' }
                if ($Uri -like 'https://api.github.com/repos/fixture/repository/git/ref/tags/*') {
                    if ($releaseTestScenario -eq 'annotated-tag') { return [pscustomobject]@{object=[pscustomobject]@{type='tag';sha='annotation'}} }
                    return [pscustomobject]@{object=[pscustomobject]@{type='commit';sha=$(if ($releaseTestScenario -eq 'wrong-remote-tag') { 'different' } else { $releaseTestSource })}}
                }
                if ($Uri -eq 'https://api.github.com/repos/fixture/repository/git/tags/annotation') {
                    return [pscustomobject]@{object=[pscustomobject]@{type='commit';sha=$releaseTestSource}}
                }
                if ($Uri -like 'https://api.github.com/repos/fixture/repository/releases/tags/*') {
                    if ($releaseTestState.release -and -not $releaseTestState.release.draft) { return $releaseTestState.release }
                    $response = [Net.Http.HttpResponseMessage]::new([Net.HttpStatusCode]::NotFound)
                    throw [Microsoft.PowerShell.Commands.HttpResponseException]::new('Synthetic not found', $response)
                }
                if ($Uri -like 'https://api.github.com/repos/fixture/repository/releases?per_page=100&page=*') {
                    if ($releaseTestScenario -eq 'empty-array-response') { return ,@() }
                    if ($releaseTestScenario -eq 'unrelated-array-response') { return ,@([pscustomobject]@{tag_name='other-tag'}) }
                    if ($releaseTestScenario -in @('draft-array-response','draft-empty')) { return ,@($releaseTestState.release) }
                    if ($releaseTestScenario -eq 'multiple-release-array') {
                        return ,@([pscustomobject]@{tag_name='earlier'},$releaseTestState.release,[pscustomobject]@{tag_name='later'})
                    }
                    if ($releaseTestScenario -eq 'draft-page-two' -and $Uri.EndsWith('page=1')) {
                        return @(1..100 | ForEach-Object { [pscustomobject]@{tag_name="other-$_"} })
                    }
                    if ($releaseTestScenario -eq 'duplicate-draft') { return @($releaseTestState.release,$releaseTestState.release) }
                    if ($releaseTestState.release) { return $releaseTestState.release }
                    return @()
                }
                if ($Uri -eq 'https://api.github.com/repos/fixture/repository/releases' -and $Method -eq 'POST') {
                    Assert-Test $payload.draft 'Creation must remain private until assets pass'
                    Assert-Test (-not $payload.generate_release_notes) 'GitHub PR-only notes must not replace reviewed highlights'
                    Assert-TestNotes $payload.body
                    Assert-Test ($payload.PSObject.Properties.Name -notcontains 'target_commitish') 'An existing tag needs no target_commitish/workflow-write permission'
                    $releaseTestState.release = [pscustomobject]@{
                        id=1;tag_name=$payload.tag_name;target_commitish='main';body=$payload.body;name=$payload.name;draft=$true;assets=@()
                        html_url='https://github.com/fixture/repository/releases/example'
                    }
                    return $releaseTestState.release
                }
                if ($Uri -like 'https://uploads.github.com/repos/fixture/repository/releases/1/assets?name=*') {
                    if ($releaseTestScenario -eq 'upload-failure') { throw 'Synthetic upload failure' }
                    Assert-Test (($Uri -split '\?name=', 2)[1] -ceq [Uri]::EscapeDataString([IO.Path]::GetFileName($InFile))) 'Upload basename must match the verified file'
                    Assert-Test ($InFile -cin $assetPaths -and $ContentType -ceq $(if ($InFile.EndsWith('.json')) { 'application/json' } else { 'application/zip' })) 'Unexpected upload asset or content type'
                    $asset = New-TestAsset $InFile
                    $releaseTestState.release.assets += $asset
                    return $asset
                }
                if ($Uri -eq 'https://api.github.com/repos/fixture/repository/releases/assets/123' -and $Method -eq 'DELETE') {
                    $releaseTestState.release.assets=@($releaseTestState.release.assets | Where-Object state -NE 'starter')
                    return
                }
                if ($Uri -eq 'https://api.github.com/repos/fixture/repository/releases/1' -and $Method -eq 'GET') {
                    if ($releaseTestScenario -in @('incomplete-assets','draft-only-incomplete')) { $releaseTestState.release.assets=@() }
                    return $releaseTestState.release
                }
                if ($Uri -eq 'https://api.github.com/repos/fixture/repository/releases/1' -and $Method -eq 'PATCH') {
                    if ($payload.PSObject.Properties.Name -notcontains 'draft') {
                        Assert-Test $releaseTestState.release.draft 'Retry must not edit published release notes'
                        Assert-TestNotes $payload.body
                        $releaseTestState.release.body=$payload.body
                        $releaseTestState.release.name=$payload.name
                        return $releaseTestState.release
                    }
                    Assert-Test (-not $payload.draft) 'Final transition must publish the verified draft'
                    Assert-Test ($releaseTestState.release.assets.Count -eq $assetPaths.Count -and -not (Compare-Object @($assetPaths | ForEach-Object { [IO.Path]::GetFileName($_) }) @($releaseTestState.release.assets.name) -CaseSensitive)) 'Missing assets at publish boundary'
                    $releaseTestState.release.draft=$false
                    return $releaseTestState.release
                }
                throw "Unmocked publication request: $Method $Uri"
            }
            $failed=$false; $failureReason=$null
            try {
                $tag = if ($releaseTestScenario -eq 'tag-version-mismatch') { 'v999.0.0' } else { $releaseTestVersion.Tag }
                $publishArguments = @{Tag=$tag;ArchivePath=$releaseTestArchive;Repository='fixture/repository'}
                $publishArguments.SourceRoot=$releaseTestSourceRoot
                $publishArguments.NotesPath=$releaseTestNotesPath
                if ($releaseTestScenario.StartsWith('draft-only') -or $releaseTestScenario -in 'split-resume','bridge-resume') { $publishArguments.DraftOnly=$true }
                if ($releaseTestScenario -eq 'notes-missing') { $publishArguments.NotesPath=Join-Path $releaseTestDirectory 'absent.md' }
                if ($releaseTestScenario -eq 'notes-pr-only') {
                    $publishArguments.NotesPath=Join-Path $releaseTestDirectory 'pr-only.md'
                    [IO.File]::WriteAllText($publishArguments.NotesPath, $releaseTestNotes.Replace('Select independent models per pass.', '- [#3](https://github.com/fixture/repository/pull/3)'))
                }
                & (Join-Path $releaseTestRoot 'tools/publish-release.ps1') @publishArguments
                if ($releaseTestScenario -in @('draft-only','split-resume','bridge-resume')) {
                    Assert-Test $releaseTestState.release.draft 'Candidate acceptance must happen before publication'
                    Assert-Test ($releaseTestState.release.assets.Count -eq $assetPaths.Count -and -not (Compare-Object @($assetPaths | ForEach-Object { [IO.Path]::GetFileName($_) }) @($releaseTestState.release.assets.name) -CaseSensitive)) 'Draft must contain all verified assets'
                    Assert-Test (@($releaseTestState.calls | Where-Object { $_.method -eq 'PATCH' -and $_.payload.PSObject.Properties.Name -contains 'draft' }).Count -eq 0) 'Draft-only crossed the publication boundary'
                    $stagedCalls = $releaseTestState.calls.Count
                    $publishArguments.Remove('DraftOnly')
                    & (Join-Path $releaseTestRoot 'tools/publish-release.ps1') @publishArguments
                    Assert-Test (@($releaseTestState.calls | Select-Object -Skip $stagedCalls | Where-Object method -EQ 'POST').Count -eq 0) 'Acceptance must publish the same assets without recreating or uploading'
                }
            } catch { $failed=$true; $failureReason=$_.Exception.Message }
            $success = $releaseTestScenario -in @('new','draft-only','empty-array-response','unrelated-array-response','separate-source-root','annotated-tag','existing-exact','draft-resume','draft-empty','draft-array-response','multiple-release-array','draft-page-two','draft-starter','split-new','split-resume','bridge-new','bridge-resume')
            Assert-Test ($failed -ne $success) "Unexpected outcome: ${releaseTestScenario} ($failureReason)"
            $published=@($releaseTestState.calls | Where-Object { $_.method -eq 'PATCH' -and $_.payload.PSObject.Properties.Name -contains 'draft' })
            Assert-Test ($published.Count -eq $(if ($success -and $releaseTestScenario -ne 'existing-exact') { 1 } else { 0 })) "Publication boundary failed: $releaseTestScenario"
            if ($releaseTestScenario -in @('draft-empty','draft-array-response','multiple-release-array')) {
                Assert-Test (@($releaseTestState.calls | Where-Object { $_.method -eq 'POST' -and $_.uri -eq 'https://api.github.com/repos/fixture/repository/releases' }).Count -eq 0) 'Existing drafts must be resumed, not recreated'
            }
            if ($releaseTestScenario -in @('existing-exact','existing-different','existing-wrong-source','draft-wrong-source','duplicate-draft','wrong-remote-tag','forbidden','checksum-missing','checksum-mismatch','tag-version-mismatch','notes-missing','notes-pr-only')) {
                Assert-Test (@($releaseTestState.calls | Where-Object method -NE 'GET').Count -eq 0) "Unexpected mutation: $releaseTestScenario"
            }
            if ($releaseTestScenario -in @('notes-missing','notes-pr-only','split-missing-manifest','split-manifest-mismatch','split-bad-policy') -or
                ($releaseTestScenario.StartsWith('bridge-') -and $releaseTestScenario -notin 'bridge-new','bridge-resume')) {
                Assert-Test ($releaseTestState.calls.Count -eq 0) 'Invalid notes or RHI assets/policy must fail before remote publication calls'
            }
            if ($published.Count) {
                $expectedPrerelease=$releaseTestVersion.Version.Split('+')[0].Contains('-')
                Assert-Test ($published[0].payload.prerelease -eq $expectedPrerelease) 'Incorrect prerelease classification'
                Assert-Test ($published[0].payload.make_latest -ceq $(if ($expectedPrerelease) { 'false' } else { 'legacy' })) 'Incorrect latest policy'
            }
            Write-Host "PASS publication boundary: $releaseTestScenario"
        }
        $releaseTestResults += [pscustomobject]@{scenario=$releaseTestScenario;result='passed'}
    }
} finally { $env:GH_TOKEN = $releaseTestOldToken }
$releaseTestResults | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $releaseTestDirectory 'result.json') -Encoding utf8
Write-Host "Publication boundary tests passed: $($releaseTestResults.Count); no real network or tag mutation"
