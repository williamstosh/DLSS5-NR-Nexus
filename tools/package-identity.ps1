# A local deployment may share the PE's base SemVer with a released version.
# Keep that version truthful while recording that this package has no release tag.
function Assert-PackageIdentityMode([bool]$LocalDevelopment, [string]$ExpectedTag, [string]$LocalSourceCommit, [bool]$CI) {
    if ($LocalDevelopment -and ($ExpectedTag -or $CI)) {
        throw 'Local development packaging cannot be used for a tag or CI build.'
    }
    if ($LocalSourceCommit -and (-not $LocalDevelopment -or $LocalSourceCommit -cnotmatch '^[0-9a-f]{40}$')) {
        throw 'LocalSourceCommit requires LocalDevelopment and a full lowercase commit SHA.'
    }
}

function New-PackageIdentity($Version, [string]$PackagingCommit, [bool]$LocalDevelopment, [string]$LocalSourceCommit) {
    if (!$LocalDevelopment) {
        return [pscustomobject]@{
            Tag = $Version.Tag
            ArchiveStem = $Version.ArchiveStem
            Record = "Version: $($Version.Version)`nTag: $($Version.Tag)`nSource: $PackagingCommit`n"
        }
    }
    $source = if ($LocalSourceCommit) { $LocalSourceCommit } else { $PackagingCommit }
    [pscustomobject]@{
        Tag = 'unpublished'
        ArchiveStem = $Version.ArchiveStem + '-local-dev'
        Record = "Version: $($Version.Version)`nTag: unpublished`nSource: $source`nBuild: local development (unpublished)`nPackagingSource: $PackagingCommit`n"
    }
}
