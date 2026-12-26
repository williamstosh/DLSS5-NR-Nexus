# CPU only. Supply the local full Add-on setup. No installer or game is launched.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$SetupPath, [string]$CandidateDirectory)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
. (Join-Path $root 'tests/test-support.ps1')
. (Join-Path $PSScriptRoot 'bridge-components.ps1')
$tool = Join-Path $root 'tools/reshade-package/official.ps1'
. $tool

function Assert-InputRejected([scriptblock]$Check, [string]$Reason) {
    try { & $Check | Out-Null }
    catch {
        if ($_.Exception.Message -notlike "*$Reason*") { throw }
        return
    }
    throw "Failed to reject invalid ReShade input ($Reason)."
}

$output = Initialize-TestOutput "tmp/cross-api/official/check-$([guid]::NewGuid().ToString('N'))"
$target = Join-Path $output 'extract'
$outcome = 'Failed'
try {
    $lock = Get-OfficialReShadeLock
    foreach ($name in $lock.files.Keys) {
        Register-TestDisposable $output (Join-Path $target $name) 'writable-test-input'
    }
    Assert-InputRejected { & $tool -SetupPath $tool -Directory $target } 'setup length'
    $images = & $tool -SetupPath $SetupPath -Directory $target
    Assert-InputRejected { & $tool -SetupPath $SetupPath -Directory $target } 'unused test input'
    if (!(Test-OfficialReShadeLayout $target) -or @(Get-ChildItem -LiteralPath $target -Force).Count -ne 4) {
        throw 'Expected exactly the two original images and their Vulkan manifests.'
    }
    foreach ($arch in 'x86','x64') {
        $record = $images[$arch]
        $bits = if ($arch -ceq 'x86') { 32 } else { 64 }
        if ($record.dll -cne "ReShade$bits.dll" -or $record.manifest -cne "ReShade$bits.json" -or
            $record.Contains('bridgeHdr') -or $record.Contains('compatibility')) {
            throw "Wrong official host identity: $arch."
        }
        $path = Join-Path $target $record.dll
        $receipt = [pscustomobject]($record + @{path=$path})
        Assert-TestReShadeHost $receipt -RequireBridge
        $receipt.dllSha256 = 'invalid'
        Assert-InputRejected { Assert-TestReShadeHost $receipt } 'host field: dllSha256'
        $exe = Join-Path $target 'source_app.exe'
        $log = "ReShade version '$($record.fileVersion)' ($bits-bit) loaded from '$path' into '$exe'"
        Assert-OfficialReShadeLoad $record $log $path $exe
        Assert-InputRejected { Assert-OfficialReShadeLoad $record $log $path "$exe.other" } 'load mismatch'
    }
    $images | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $output 'verified-inputs.json')
    $follow = "NR-WGL-FSE/2 policy=0 installed=0 component=proxy" + [Environment]::NewLine + 'NR-WGL-SWAP/1 import=1'
    $observed = Get-TestWglEvidence $follow 1 $false $false
    if ($observed.delegated -or $observed.selected_format) { throw 'Unobserved WGL transfer or pixel format.' }
    $forced = @($follow.Replace('policy=0','policy=1'), 'NR-WGL-PFD/1 GDI native=12 selected=20',
                'NR-BRIDGE WGL delegated=0 flags=0 generation=1 presented=0 visible=0',
                'NR-BRIDGE WGL delegated=1 flags=0 generation=1 presented=3 visible=1') -join [Environment]::NewLine
    $observed = Get-TestWglEvidence $forced 1 $true $true
    if (!$observed.delegated -or $observed.cds_installed) { throw 'Bad WGL source handoff evidence.' }
    Assert-InputRejected { Get-TestWglEvidence $forced 2 $true $true } 'handoff'
    if ($CandidateDirectory) {
        $bridge = Join-Path (Resolve-NexusProjectPath $root $CandidateDirectory) 'bridge'
        $receipt = Join-Path $bridge 'bridge-build.json'
        $build = Get-Content -LiteralPath $receipt -Raw | ConvertFrom-Json
        $components = foreach ($bits in 32,64) {
            foreach ($kind in 'DX10','WGL','VulkanWSI') {
                $component = Get-TestBridgeSourceComponent $CandidateDirectory $bits $kind -Offline
                if ($component.receiptSha256 -cne (Get-FileHash -LiteralPath $receipt).Hash) { throw 'Component build changed.' }
                if ($kind -eq 'VulkanWSI' -and 'VK_LAYER_NR_Nexus_WSI' -cnotin ($component.enable -split ',')) {
                    throw 'Missing explicit loader selection.'
                }
                $component
            }
        }
        $components | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $output 'verified-components.json')
        $key = 'nexus-wgl32.dll'
        Assert-InputRejected { Get-TestBridgeReceiptFile $bridge $build $key 64 } 'Unexpected Bridge image'
        $record = $build.files | Where-Object name -CEQ $key
        $original = $record.sha256
        $record.sha256 = 'bad digest'
        Assert-InputRejected { Get-TestBridgeReceiptFile $bridge $build $key 32 } 'changed Bridge input'
        $record.sha256 = $original
        $build.files += $record
        Assert-InputRejected { Get-TestBridgeReceiptFile $bridge $build $key 32 } 'duplicate'
    }
    # Change one byte without changing the length to exercise digest validation.
    foreach ($name in $lock.files.Keys) {
        $path = Join-Path $target $name
        $bytes = [IO.File]::ReadAllBytes($path)
        $bytes[0] = $bytes[0] -bxor 1
        [IO.File]::WriteAllBytes($path,$bytes)
        Assert-InputRejected { Get-OfficialReShadeInput $target } "modified official ReShade input: $name"
        $bytes[0] = $bytes[0] -bxor 1
        [IO.File]::WriteAllBytes($path,$bytes)
    }
    $mixed = Join-Path $target 'stage32'
    Register-TestDisposable $output $mixed 'mixed-layout-marker'
    [IO.File]::WriteAllText($mixed, '')
    Assert-InputRejected { Get-OfficialReShadeInput $target } 'Mixed official'
    $outcome = 'Passed'
} finally {
    Complete-TestOutput $output -Outcome $outcome
    $state = $global:NexusTestOutputs[$output]
    if ($state.cleanupErrors.Count -or (!$state.keepRawArtifacts -and $state.disposables.Count)) {
        throw "Temporary ReShade extraction cleanup failed at $output."
    }
}
Write-Host "STATIC: verified local full Add-on archive, image identities and negative controls at $output."
