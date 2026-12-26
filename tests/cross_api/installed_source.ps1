[CmdletBinding()]
param([string]$OutputDirectory = (Join-Path $PSScriptRoot "../../tmp/cross-api/service-fixtures/$([guid]::NewGuid().ToString('N'))"))

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$project = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
. (Join-Path $project 'tests/test-support.ps1')
. (Join-Path $project 'tools/game-test/bridge_service.ps1')

$root = Initialize-TestOutput $OutputDirectory
$status = 'Failed'
try {
    $game = Join-Path $root 'game'
    $planFile = Join-Path $root 'evidence/0001-plan/plan.json'
    $owner = $global:NexusTestOutputs[$root].runId
    $id = Split-Path $root -Leaf
    $digest = '9' * 64
    $session = @{id=$id;owner=$owner;official=$true;pipeline=$false;scenario='source-dx9';rhiSha256=$digest
        sourceExe='mock';sourceExeSha256=$digest}
    function Write-FixtureData([string]$Path, [string]$Content) {
        [void][IO.Directory]::CreateDirectory((Split-Path $Path -Parent))
        Register-TestDisposable $root $Path
        [IO.File]::WriteAllText($Path, $Content)
        (Get-FileHash -LiteralPath $Path).Hash
    }
    $data = @{schema='nr-nexus-rhi-source/1';id=$id;owner=$owner;scenario='source-dx9';gameRoot=$game
        source=@{bits=32;game='portal2';exePath='mock';exeSha256=$digest};rhiSha256=$digest
        files=@{};synthetic=@{};ini=@{}}
    $data.sessionSha256 = Write-FixtureData "$root/session.json" ($session | ConvertTo-Json)
    $data.inputsSha256 = Write-FixtureData "$root/inputs.json" '[]'
    $data.receiptSha256 = Write-FixtureData "$game/NR-Nexus-Carrier/rhi-bridge-install.json" 'receipt'
    $data.manifestSha256 = Write-FixtureData "$game/rhi_install.txt" 'manifest'
    [void](Write-FixtureData "$root/session.lock" '')
    foreach ($name in 'ReShade.ini','NR-Nexus-Carrier/ReShade.ini') {
        $data.ini[$name] = Write-FixtureData (Join-Path $game $name) 'mock config'
    }
    foreach ($name in 'portal2.exe','bin/shaderapidx9.dll','bin/shaderapivk.dll','bin/dxvk_d3d9.dll') {
        $data.synthetic[$name] = Write-FixtureData (Join-Path $game $name) 'mock input'
    }
    $data.files['bin/d3d9.dll'] = Write-FixtureData "$game/bin/d3d9.dll" 'mock proxy'
    [void](Write-FixtureData $planFile ($data | ConvertTo-Json -Depth 5))
    function Assert-FixtureRejected([string]$Target, [string]$Pattern) {
        try { $opened = Open-InstalledSourceFixture $game $planFile $Target }
        catch {
            if ($_.Exception.Message -notmatch $Pattern) { throw }
            return
        }
        $opened.lock.Dispose()
        throw "Unexpectedly admitted $Target ($Pattern)."
    }
    $opened = Open-InstalledSourceFixture $game $planFile 'portal2'
    try {
        if ($opened.hashes.Count -ne 9 -or $opened.identity.owner -cne $owner -or
            (Resolve-InstalledBridgePath 'VulkanWSI/x86/file.dll') -cne 'NR-Nexus-Carrier/VulkanWSI/file.dll' -or
            (Resolve-InstalledBridgePath 'layer/ReShade32.dll') -cne 'NR-Nexus-Carrier/Vulkan/ReShade32.dll') {
            throw 'Wrong service fixture mapping.'
        }
        Assert-FixtureRejected portal2 'Open'
    } finally { $opened.lock.Dispose() }
    Assert-FixtureRejected portal2-vulkan 'plan or owner mismatch'
    $data.owner = '0' * 32
    [void](Write-FixtureData $planFile ($data | ConvertTo-Json -Depth 5))
    Assert-FixtureRejected portal2 'plan or owner mismatch'
    $data.owner = $owner
    $data.files['../other'] = $digest
    [void](Write-FixtureData $planFile ($data | ConvertTo-Json -Depth 5))
    Assert-FixtureRejected portal2 'Invalid service file'
    $data.files.Remove('../other')
    [void](Write-FixtureData $planFile ($data | ConvertTo-Json -Depth 5))
    [void](Write-FixtureData "$game/bin/d3d9.dll" 'changed')
    Assert-FixtureRejected portal2 'Unverified installed file'
    [void](Write-FixtureData "$game/bin/d3d9.dll" 'mock proxy')
    [void](Write-FixtureData "$game/other.dll" 'unexpected')
    Assert-FixtureRejected portal2 'Unverified installed file'
    Write-Host 'MOCK installed Source fixture hashes, lock, scope, paths and owner passed.'
    $status = 'Passed'
} finally {
    Complete-TestOutput $root -Outcome $status
}
