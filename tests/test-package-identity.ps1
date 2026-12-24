$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '../tools/package-identity.ps1')

function Assert-Identity([bool]$Pass, [string]$Message) {
    if (!$Pass) { throw $Message }
}
function Assert-Rejected([scriptblock]$Call) {
    $rejected = $false
    try { & $Call } catch { $rejected = $true }
    Assert-Identity $rejected 'Incompatible packaging parameters were accepted.'
}
$version = [pscustomobject]@{ Version='2.1.0'; Tag='v2.1.0'; ArchiveStem='NR-Nexus-v2.1.0-12345678' }
$packaging = '1234567812345678123456781234567812345678'
$donor = 'abcdefabcdefabcdefabcdefabcdefabcdefabcd'

Assert-PackageIdentityMode $false $version.Tag '' $true
$release = New-PackageIdentity $version $packaging $false ''
Assert-Identity ($release.Record -ceq "Version: 2.1.0`nTag: v2.1.0`nSource: $packaging`n") 'Default release record changed.'
Assert-Identity ($release.Tag -ceq $version.Tag -and $release.ArchiveStem -ceq $version.ArchiveStem) 'Default release archive identity changed.'

Assert-PackageIdentityMode $true '' $donor $false
$local = New-PackageIdentity $version $packaging $true $donor
Assert-Identity ($local.Record -ceq "Version: 2.1.0`nTag: unpublished`nSource: $donor`nBuild: local development (unpublished)`nPackagingSource: $packaging`n") 'Local development record does not identify the donor and packaging source.'
Assert-Identity ($local.Tag -ceq 'unpublished' -and $local.ArchiveStem -ceq ($version.ArchiveStem + '-local-dev')) 'Local package could be confused with a tagged release.'
$localHead = New-PackageIdentity $version $packaging $true ''
Assert-Identity ($localHead.Record.Contains("Source: $packaging`n")) 'Local HEAD default is missing.'
Assert-Identity (@($local.Record -split "`n" | Where-Object { $_ -cmatch '^Version:' }).Count -eq 1) 'Installed-version parser requires exactly one base version.'
Assert-Rejected { Assert-PackageIdentityMode $true $version.Tag '' $false }
Assert-Rejected { Assert-PackageIdentityMode $true '' '' $true }
Assert-Rejected { Assert-PackageIdentityMode $false '' $donor $false }
Assert-Rejected { Assert-PackageIdentityMode $true '' 'bad-sha' $false }
Write-Host 'PASS package identity: release unchanged, local source/packaging receipts, parameter boundaries.'
