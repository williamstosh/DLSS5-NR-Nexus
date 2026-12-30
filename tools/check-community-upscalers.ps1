#requires -Version 7.0
# Read only GitHub reference metadata. A changed HEAD calls for manual review.
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$catalog = Get-Content -LiteralPath "$PSScriptRoot/../docs/COMMUNITY_UPSCALERS.json" -Raw | ConvertFrom-Json
$targets = [ordered]@{}
foreach ($project in $catalog.projects) {
    if ($project.repository -cnotmatch '^[A-Za-z0-9-]+/[A-Za-z0-9_-][A-Za-z0-9_.-]*$') {
        throw "Invalid GitHub repository: $($project.repository)"
    }
    $targets.Add($project.repository, $project.revision)
    if ($project.PSObject.Properties['wikiRevision']) {
        $targets.Add("$($project.repository).wiki", $project.wikiRevision)
    }
}
if (!$targets.Count -or ($targets.Values | Where-Object { $_ -cnotmatch '^[a-f0-9]{40}$' } | Measure-Object).Count) {
    throw 'Empty catalog or invalid pinned revision.'
}

$failed = 0
foreach ($target in $targets.GetEnumerator()) {
    $url = "https://github.com/$($target.Key).git"
    $head = $null
    try {
        $reply = git -c http.followRedirects=false -c http.lowSpeedLimit=1 -c http.lowSpeedTime=20 -c credential.interactive=false ls-remote --exit-code $url HEAD
        if ($LASTEXITCODE -ne 0 -or $reply -isnot [string] -or $reply -cnotmatch '^([a-f0-9]{40})\tHEAD$') {
            throw 'Expected a single Git HEAD reference.'
        }
        $head = $Matches[1]
        $status = if ($head -ceq $target.Value) { 'unchanged' } else { 'review' }
    } catch {
        $failed++
        $status = 'error'
        Write-Warning "$url - $($_.Exception.Message)"
    }
    [pscustomobject]@{ Repository = $target.Key; Status = $status; Reviewed = $target.Value; Current = $head }
}
if ($failed) { throw "Failed to check $failed upstream reference(s)." }
