#requires -Version 7.0
$ErrorActionPreference = 'Stop'
$check = "$PSScriptRoot/../tools/check-community-upscalers.ps1"
$docs = "$PSScriptRoot/../docs"
$data = Get-Content "$docs/COMMUNITY_UPSCALERS.json" -Raw | ConvertFrom-Json
$expected = @{}
foreach ($item in $data.projects) {
    if (!$item.upstream -or $item.install -notlike "https://github.com/$($item.repository)[/#]*" -or
        (!$item.games.Count -and !$item.catalog)) {
        throw "Missing upstream details for $($item.repository)"
    }
    if ($item.nexus -ne 'unknown' -and (!$item.evidence.result -or !$item.evidence.api -or
        $item.evidence.game -notin $item.games -or !(Test-Path -LiteralPath "$docs/$($item.evidence.source)" -PathType Leaf))) {
        throw "Missing in-game evidence for $($item.repository)"
    }
    $expected.Add("https://github.com/$($item.repository).git", $item.revision)
    if ($item.wikiRevision) {
        $expected.Add("https://github.com/$($item.repository).wiki.git", $item.wikiRevision)
    }
}

# Shadow Git only in this test script's scope. Never contact GitHub.
function git {
    $url = $args[-2]
    if (!$expected.ContainsKey($url) -or $args[-1] -ne 'HEAD' -or $args[-4] -ne 'ls-remote') {
        throw "Unexpected command: $args"
    }
    Set-Variable -Name LASTEXITCODE -Value 0 -Scope 1
    if ($url -like '*/Luma-Framework.wiki.git') {
        if ($simulateFailure) { return 'invalid reply' }
        return ('0' * 40 + "`tHEAD")
    }
    if ($simulateFailure -and $url -like '*/UnityUpscalerBridge.git') {
        Set-Variable -Name LASTEXITCODE -Value 128 -Scope 1
    }
    return "$($expected[$url])`tHEAD"
}

$simulateFailure = $false
$results = @(& $check)
$changed = @($results | Where-Object Status -eq 'review')
if ($results.Count -ne $expected.Count -or $changed.Count -ne 1 -or
    $changed[0].Repository -ne 'Filoppi/Luma-Framework.wiki' -or
    @($results | Where-Object Status -eq 'unchanged').Count -ne $expected.Count - 1) {
    throw 'The Wiki revision must be compared independently.'
}
$simulateFailure = $true
$failures = [Collections.Generic.List[object]]::new()
try {
    & $check 3>$null | Where-Object Status -eq 'error' | ForEach-Object { $failures.Add($_) }
    throw 'Expected a failed check.'
} catch {
    if ($_.Exception.Message -notlike 'Failed to check 2 upstream*' -or $failures.Count -ne 2) { throw }
}
"PASS: $($expected.Count) references, Wiki change, malformed reply and Git failure."
