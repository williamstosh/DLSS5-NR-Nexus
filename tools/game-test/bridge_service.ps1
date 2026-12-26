# Accept an install from a live, caller-owned offline service session. This
# never adopts a game installation, an interrupted run, or an arbitrary folder.
function Open-InstalledSourceFixture([string]$Directory, [string]$PlanPath, [string]$Game) {
    $outer = Split-Path $Directory -Parent
    $id = Split-Path $outer -Leaf
    $planFile = [IO.Path]::GetFullPath($PlanPath, $project)
    if ($id -cnotmatch '^[a-f0-9]{32}$' -or (Split-Path $Directory -Leaf) -cne 'game' -or
        [IO.Path]::GetRelativePath($outer, $planFile) -cnotmatch '^evidence\\[a-z0-9-]+\\plan\.json$' -or
        !(Get-Variable NexusTestOutputs -Scope Global -ErrorAction SilentlyContinue) -or
        !$global:NexusTestOutputs.Contains($outer)) { throw 'Expected a live isolated service fixture.' }
    $lockFile = Join-Path $outer 'session.lock'
    Assert-TestArtifactPath $lockFile
    $lease = [IO.File]::Open($lockFile, 'Open', 'ReadWrite', 'None')
    try {
        foreach ($path in $planFile, "$outer/session.json", "$outer/artifact-lifecycle.json", "$outer/inputs.json") {
            Assert-TestArtifactPath $path
        }
        $marker = Get-Content -LiteralPath "$outer/artifact-lifecycle.json" -Raw | ConvertFrom-Json
        $session = Get-Content -LiteralPath "$outer/session.json" -Raw | ConvertFrom-Json
        $plan = Get-Content -LiteralPath $planFile -Raw | ConvertFrom-Json -AsHashtable
        $scenario = if ($Game -eq 'portal2-vulkan') { 'source-vk' } else { 'source-dx9' }
        if ($marker.schema -cne 'nr-nexus-test-output/1' -or $marker.status -cne 'Running' -or
            $marker.ownerPid -ne $PID -or $marker.runId -cne $global:NexusTestOutputs[$outer].runId -or
            $session.owner -cne $marker.runId -or $session.id -cne $id -or $session.scenario -cne $scenario -or
            $session.official -isnot [bool] -or !$session.official -or $session.pipeline -or
            $plan.schema -cne 'nr-nexus-rhi-source/1' -or $plan.owner -cne $session.owner -or
            $plan.id -cne $id -or $plan.gameRoot -ine $Directory -or $plan.scenario -cne $scenario -or
            $plan.source.game -cne $Game -or $plan.source.bits -ne 32 -or
            $plan.sessionSha256 -ine (Get-FileHash -LiteralPath "$outer/session.json").Hash -or
            $plan.inputsSha256 -ine (Get-FileHash -LiteralPath "$outer/inputs.json").Hash -or
            $plan.rhiSha256 -ine $session.rhiSha256 -or $plan.source.exeSha256 -ine $session.sourceExeSha256 -or
            $plan.source.exePath -ine $session.sourceExe) { throw 'Installed Bridge source plan or owner mismatch.' }
        $identity = [ordered]@{schema=$plan.schema; plan=$planFile; sha256=(Get-FileHash -LiteralPath $planFile).Hash
            session=$id; owner=$marker.runId}
        $names = @{}
        $receipts = @{'NR-Nexus-Carrier/rhi-bridge-install.json'=$plan.receiptSha256; 'rhi_install.txt'=$plan.manifestSha256}
        foreach ($data in $plan.synthetic,$plan.files,$plan.ini,$receipts) {
            foreach ($entry in $data.GetEnumerator()) {
                if ($entry.Value -notmatch '^[0-9a-f]{64}$' -or $entry.Key -match '(^/|[\\:]|(^|/)\.\.?(/|$))' -or
                    ($names.Contains($entry.Key) -and $names[$entry.Key] -ine $entry.Value)) {
                    throw "Invalid service file record: $($entry.Key)"
                }
                $names[$entry.Key] = $entry.Value
            }
        }
        $hashes = [ordered]@{}
        foreach ($item in Get-ChildItem -LiteralPath $Directory -Force -Recurse) {
            Assert-TestArtifactPath $item.FullName
            if ($item.PSIsContainer) { continue }
            $relative = [IO.Path]::GetRelativePath($Directory, $item.FullName).Replace('\','/')
            $hash = (Get-FileHash -LiteralPath $item.FullName).Hash
            if (!$names.Contains($relative) -or $hash -ine $names[$relative]) { throw "Unverified installed file: $relative" }
            $hashes[$relative] = $hash
        }
        if ($hashes.Count -ne $names.Count -or $plan.ini.Count -ne 2 -or $plan.synthetic.Count -ne 4 -or
            !$plan.ini.Contains('ReShade.ini') -or !$plan.ini.Contains('NR-Nexus-Carrier/ReShade.ini')) {
            throw 'The verified installation is incomplete.'
        }
        return @{lock=$lease; identity=$identity; hashes=$hashes}
    } catch {
        $lease.Dispose()
        throw
    }
}

function Resolve-InstalledBridgePath([string]$Relative) {
    if ($Relative -clike 'layer/*') { return $Relative.Replace('layer/', 'NR-Nexus-Carrier/Vulkan/') }
    return $Relative.Replace('VulkanWSI/x86/', 'NR-Nexus-Carrier/VulkanWSI/')
}
