function ConvertTo-NexusOfflineReadme([string]$Source) {
    # Keep live GitHub badges out of the offline documents.
    $Source = [regex]::Replace($Source, '(?ms)^<!-- github-badges:start -->\r?\n.*?^<!-- github-badges:end -->\r?\n(?:\r?\n)?', '')
    return $Source.Replace('<h1 align="center"><img src="docs/images/logo.svg" alt="NR-Nexus" width="680"></h1>', "# NR Nexus`n`n**DLSS Neural Rendering Add-on for ReShade**")
}
