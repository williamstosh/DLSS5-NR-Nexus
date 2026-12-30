#Requires -Version 7.1
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateSet('Inspect','Install','Update','Uninstall','Recover','LaunchVulkan')][string]$Action,
    [Parameter(Mandatory)][string]$GameExe,
    [ValidateSet('Auto','D3D9','D3D10','D3D11','D3D12','OpenGL','Vulkan')][string]$Api = 'Auto',
    [string]$PackageRoot = (Split-Path -Parent $PSScriptRoot),
    [string]$RhiStage,
    [string]$RhiRuntimeCache,
    [Alias('OfficialDirectory')][string]$OfficialInputDirectory,
    [Alias('SetupPath')][string]$OfficialSetupPath,
    [string[]]$GameArguments = @(),
    [switch]$Json,
    [switch]$WhatIf,
    [string]$TestStoreRoot,
    [ValidateSet('Follow','Borderless','Auto')][string]$FullscreenMode,
    [ValidateSet('ddraw','dx2','dx3','dx5','dx6','dx7','dx8','dx8.1','dx9','glide','glide2','glide3')][string]$LegacyApi,
    [ValidateSet('d3d8to9','DXVK','dgVoodoo')][string]$Adapter,
    [ValidateSet('dgvoodoo-dx11','dgvoodoo-glide-dx11','d3d8to9','dxvk-dx8','dgvoodoo-dx12','dgvoodoo-glide-dx12','dgvoodoo-dx9-dx11','dgvoodoo-dx9-dx12')][string]$GraphicsRoute,
    [string]$ConverterCache,
    [string]$ConverterArchive,
    [switch]$AcceptDependencies,
    [string]$ExpectedPlan,
    [ValidateSet('Download','ConverterFirst','ConverterLast','BridgeFirst','BeforeCommit','AfterCommit')][string]$TestFailureStep,
    [switch]$TestInterrupt
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot '../Vulkan/GameFiles.ps1')
. (Join-Path $PSScriptRoot 'Inspect.ps1')

function Get-BridgeHashTable($Object) {
    if ($Object -is [Collections.IDictionary]) { return $Object }
    return ($Object | ConvertTo-Json -Depth 8 | ConvertFrom-Json -AsHashtable)
}

# A separate receipt records the converter, not a ReShade proxy. Validate the
# complete declared member set before admitting its paths to the shared journal.
function Assert-BridgeDependencyRecord($Dependency) {
    if (!$Dependency -or $Dependency.exe -ine $exe -or $Dependency.bits -notin 32,64 -or
        $Dependency.owner -ne 'created-for-this-install' -or $Dependency.operation -notmatch '^[0-9a-f]{32}$') {
        throw 'Invalid Bridge converter ownership record.'
    }
    $expected = Get-BridgeLegacyHashes $Dependency.adapter $Dependency.bits
    $asset = Get-BridgeConverterAsset $Dependency.adapter
    if ($Dependency.version -ne $asset.version) { throw 'Unexpected owned converter version.' }
    $files = Get-BridgeHashTable $Dependency.hashes
    $glides = @($files.Keys | Where-Object { $_ -in 'glide.dll','glide2x.dll','glide3x.dll' })
    $members = @(Get-BridgeRouteMembers $Dependency.api $Dependency.adapter $Dependency.bits $Dependency.renderer $glides)
    $route = switch ($Dependency.adapter) {
        'dgVoodoo' {
            $prefix = if ($Dependency.api -like 'glide*') { 'dgvoodoo-glide-' } elseif ($Dependency.api -eq 'dx9') { 'dgvoodoo-dx9-' } else { 'dgvoodoo-' }
            $prefix + $Dependency.renderer.ToLowerInvariant().Replace('d3d','dx')
        }
        'd3d8to9' { 'd3d8to9' }
        'DXVK' { 'dxvk-dx8' }
    }
    if ($Dependency.route -ne $route -or ($Dependency.adapter -eq 'DXVK' -and $Dependency.api -notin 'dx8','dx8.1')) { throw 'Unexpected owned converter route.' }
    if ($Dependency.adapter -eq 'dgVoodoo') { $members += 'dgVoodoo.conf' }
    if ($members.Count -ne $files.Count -or @($members | Where-Object { !$files.Contains($_) }).Count) {
        throw 'Unexpected owned converter members.'
    }
    foreach ($name in $members) {
        if ($files[$name] -notmatch '^[0-9a-f]{64}$' -or ($name -like '*.dll' -and $files[$name] -ine $expected[$name])) {
            throw "Unexpected owned converter hash. $name"
        }
    }
    return $files
}

function Get-BridgeConverterDestination([string]$Relative, $Dependency) {
    $files = Assert-BridgeDependencyRecord $Dependency
    if (!$files.Contains($Relative)) { throw "Unexpected converter destination $Relative" }
    return Get-NexusFullPath (Join-Path $gameDir $Relative)
}

function Get-BridgeConverterInputs($Plan, [string]$Archive, [string]$Stage) {
    $asset = $Plan.asset
    if ((Get-NexusHash $Archive) -ine $asset.sha256 -or (Get-Item -LiteralPath $Archive).Length -ne $asset.bytes) {
        throw "Converter archive verification failed: $($asset.name)"
    }
    [void][IO.Directory]::CreateDirectory($Stage)
    $zip = if ($asset.format -eq 'zip') { [IO.Compression.ZipFile]::OpenRead($Archive) }
    try {
        foreach ($member in $Plan.members) {
            $target = Join-Path $Stage $member.name
            switch ($asset.format) {
                'zip' {
                    $entries = @($zip.Entries | Where-Object FullName -CEQ $member.entry)
                    if ($entries.Count -ne 1) { throw "Missing or ambiguous converter member $($member.entry)" }
                    [IO.Compression.ZipFileExtensions]::ExtractToFile($entries[0], $target)
                }
                'tar.gz' {
                    # Only extract the exact selected member from the digest-pinned archive.
                    $start = [Diagnostics.ProcessStartInfo]::new((Join-Path $env:SystemRoot 'System32/tar.exe'))
                    $start.UseShellExecute = $false; $start.RedirectStandardOutput = $true
                    foreach ($arg in '-xOf', $Archive, $member.entry) { $start.ArgumentList.Add($arg) }
                    $process = [Diagnostics.Process]::Start($start)
                    try {
                        $stream = [IO.File]::Create($target)
                        try { $process.StandardOutput.BaseStream.CopyTo($stream) } finally { $stream.Dispose() }
                        $process.WaitForExit()
                        if ($process.ExitCode) { throw "Cannot extract converter member $($member.entry)" }
                    } finally { $process.Dispose() }
                }
                'dll' { [IO.File]::Copy($Archive, $target) }
                default { throw 'Unsupported converter archive format.' }
            }
            if ((Get-NexusHash $target) -ine $member.sha256 -or (Get-BridgeImage $target -Dll).bits -ne $Plan.legacy.bits) {
                throw "Converter member verification failed: $($member.name)"
            }
        }
        if ($Plan.configName) { [IO.File]::WriteAllText((Join-Path $Stage $Plan.configName), $converterConfig) }
        $actual = Get-BridgeLegacyAdapter $Stage $Plan.legacy.bits $Plan.legacy.api $Plan.legacy.adapter $Plan.renderer @($Plan.members.name)
        foreach ($name in $Plan.legacy.hashes.Keys) {
            if ($actual.hashes[$name] -ine $Plan.legacy.hashes[$name]) { throw "Staged graphics adapter changed. $name" }
        }
    } finally { if ($zip) { $zip.Dispose() } }
}

function Invoke-BridgeTestPoint([string]$Step) {
    if ($TestFailureStep -eq $Step) { throw "Test interruption at $Step" }
}

function Get-BridgeDestination([string]$Relative) {
    Assert-BridgeRelativePath $Relative
    if ($Relative -cnotin 'ReShade.ini','d3d9.dll','d3d11.dll','dxgi.dll','opengl32.dll','renodx-dlss5-bridge.addon32',
            'renodx-dlss5-bridge.addon64','nexus-dx10.dll','nexus-wgl32.dll','nexus-wgl64.dll' -and
        $Relative -cnotmatch '^bin/(win64/)?(d3d9|d3d11|dxgi)\.dll$' -and
        $Relative -cnotmatch '^NR-Nexus-Carrier/(NR-Nexus/.+|licenses/.+|reshade-shaders/Shaders/NR Nexus\.fx|Vulkan/ReShade(32|64)\.(dll|json)|VulkanWSI/nexus-vulkan-wsi(32|64)\.(dll|json)|renodx-dlss5\.addon64|ReShade\.ini|dxgi\.dll|nexus-carrier\.exe)$') {
        throw "Unexpected bridge destination $Relative"
    }
    return Get-NexusFullPath (Join-Path $gameDir $Relative)
}

function Assert-BridgeConfig([string]$Path, [string]$Addon, [string]$ProxyBase, [string]$PreviousBase) {
    $disabled = @(Get-NexusIniValue $Path 'ADDON' 'DisabledAddons' -AsList)
    $target = Get-NexusIniValue $Path 'ADDON' 'AddonPath'
    $base = Get-NexusIniValue $Path 'INSTALL' 'BasePath'
    if (($base -and $base.Replace('\','/') -cne $ProxyBase -and $base -cne $PreviousBase) -or
        ($target -and $target.TrimEnd('/','\') -ne '.') -or
        @($disabled | Where-Object { $_ -match '^NR Nexus($|[ @])' -or $_ -like "*@$Addon" }).Count) {
        throw "Non-default ReShade paths or a disabled add-on require manual review in $Path"
    }
}

function Show-BridgeNotices([string[]]$Modules, [string]$Proxy) {
    if ($Json) { return }
    if ($bridgeDisabled) {
        Write-Warning 'Bridge is disabled by [NR-Nexus-Bridge] Enabled=0 in the game ReShade.ini. The setting will be preserved.'
    }
    if ($Modules.Count) {
        $choice = if ($Proxy) { "Using $Proxy beside the EXE. Verify that the game loads it." }
            else { 'Select the game renderer with -Api.' }
        Write-Warning "No matching Direct3D import in $($Modules -join ', '). $choice"
    }
}

function Test-BridgeRendererFolder([string]$Directory) {
    foreach ($file in 'd3d9.dll','d3d11.dll','dxgi.dll','shaderapidx9.dll','shaderapidx11.dll','rendersystemdx11.dll','shaderapivk.dll') {
        if ([IO.File]::Exists((Join-Path $Directory $file))) { return $true }
    }
    return $false
}

function Test-BridgeRendererArgument([string]$Module, [string]$Renderer, [string]$WorkingDirectory) {
    if (!$Module) { return $false }
    $name = [IO.Path]::GetFileName($Renderer)
    $stem = [IO.Path]::GetFileNameWithoutExtension($name)
    # Bare module names use the engine's search path. A directory in the
    # argument instead selects a specific image, possibly of the other bitness.
    if ($Module -in $stem,$name) { return $true }
    if ([IO.Path]::GetFileName($Module) -ieq $stem) { $Module += '.dll' }
    return [string]::Equals([IO.Path]::GetFullPath($Module, $WorkingDirectory),
        [IO.Path]::GetFullPath($Renderer, $WorkingDirectory), [StringComparison]::OrdinalIgnoreCase)
}

function Test-BridgeWglReference([string]$Entry) {
    # LoadLibraryEx can supply the extension. Detect aliases before requiring
    # the exact filename. ReShade preserves spaces inside a comma-separated list.
    return $Entry.Trim() -match '(^|[/\\])nexus-wgl(32|64)(\.dll)?$'
}

function Assert-BridgeRhiUnchanged {
    if (Get-BridgeRhiMarker $gameDir ([bool]$LegacyApi)) { throw 'RHI owns the existing graphics installation.' }
    foreach ($record in $ownership.records) {
        if ((Get-NexusHash $record.path) -ine $record.hash -or [IO.Directory]::Exists($record.path)) {
            throw 'RHI ownership changed during this operation. Close RHI before retrying. Use Recover if a journal remains.'
        }
    }
}

function Select-BridgeHost([string]$Relative, [string]$Name, $Fallback) {
    if ($officialFiles.ContainsKey($Name)) { return $officialFiles[$Name] }
    if ($schema -eq 2 -and $old.ContainsKey($Relative) -and
        $old[$Relative].hash -ieq $payload.official.files[$Name].sha256) {
        $path = Get-BridgeDestination $Relative
        if ((Get-NexusHash $path) -ieq $old[$Relative].hash) {
            return [pscustomobject]@{source=$path;hash=$old[$Relative].hash;origin='InstalledOfficial'}
        }
    }
    return $Fallback
}

function Assert-BridgeAdapterUnchanged([switch]$BeforeDeployment) {
    if ($externalProxy -and (Get-NexusHash (Get-BridgeDestination $externalProxy)) -ine $externalHash) {
        throw "Existing official ReShade changed during deployment. $externalProxy"
    }
    foreach ($inputAdapter in $legacy, $renderer) {
        if (!$inputAdapter) { continue }
        foreach ($name in $inputAdapter.hashes.Keys) {
            $path = Get-NexusFullPath (Join-Path $gameDir $name)
            $expected = if ($BeforeDeployment -and $freshDependency -and $inputAdapter -eq $legacy) { $null } else { $inputAdapter.hashes[$name] }
            if ((Get-NexusHash $path) -ine $expected -or [IO.Directory]::Exists($path)) { throw "Graphics adapter changed during deployment. $name" }
        }
    }
}

function Assert-BridgeGraphicsHosts([string]$SelectedApi) {
    $conflicts = @('dxgi.dll','d3d9.dll','d3d10.dll','d3d10_1.dll','d3d11.dll','d3d12.dll','opengl32.dll','dinput8.dll','ddraw.dll',
        'ReShade.dll','ReShade64.dll','ReShade32.dll','renodx-dlss5.addon64','renodx-dlss5.addon32',
        'renodx-dlss5-bridge.addon32','renodx-dlss5-bridge.addon64','NR-Nexus',
        'nexus-dx10.dll','nexus-wgl32.dll','nexus-wgl64.dll')
    # Some games ship several renderers. An extra legacy filename by itself
    # doesn't identify a converter or tell us which output the game uses.
    $converter = switch ($SelectedApi) {
        'D3D9' { if ($image.bits -eq 32 -and !($renderer -and $renderer.nested)) { 'd3d8to9' } }
        'Vulkan' { 'DXVK' }
        { $_ -in 'D3D11','D3D12' } { 'dgVoodoo' }
    }
    if ($converter) {
        $known = Get-BridgeLegacyHashes $converter $image.bits
        foreach ($name in $known.Keys) {
            if ($old.ContainsKey($name) -or ($legacy -and $legacy.hashes.ContainsKey($name))) { continue }
            $path = Join-Path $gameDir $name
            if ([IO.File]::Exists($path) -and (Get-NexusHash (Get-NexusFullPath $path)) -ieq $known[$name]) {
                throw "Detected $converter $name outside the selected route. Check -LegacyApi, -Adapter and -Api."
            }
        }
    }
    if ($renderer -and $renderer.nested) {
        $conflicts += @($conflicts + @('ReShade.ini','GShade.ini') | ForEach-Object { "$($renderer.prefix)$_" })
    }
    foreach ($name in $conflicts) {
        if ($name -eq $externalProxy) { continue }
        if ($legacy -and $legacy.hashes.ContainsKey($name)) {
            if ($old.ContainsKey($name)) { throw "A bridge file cannot also be a graphics adapter. $name" }
            continue
        }
        if (!$old.ContainsKey($name) -and (Test-Path -LiteralPath (Join-Path $gameDir $name))) {
            throw "Existing graphics host or installation found. Keep using its manager or remove it first. $name"
        }
    }
}

# Keep all other INI bytes intact, including a UTF-8 BOM and mixed line endings.
# Each additional edit works on the same in-memory plan, using the original file hash.
function Edit-BridgeIniKey([string]$Path, [string]$Section, [string]$Key, [string]$Value, [string]$Remove,
                           [string]$Text, [string]$PreviousLine, [switch]$Read) {
    $before = $null
    if (!$PSBoundParameters.ContainsKey('Text')) {
        $bytes = [IO.File]::ReadAllBytes($Path)
        $before = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($bytes))
        $text = [Text.UTF8Encoding]::new($false,$true).GetString($bytes)
    }
    $bom = if ($text.StartsWith([char]0xfeff)) { [string][char]0xfeff } else { '' }
    $lines = [Collections.Generic.List[string]]::new()
    $lines.AddRange([regex]::Split($text.Substring($bom.Length),'(?<=\n)'))
    $newline = if ($text.Contains("`n") -and !$text.Contains("`r`n")) { "`n" } else { "`r`n" }
    $header = $index = -1
    $active = $false
    for ($i = 0; $i -lt $lines.Count; ++$i) {
        if ($lines[$i] -match '^\s*\[([^\]]+)\]\s*$') {
            $active = $Matches[1] -ieq $Section
            if ($active) { $header = $i }
        } elseif ($active -and $lines[$i] -match ('^\s*' + [regex]::Escape($Key) + '\s*=(.*?)(\r?\n)?$')) {
            if ($index -ge 0) { throw "Ambiguous $Key in $Path" }
            $index = $i
            $oldValue = $Matches[1].Trim()
        }
    }
    if ($Read) {
        if ($index -ge 0) { return $oldValue }
        return
    }
    $added = 'Key'
    if ($Remove) {
        if ($index -lt 0 -or $oldValue -cne $Value) { return }
        if ($Remove -eq 'Replace') {
            if ($PreviousLine -notmatch ('^[ \t]*' + [regex]::Escape($Key) + '[ \t]*=[^\r\n]*$')) {
                throw 'Invalid Bridge INI restoration record.'
            }
            $lines[$index] = $PreviousLine + ($lines[$index] -replace '^[^\r\n]*','')
            return [pscustomobject]@{text=$bom + ($lines -join '')}
        }
        $lines.RemoveAt($index)
        if ($Remove -eq 'Section' -and $header -eq $index - 1 -and
            ($index -eq $lines.Count -or !$lines[$index] -or $lines[$index] -match '^\s*\[')) {
            $lines.RemoveAt($header)
        } elseif ($Remove -eq 'End' -and $header -eq $index - 1 -and $index -eq $lines.Count) {
            $lines[$header] = $lines[$header].TrimEnd("`r","`n")
        }
    } elseif ($index -ge 0) {
        if ($Key -eq 'BasePath') { throw "Existing BasePath requires manual review in $Path" }
        if ($oldValue -ceq $Value) { return }
        $added = 'Replace'
        $PreviousLine = $lines[$index] -replace '[\r\n]+$',''
        $lines[$index] = "$Key=$Value" + $lines[$index].Substring($lines[$index].TrimEnd("`r","`n").Length)
    } elseif ($header -lt 0) {
        $added = 'Section'
        $lines.Insert(0, "[$Section]$newline$Key=$Value$newline")
    } elseif (!$lines[$header].EndsWith("`n")) {
        $added = 'End'
        $lines[$header] += "$newline$Key=$Value"
    } else {
        $lines.Insert($header + 1, "$Key=$Value$newline")
    }
    return [pscustomobject]@{before=$before; text=$bom + ($lines -join ''); added=$added; previousLine=$PreviousLine}
}

# Undo only keys still containing our exact value. Never take ownership of the
# surrounding INI or of the other DLLs in the player's early-load list.
function Get-BridgeHookPlan([string]$Text, [object[]]$Previous, [string]$Delegate, [string]$Early, [bool]$Updating) {
    $edits = @()
    $keepProxy = $false
    foreach ($row in $Previous) {
        if ($row.added -notin 'Replace','Key','Section','End' -or
            !(($row.section -ceq 'PROXY' -and (
                ($row.key -ceq 'EnableProxyLibrary' -and $row.value -ceq '1') -or
                ($row.key -ceq 'ProxyLibrary' -and $row.value -cmatch '^nexus-(dx10|wgl32|wgl64)\.dll$'))) -or
              ($row.section -ceq 'ADDON' -and $row.key -ceq 'LoadFromDllMain' -and
                $row.value -cmatch '^(?:[^\r\n]*,)?nexus-wgl(32|64)\.dll$'))) {
            throw 'Invalid Bridge proxy configuration record.'
        }
        $current = Edit-BridgeIniKey $ini $row.section $row.key -Text $Text -Read
        if ($current -cne $row.value) {
            if ($row.section -eq 'ADDON' -and $current) {
                # A different add-on may have extended the list since installation.
                # Retire our one literal item without unescaping the other paths.
                $owned = $row.value.Split(',')[-1]
                $entries = $current.Replace(',,',[string][char]0).Split(',')
                $keep = @($entries | Where-Object { $_.Trim() -ine $owned })
                if ($keep.Count -eq $entries.Count - 1 -and $keep.Count) {
                    $remaining = ($keep -join ',').Replace([string][char]0,',,')
                    $Text = (Edit-BridgeIniKey $ini $row.section $row.key $remaining -Text $Text).text
                    continue
                }
            }
            if ($Updating) { throw "Bridge setting changed. Review $($row.key) in ReShade.ini before updating." }
            if ($row.section -eq 'PROXY') { $keepProxy = $true }
        }
    }
    for ($i = $Previous.Count - 1; $i -ge 0; --$i) {
        $row = $Previous[$i]
        if ($keepProxy -and $row.section -eq 'PROXY') { continue }
        $undo = Edit-BridgeIniKey $ini $row.section $row.key $row.value $row.added -Text $Text -PreviousLine $row.previousLine
        if ($undo) { $Text = $undo.text }
    }
    $settings = @()
    if ($Delegate) {
        $existing = Edit-BridgeIniKey $ini 'PROXY' 'ProxyLibrary' -Text $Text -Read
        if ($existing -and $existing -ine $Delegate) { throw 'A third-party ProxyLibrary is already configured in ReShade.ini.' }
        $settings += @{section='PROXY';key='EnableProxyLibrary';value='1'}
        $settings += @{section='PROXY';key='ProxyLibrary';value=$Delegate}
    }
    if ($Early) {
        # The early loader uses the same AddonPath as normal add-on discovery.
        # Reject ambiguous declarations even when the first one is the default.
        $addonPath = Edit-BridgeIniKey $ini 'ADDON' 'AddonPath' -Text $Text -Read
        if ($addonPath -and $addonPath.TrimEnd('/','\') -ne '.') {
            throw 'Non-default ReShade AddonPath requires manual review.'
        }
        $existing = Edit-BridgeIniKey $ini 'ADDON' 'LoadFromDllMain' -Text $Text -Read
        $entries = @()
        if ($existing) { $entries = $existing.Replace(',,',[string][char]0).Split(',') }
        $earlyEntries = @($entries | Where-Object { Test-BridgeWglReference $_ })
        if ($earlyEntries.Count -gt 1 -or ($earlyEntries.Count -and $earlyEntries[0] -ine $Early)) {
            throw 'Conflicting WGL early-load setting in ReShade.ini.'
        }
        if (!$Delegate -and (Test-BridgeWglReference (Edit-BridgeIniKey $ini 'PROXY' 'ProxyLibrary' -Text $Text -Read))) {
            throw 'This renderer uses LoadFromDllMain only. Remove the conflicting WGL ProxyLibrary in ReShade.ini.'
        }
        if ($Early -notin $entries) {
            if ($existing -and $existing.Replace(',,','').EndsWith(',')) { throw 'Ambiguous LoadFromDllMain list in ReShade.ini.' }
            $settings += @{section='ADDON';key='LoadFromDllMain';value=if ($existing) { "$existing,$Early" } else { $Early }}
        }
    }
    foreach ($setting in $settings) {
        $edit = Edit-BridgeIniKey $ini @setting -Text $Text
        if ($edit) {
            $Text = $edit.text
            $setting.added = $edit.added
            $setting.previousLine = $edit.previousLine
            $edits += $setting
        }
    }
    return [pscustomobject]@{text=$Text;edits=$edits}
}

function Invoke-BridgeManagement {
    if (!$IsWindows -or ![Environment]::Is64BitOperatingSystem -or ![IO.Path]::IsPathFullyQualified($GameExe) -or
        [IO.Path]::GetExtension($GameExe) -ine '.exe') {
        throw 'Select the full path to a game EXE on 64-bit Windows.'
    }
    $exe = Get-NexusFullPath $GameExe
    $gameDir = [IO.Path]::GetDirectoryName($exe)
    $carrierDir = Get-NexusFullPath (Join-Path $gameDir 'NR-Nexus-Carrier')
    if (($RhiStage -and $RhiRuntimeCache) -or (($RhiStage -or $RhiRuntimeCache) -and $Action -notin 'Install','Update')) {
        throw 'Use only one of -RhiStage or -RhiRuntimeCache for Install or Update.'
    }
    if (($OfficialInputDirectory -and $OfficialSetupPath) -or
        (($OfficialInputDirectory -or $OfficialSetupPath) -and $Action -notin 'Install','Update')) {
        throw 'Supply only one official full Add-on input for Install or Update.'
    }
    if ($FullscreenMode -and $Action -notin 'Install','Update') {
        throw 'Use -FullscreenMode only for Install or Update.'
    }
    if (($LegacyApi -or $Adapter) -and (!$LegacyApi -or !$Adapter -or $Api -eq 'Auto' -or
            $Action -notin 'Inspect','Install','Update')) {
        throw 'Specify -LegacyApi, -Adapter and the output -Api together for Inspect, Install or Update.'
    }
    if ($GraphicsRoute -and ($LegacyApi -or $Adapter -or $Api -ne 'Auto' -or $Action -notin 'Inspect','Install')) {
        throw 'Use -GraphicsRoute for an automatic Inspect or new Install, not with explicit API parameters.'
    }
    if (($TestFailureStep -or $TestInterrupt) -and (!$TestStoreRoot -or $Action -ne 'Install' -or $WhatIf)) {
        throw 'Fault injection requires an isolated install fixture.'
    }
    $legacy = $null
    $freshDependency = $null
    $preparation = $null
    $converterConfig = ''
    $autoPlan = $null
    $builtInDxvk = $false
    $needImports = $Action -eq 'Inspect' -or ($Action -eq 'Install' -and $Api -eq 'Auto')
    $image = Get-BridgeImage $exe -InspectImports:$needImports
    $exeHash = Get-NexusHash $exe
    $includeBin = $Action -eq 'Recover' -or (Test-BridgeRendererFolder (Join-Path $gameDir 'bin'))
    $includeWin64 = $Action -eq 'Recover' -or ($image.bits -eq 64 -and (Test-BridgeRendererFolder (Join-Path $gameDir 'bin/win64')))
    $ownership = Read-BridgeRhiOwnership $gameDir -IncludeBin:$includeBin -IncludeWin64:$includeWin64
    $graphicsLinks = Read-BridgeGraphicsLinks $gameDir $ownership $Action
    $marker = Get-BridgeRhiMarker $gameDir ([bool]$LegacyApi)
    if ($marker) { $ownership.method = $marker }
    $renderer = $null
    $unresolved = @{}
    $modules = @()
    if ($needImports -and !$LegacyApi) {
        $hints = @{}
        foreach ($candidate in 'D3D9','D3D11') {
            if ($Api -notin 'Auto',$candidate) { continue }
            $hint = Get-BridgeSourceRenderer $gameDir $image.bits $candidate -Unresolved $unresolved -Optional:($Api -eq 'Auto' -and $candidate -notin $image.candidates)
            if ($hint) {
                $hints[$candidate] = $hint
                if ($candidate -notin $image.candidates) { $image.candidates += $candidate }
            }
        }
        if ($Api -ne 'Auto') { $renderer = $hints[$Api] }
        elseif ($image.candidates.Count -eq 1) { $renderer = $hints[$image.candidates[0]] }
    }
    $rendererHint = [bool]$renderer
    if ($Action -ne 'Recover') { $ini = Get-BridgeDestination 'ReShade.ini' }
    $bridgeDisabled = if ($Action -in 'Inspect','Install','Update','LaunchVulkan') {
        (Get-NexusIniValue $ini 'NR-Nexus-Bridge' 'Enabled') -match '^-?0+$'
    }
    $addon = if ($image.bits -eq 32) { 'renodx-dlss5-bridge.addon32' } else { 'renodx-dlss5-bridge.addon64' }
    $compatibility = Get-NexusFullPath (Join-Path $PackageRoot 'Vulkan/Compatibility.ini')
    if ($Action -eq 'Inspect' -and ![IO.File]::Exists($compatibility) -and
        $PackageRoot -eq (Split-Path -Parent $PSScriptRoot)) {
        # In a source checkout the table is an input to the Vulkan package.
        $compatibility = Get-NexusFullPath (Join-Path $PackageRoot 'installer/data/Compatibility.ini')
    }
    if ($Action -in 'Inspect','Install','Update','LaunchVulkan' -and ![IO.File]::Exists($compatibility)) {
        throw 'Missing ReShade compatibility list.'
    }
    $banned = (Get-NexusIniValue $compatibility ([IO.Path]::GetFileName($exe)) 'Banned') -eq '1'
    if ($needImports -and $Api -eq 'Auto' -and !$image.candidates.Count -and !$ownership.method -and !$banned) {
        $renderer = Get-BridgeSourceRenderer $gameDir $image.bits Vulkan
        if ($renderer) {
            $rendererHint = $true
            $image.candidates += 'Vulkan'
        }
    }
    $store = Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'NR-Nexus/BridgeInstaller'
    if ($TestStoreRoot) {
        $sandbox = (Get-NexusFullPath $TestStoreRoot).TrimEnd('\')
        if (!$exe.StartsWith("$sandbox\", [StringComparison]::OrdinalIgnoreCase) -or
            ($Action -eq 'LaunchVulkan' -and !$WhatIf)) { throw 'Test isolation requires a local fixture. Launch is disabled.' }
        $store = Join-Path $sandbox 'state'
    }
    $key = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($gameDir.ToUpperInvariant())))
    $stateRoot = Get-NexusFullPath (Join-Path $store $key)
    $ledger = Get-NexusFullPath (Join-Path $stateRoot 'ledger.json')
    $journalPath = Get-NexusFullPath (Join-Path $stateRoot 'journal.json')
    if ($ConverterCache -and ![IO.Path]::IsPathFullyQualified($ConverterCache)) { throw 'Use an absolute converter cache path.' }
    if ($ConverterArchive -and ![IO.Path]::IsPathFullyQualified($ConverterArchive)) { throw 'Use an absolute converter archive path.' }
    $cache = Get-NexusFullPath $(if ($ConverterCache) { $ConverterCache } else { Join-Path $store 'Converters' })
    foreach ($sourcePath in @($cache) + @(if ($ConverterArchive) { Get-NexusFullPath $ConverterArchive })) {
        if ($sourcePath -ieq $gameDir -or $sourcePath.StartsWith("$gameDir\", [StringComparison]::OrdinalIgnoreCase) -or
            $gameDir.StartsWith($sourcePath.TrimEnd('\') + '\', [StringComparison]::OrdinalIgnoreCase)) {
            throw 'Converter inputs must be outside the game directory.'
        }
        if ($TestStoreRoot -and $sourcePath -eq $cache -and !$cache.StartsWith("$sandbox\",[StringComparison]::OrdinalIgnoreCase)) { throw 'Test converter cache must be within the sandbox.' }
    }
    if ($Action -in 'Inspect','Install' -and $Api -eq 'Auto' -and !$LegacyApi -and !$ownership.method -and !$banned -and
        ($Action -eq 'Inspect' -or ![IO.File]::Exists($ledger))) {
        $autoPlan = Get-BridgeAutomaticPlan $gameDir $image $Api $LegacyApi $Adapter -Unresolved $unresolved -GraphicsRoute $GraphicsRoute
        if ($autoPlan.legacy) {
            $convertedMarker = Get-BridgeRhiMarker $gameDir $true
            if ($convertedMarker -and $convertedMarker -ne 'rhi_install.txt') { $ownership.method = $convertedMarker }
        }
        if ($autoPlan.action -eq 'install') {
            $archive = Get-NexusFullPath $(if ($ConverterArchive) { $ConverterArchive } else { Join-Path $cache $autoPlan.asset.name })
            $cached = [IO.File]::Exists($archive) -and (Get-NexusHash $archive) -ieq $autoPlan.asset.sha256 -and
                (Get-Item -LiteralPath $archive).Length -eq $autoPlan.asset.bytes
            $autoPlan | Add-Member -NotePropertyName archivePath -NotePropertyValue $archive
            $autoPlan | Add-Member -NotePropertyName cached -NotePropertyValue $cached
            $autoPlan | Add-Member -NotePropertyName archiveStatus -NotePropertyValue $(if ($cached) { 'VerifiedCache' } elseif ([IO.File]::Exists($archive)) { 'InvalidArchive' } else { 'Missing' })
            $autoPlan | Add-Member -NotePropertyName downloadBytes -NotePropertyValue $(if ($cached) { 0 } else { $autoPlan.asset.bytes })
        }
    }
    if ($Action -eq 'Inspect') {
        $selected = if ($Api -ne 'Auto') { $Api }
            elseif ($image.candidates.Count -eq 1 -and !$unresolved.ContainsKey($image.candidates[0])) { $image.candidates[0] }
        if ($LegacyApi -and !$ownership.method -and !$banned) {
            $legacy = Get-BridgeLegacyAdapter $gameDir $image.bits $LegacyApi $Adapter $selected
        }
        if ($autoPlan) { $selected = $autoPlan.renderer; $legacy = $autoPlan.legacy }
        if ($selected -eq 'Vulkan' -and !$legacy -and !$ownership.method -and !$banned) {
            if (!$renderer) { $renderer = Get-BridgeSourceRenderer $gameDir $image.bits Vulkan }
            $builtInDxvk = $renderer -and $renderer.builtInDxvk
        }
        if (!$selected) { $modules = @($unresolved.Values | ForEach-Object { $_ } | Sort-Object) }
        elseif ($unresolved.ContainsKey($selected)) { $modules = $unresolved[$selected] }
        $proxy = Get-BridgeProxy $selected $renderer
        Show-BridgeNotices $modules $proxy
        $installation = [pscustomobject]@{status='NotInstalled';version='';api='';startup='';pending=$false;source='';sourceConfig=$ini;carrierConfig=(Join-Path $carrierDir 'ReShade.ini');installedAddonSha256=(Get-NexusHash (Join-Path $carrierDir 'renodx-dlss5.addon64'))}
        if ([IO.File]::Exists($journalPath)) {
            $installation.status='Pending'; $installation.pending=$true
        }
        if ([IO.File]::Exists($ledger)) {
            $installed=Get-Content -LiteralPath $ledger -Raw|ConvertFrom-Json
            if ($installed.schema -ne 1 -or $installed.exe -ine $exe) {
                $installation.status='Conflict'
            } else {
                $installation.api=$installed.api; $installation.version=$installed.version; $installation.source=$installed.source
                $installation.startup=if($installed.api -eq 'Vulkan'){'LaunchVulkan'}else{'Normal'}
                if (!$installation.pending) {
                    $intact=$true
                    foreach($row in $installed.files){
                        $path=Get-BridgeDestination $row.relative
                        # Player-edited configuration remains valid; other owned payload must match.
                        if($row.relative -like '*ReShade.ini'){continue}
                        if ((Get-NexusHash $path) -ine $row.hash){$intact=$false}
                    }
                    if($installed.PSObject.Properties['dependency'] -and $installed.dependency){
                        $ownedMembers=Assert-BridgeDependencyRecord $installed.dependency
                        foreach($member in $ownedMembers.Keys){
                            if($member -eq 'dgVoodoo.conf'){continue}
                            if((Get-NexusHash (Get-BridgeConverterDestination $member $installed.dependency)) -ine $ownedMembers[$member]){$intact=$false}
                        }
                    }
                    $installation.status=if($installed.api -and $intact){'Installed'}elseif($installed.api){'Incomplete'}else{'NotInstalled'}
                }
            }
        } elseif (!$installation.pending -and (Test-Path -LiteralPath (Join-Path $gameDir $addon))) { $installation.status='External' }
        if($ownership.method){$installation.status='RhiManaged'}
        $observedNames=@('dxgi.dll','d3d9.dll','d3d10.dll','d3d11.dll','d3d12.dll','opengl32.dll','ddraw.dll','d3dimm.dll','d3d8.dll','dgVoodoo.conf','glide.dll','glide2x.dll','glide3x.dll','renodx-dlss5.addon64','ReShade.ini')
        if($proxy){$observedNames+=$proxy}
        $targetFacts=@(foreach($name in ($observedNames|Sort-Object -Unique)){[pscustomobject]@{relative=$name;hash=(Get-NexusHash (Get-NexusFullPath (Join-Path $gameDir $name)))}})
        $targetToken=Get-NexusPlanToken ([ordered]@{exe=$exe;exeHash=$exeHash;bits=$image.bits;selected=$selected;route=if($autoPlan){$autoPlan.route};ledger=(Get-NexusHash $ledger);journal=(Get-NexusHash $journalPath);ownership=$ownership.records;facts=$targetFacts})
        return [pscustomobject]@{
            game=$exe; bits=$image.bits; largeAddressAware=$image.largeAddressAware
            x86AddressSpaceGiB=$image.x86AddressSpaceGiB; banned=$banned
            bridgeDisabled=$bridgeDisabled; unresolvedRenderers=$modules
            imports=$image.imports; candidates=$image.candidates; selectedApi=$selected
            selection=if ($Api -ne 'Auto') { 'Explicit' } elseif ($rendererHint -and $selected) { 'RendererImportHint' }
                elseif ($selected) { 'ImportHint' } else { 'Unknown' }
            rendererModule=if ($renderer) { $renderer.renderer }
            builtInDxvk=[bool]$builtInDxvk
            proxy=$proxy
            legacy=$legacy
            graphicsPlan=$autoPlan;installation=$installation;targetToken=$targetToken
            rhiMethod=$ownership.method
            route=if ($banned) { 'Blocked' }
                elseif ($ownership.method) { 'RhiManaged' }
                elseif (!$selected) { 'SelectApi' }
                elseif ($autoPlan) { if ($autoPlan.startup -eq 'Standard') { 'NativeX64' } else { 'Bridge' } }
                elseif ($Api -eq 'Auto' -and $image.bits -eq 64 -and $selected -in 'D3D11','D3D12','Vulkan') { 'NativeX64' }
                else { 'Bridge' }
        }
    }
    if ($banned -and $Action -notin 'Uninstall','Recover') { throw 'ReShade marks this game as unsupported (Banned=1).' }
    if ($marker) { throw "RHI owns the existing graphics installation. $marker" }
    if ($ownership.method -and $Action -in 'Install','Update','LaunchVulkan') {
        throw "RHI already manages neural rendering ($($ownership.method)). Use RHI to change it."
    }
    if ($autoPlan) {
        if ($autoPlan.action -in 'needs-choice','unsupported','conflict') {
            if ($Json) { return [pscustomobject]@{action=$autoPlan.action;message=$autoPlan.message;whatIf=[bool]$WhatIf;graphicsPlan=$autoPlan} }
            throw $autoPlan.message
        }
        if ($autoPlan.startup -eq 'Standard') { throw 'Use the standard x64 installation for this renderer. An explicit -Api is required for the bridge.' }
        if ($autoPlan.action -eq 'install' -and !$WhatIf -and !$AcceptDependencies) {
            $summary = "Install $($autoPlan.legacy.adapter) $($autoPlan.asset.version) for $($autoPlan.original) -> $($autoPlan.renderer) ($($image.bits)-bit), official ReShade and NR Nexus Bridge. Converter download: $($autoPlan.downloadBytes) bytes. Startup: $($autoPlan.startup)."
            if ($Json -or [Console]::IsInputRedirected) { return [pscustomobject]@{action='needs-confirmation';message=$summary;graphicsPlan=$autoPlan} }
            Write-Host $summary
            if ((Read-Host 'Continue? [y/N]') -notin 'y','yes') { return [pscustomobject]@{action='cancelled';graphicsPlan=$autoPlan} }
        }
    }
    foreach ($directory in $RhiStage, $RhiRuntimeCache) {
        if (!$directory) { continue }
        if (![IO.Path]::IsPathFullyQualified($directory)) { throw 'Specify the absolute path to the RHI input directory.' }
        $sourceDir = Get-NexusFullPath $directory
        if (![IO.Directory]::Exists($sourceDir) -or [IO.File]::Exists((Join-Path $sourceDir 'rhi_install.txt'))) {
            throw 'Provide a staged RHI payload or runtime cache outside any game installation.'
        }
        foreach ($target in $gameDir, $stateRoot) {
            if ($sourceDir.TrimEnd('\') -ieq $target -or $sourceDir.StartsWith("$target\", [StringComparison]::OrdinalIgnoreCase) -or
                $target.StartsWith($sourceDir.TrimEnd('\') + '\', [StringComparison]::OrdinalIgnoreCase)) {
                throw 'The read-only RHI input must not overlap the game or bridge state.'
            }
        }
        if ($RhiStage) { $RhiStage = $sourceDir } else { $RhiRuntimeCache = $sourceDir }
    }
    foreach ($inputPath in $OfficialInputDirectory, $OfficialSetupPath) {
        if (!$inputPath) { continue }
        if (![IO.Path]::IsPathFullyQualified($inputPath)) { throw 'Use an absolute path for the official ReShade input.' }
        $sourcePath = (Get-NexusFullPath $inputPath).TrimEnd('\')
        foreach ($target in $gameDir, $stateRoot) {
            if ($sourcePath -ieq $target -or $sourcePath.StartsWith("$target\", [StringComparison]::OrdinalIgnoreCase) -or
                $target.StartsWith("$sourcePath\", [StringComparison]::OrdinalIgnoreCase)) {
                throw 'The official input must not overlap the game or bridge state.'
            }
        }
    }
    $lock = $null
    if (!$WhatIf) {
        [void][IO.Directory]::CreateDirectory($stateRoot)
        $lock = [IO.File]::Open((Get-NexusFullPath (Join-Path $stateRoot 'install.lock')), 'OpenOrCreate', 'ReadWrite', 'None')
    }
    try {
        foreach ($target in $exe, (Join-Path $carrierDir 'nexus-carrier.exe')) {
            foreach ($process in [Diagnostics.Process]::GetProcessesByName([IO.Path]::GetFileNameWithoutExtension($target))) {
                try {
                    if ($process.MainModule.FileName -ieq $target) { throw "Close the game and carrier before continuing. $target" }
                } finally { $process.Dispose() }
            }
        }
        $state = if ([IO.File]::Exists($ledger)) { Get-Content -Raw -LiteralPath $ledger | ConvertFrom-Json } else {
            [pscustomobject]@{schema=1;exe=$exe;api='';lastTransaction='';files=@();dirs=@();version='';source=''}
        }
        if ($state.PSObject.Properties['payloadSchema'] -and $state.payloadSchema -notin 1,2) {
            throw 'Unsupported installed Bridge payload schema.'
        }
        if ($state.schema -ne 1 -or $state.exe -ine $exe) { throw 'A different executable or ledger owns this installation.' }
        $dependency = if ($state.PSObject.Properties['dependency']) { $state.dependency }
        $dependencyFiles = if ($dependency) { Assert-BridgeDependencyRecord $dependency }
        $old = @{}
        foreach ($row in $state.files) {
            $null = Get-BridgeDestination $row.relative
            if ($old.ContainsKey($row.relative) -or $row.hash -notmatch '^[0-9a-f]{64}$') { throw 'Invalid ownership record.' }
            if ($dependencyFiles -and $dependencyFiles.Contains($row.relative)) { throw "A Bridge file cannot also be an owned graphics converter. $($row.relative)" }
            $old[$row.relative] = $row
        }
        # A game update may replace the EXE with the other architecture. Ownership
        # of an installed proxy must still be checked at its original location.
        if (!$includeWin64 -and @($old.Keys -like 'bin/win64/*').Count) {
            $ownership = Read-BridgeRhiOwnership $gameDir -IncludeWin64
            $graphicsLinks = Read-BridgeGraphicsLinks $gameDir $ownership $Action
            if ($ownership.method -and $Action -eq 'Update') {
                throw "RHI already manages neural rendering ($($ownership.method)). Use RHI to change it."
            }
        }
        $pending = [IO.File]::Exists($journalPath)
        if ($pending -and $Action -ne 'Recover') { throw 'Interrupted transaction. Use -Action Recover first.' }
        if ($Action -eq 'Recover') {
            if (!$pending) { return [pscustomobject]@{action=$Action;whatIf=[bool]$WhatIf;previouslyCommitted=$false;status='NoInterruptedTransaction'} }
            $journal = Get-Content -Raw -LiteralPath $journalPath | ConvertFrom-Json
            if ($journal.exe -ine $exe -or $journal.id -notmatch '^[a-f0-9]{32}$') { throw 'Mismatched recovery journal.' }
            $committed = $journal.id -eq $state.lastTransaction
            $journalDependency = if ($journal.PSObject.Properties['dependency']) { $journal.dependency }
            $journalFiles = if ($journalDependency) { Assert-BridgeDependencyRecord $journalDependency }
            foreach ($op in $journal.ops) {
                $relative = [IO.Path]::GetRelativePath($gameDir, $op.path).Replace('\','/')
                if ($journalFiles -and $journalFiles.Contains($relative)) {
                    if ((Get-BridgeConverterDestination $relative $journalDependency) -ine $op.path -or
                        ($op.before -and $op.before -ine $journalFiles[$relative]) -or
                        ($op.after -and $op.after -ine $journalFiles[$relative])) { throw 'Unexpected converter recovery operation.' }
                    if (!$committed -and (@($graphicsLinks | Where-Object Route -EQ $journalDependency.route).Count -or
                        (Get-BridgeRhiMarker $gameDir $true | Where-Object { $_ -ne 'rhi_install.txt' }))) { throw "RHI shares a recovery target. $relative" }
                } elseif ((Get-BridgeDestination $relative) -ine $op.path) { throw 'Unexpected recovery path.' }
                if (!$committed -and (Test-BridgeRhiClaim $ownership $relative)) { throw "RHI owns a recovery target. $relative" }
                if ($op.before) {
                    $backup = Get-NexusFullPath $op.backup
                    if ([IO.Path]::GetDirectoryName($backup) -ine (Join-Path $stateRoot "transaction-$($journal.id)") -or
                        [IO.Path]::GetFileName($backup) -notmatch '^backup-[a-f0-9]{32}$' -or
                        (!$committed -and (Get-NexusHash $backup) -ine $op.before)) { throw 'Recovery backup missing or changed.' }
                } elseif ($op.backup) { throw 'Unexpected recovery backup.' }
            }
        }
        foreach ($dir in @($state.dirs) + $(if ($Action -eq 'Recover') { $journal.dirs })) {
            if ($dir -and (Get-NexusFullPath $dir) -ine $carrierDir -and
                !(Get-NexusFullPath $dir).StartsWith("$carrierDir\", [StringComparison]::OrdinalIgnoreCase)) {
                throw 'Directory ownership escapes the carrier.'
            }
        }
        if ($Action -eq 'Recover') {
            if (!$WhatIf) {
                Assert-BridgeRhiUnchanged
                if (!$committed) {
                    Undo-NexusFiles $journal
                    foreach ($op in $journal.ops) {
                        if ((Get-NexusHash $op.path) -ine $op.before) { throw "Recovery needs manual review for $($op.path)" }
                    }
                }
                [IO.File]::Delete($journalPath)
                foreach ($op in $journal.ops) { Remove-NexusVerifiedBackup $stateRoot $op.backup $op.before }
                if ($journalDependency -and $journalDependency.operation -eq $journal.id) {
                    $staging = Get-NexusFullPath (Join-Path $stateRoot "converter-$($journal.id)")
                    foreach ($name in $journalFiles.Keys) {
                        $file = Get-NexusFullPath (Join-Path $staging $name)
                        if ((Get-NexusHash $file) -ieq $journalFiles[$name]) { [IO.File]::Delete($file) }
                    }
                    if ([IO.Directory]::Exists($staging) -and !@(Get-ChildItem -LiteralPath $staging -Force).Count) { [IO.Directory]::Delete($staging) }
                }
            }
            return [pscustomobject]@{action=$Action;whatIf=[bool]$WhatIf;previouslyCommitted=$committed}
        }
        if ($Action -eq 'Uninstall' -and !$state.api) { return [pscustomobject]@{action=$Action;whatIf=[bool]$WhatIf;status='NotInstalled';changed=@();preserved=@()} }
        if (($Action -eq 'Install' -and $state.api) -or ($Action -ne 'Install' -and !$state.api)) {
            throw 'Use Install for a new game and Update, LaunchVulkan or Uninstall for an existing bridge installation.'
        }
        $externalProxy = ''
        $externalHash = $null
        $previous = if ($state.PSObject.Properties['legacy']) { $state.legacy }
        if ($Action -ne 'Uninstall' -and ($LegacyApi -or $previous)) {
            if ($previous) {
                if (($LegacyApi -and ($LegacyApi -ne $previous.api -or $Adapter -ne $previous.adapter)) -or
                    ($Api -ne 'Auto' -and $Api -ne $state.api) -or $state.api -ne $previous.renderer -or
                    $image.bits -ne $previous.bits) { throw 'Uninstall the bridge before changing the graphics adapter route.' }
                $previousHashes = Get-BridgeHashTable $previous.hashes
                $legacy = Get-BridgeLegacyAdapter $gameDir $image.bits $previous.api $previous.adapter $state.api @($previousHashes.Keys | Where-Object { $_ -like '*.dll' })
            } else {
                if ($state.api) { throw 'Uninstall the native bridge before switching to a graphics adapter.' }
                $legacy = Get-BridgeLegacyAdapter $gameDir $image.bits $LegacyApi $Adapter $Api
            }
            Assert-BridgeRhiUnchanged
        }
        if ($autoPlan -and $autoPlan.legacy) {
            if ($state.api) { throw 'The bridge installation changed. Review it before retrying.' }
            if ($autoPlan.action -eq 'install') {
                $legacy = $autoPlan.legacy
                if ($autoPlan.configName) {
                    $converterConfig = Get-BridgeDgConfigText $autoPlan.renderer $(if ($FullscreenMode) { $FullscreenMode } else { 'Follow' })
                    $legacy.hashes[$autoPlan.configName] = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($converterConfig)))
                }
                $freshDependency = [pscustomobject]@{exe=$exe;owner='created-for-this-install';api=$legacy.api;bits=$legacy.bits;
                    adapter=$legacy.adapter;renderer=$legacy.renderer;route=$autoPlan.route;version=$autoPlan.asset.version;
                    hashes=$legacy.hashes;operation=[guid]::NewGuid().ToString('N')}
                $null = Assert-BridgeDependencyRecord $freshDependency
                Assert-BridgeAdapterUnchanged -BeforeDeployment
            } elseif ($autoPlan.action -eq 'reuse') {
                $legacy = Get-BridgeLegacyAdapter $gameDir $image.bits $autoPlan.legacy.api $autoPlan.legacy.adapter $autoPlan.renderer @($autoPlan.legacy.hashes.Keys | Where-Object { $_ -like '*.dll' })
                Assert-BridgeAdapterUnchanged
            }
        }
        $recordedDxvk = $state.PSObject.Properties['builtInDxvk'] -and $state.builtInDxvk -is [bool] -and $state.builtInDxvk
        $recordedRenderer = if ($state.api -eq 'Vulkan' -and $state.PSObject.Properties['builtInRenderer']) { $state.builtInRenderer }
        if ($Action -eq 'LaunchVulkan') {
            if ($state.api -ne 'Vulkan') { throw 'The installed bridge does not target Vulkan.' }
            if ($bridgeDisabled) { throw 'Bridge is disabled by [NR-Nexus-Bridge] Enabled=0 in the game ReShade.ini.' }
            $carrierIni = Get-BridgeDestination 'NR-Nexus-Carrier/ReShade.ini'
            foreach ($path in $ini,$carrierIni) {
                if (![IO.File]::Exists($path)) { throw "Missing Bridge configuration. $path" }
            }
            $wsiDir = ''
            if ($state.PSObject.Properties['payloadSchema'] -and $state.payloadSchema -eq 2) {
                $wsiDir = Get-NexusFullPath (Join-Path $carrierDir 'VulkanWSI')
                $wsiNames = @("nexus-vulkan-wsi$($image.bits).dll","nexus-vulkan-wsi$($image.bits).json")
                if (@(Get-ChildItem -Force -LiteralPath $wsiDir | Where-Object { $_.Name -notin $wsiNames }).Count) {
                    throw 'Unexpected file in the private Vulkan WSI layer directory.'
                }
            }
            if ($wsiDir -and !$legacy) {
                $renderer = Get-BridgeSourceRenderer $gameDir $image.bits Vulkan
                $builtInDxvk = $renderer -and $renderer.builtInDxvk
            }
            if ($builtInDxvk -ne $recordedDxvk -or ($recordedRenderer -and (!$renderer -or
                $recordedRenderer -ine $renderer.renderer))) {
                throw 'Update this Vulkan installation before launching with a changed renderer.'
            }
            if ($legacy -or $renderer) { Assert-BridgeGraphicsHosts $state.api }
            foreach ($name in $old.Keys) {
                if (Test-BridgeRhiClaim $ownership $name) { throw "RHI owns a bridge file. $name" }
            }
            $layerDir = Get-NexusFullPath (Join-Path $carrierDir 'Vulkan')
            $layerNames = @("ReShade$($image.bits).dll", "ReShade$($image.bits).json")
            $required = @($addon,'NR-Nexus-Carrier/nexus-carrier.exe','NR-Nexus-Carrier/dxgi.dll',
                'NR-Nexus-Carrier/renodx-dlss5.addon64','NR-Nexus-Carrier/NR-Nexus/nexus-temporal.dll')
            if ($wsiDir) {
                $required += @($wsiNames | ForEach-Object { "NR-Nexus-Carrier/VulkanWSI/$_" })
                if ($legacy -or $builtInDxvk) { $required += "nexus-wgl$($image.bits).dll" }
            }
            foreach ($name in $required + @($layerNames | ForEach-Object { "NR-Nexus-Carrier/Vulkan/$_" })) {
                if (!$old.ContainsKey($name) -or (Get-NexusHash (Get-BridgeDestination $name)) -ine $old[$name].hash) {
                    throw "Installed Vulkan bridge is missing or changed. $name"
                }
            }
            if ($layerDir.Contains(';') -or
                @(Get-ChildItem -Force -LiteralPath $layerDir | Where-Object { $_.Name -notin $layerNames }).Count) {
                throw 'Expected a dedicated Vulkan layer directory.'
            }
            if ($wsiDir -and ($legacy -or $builtInDxvk)) {
                $settings = Get-BridgeDestination 'ReShade.ini'
                $entries = @(Get-NexusIniValue $settings 'ADDON' 'LoadFromDllMain' -AsList |
                    Where-Object { Test-BridgeWglReference $_ })
                if ($entries.Count -ne 1 -or $entries[0] -ine "nexus-wgl$($image.bits).dll" -or
                    (Test-BridgeWglReference (Get-NexusIniValue $settings 'PROXY' 'ProxyLibrary'))) {
                    throw 'DXVK requires the matching WGL early-load entry in ReShade.ini without a WGL proxy.'
                }
            }
            Assert-BridgeConfig $ini $addon
            Assert-BridgeConfig $carrierIni 'renodx-dlss5.addon64'
            $start = [Diagnostics.ProcessStartInfo]::new($exe)
            $start.UseShellExecute = $false
            $start.WorkingDirectory = $gameDir
            $vulkanArgument = $false
            # ArgumentList already preserves each argument. A quoted string
            # or a filename containing a switch is not a separate option.
            for ($i = 0; $i -lt $GameArguments.Count; $i++) {
                $argument = $GameArguments[$i]
                if ($renderer) {
                    if ($argument -match '^-(dx9|d3d9|dx11|d3d11|gl|opengl|novulkan)(=|$)') {
                        throw 'Conflicting renderer arguments for the selected Vulkan route.'
                    }
                    if ($argument -ieq '-vulkan') { $vulkanArgument = $true }
                    if ($argument -match '^-shaderapi(?:=(.*))?$') {
                        $module = if ($argument -ine '-shaderapi') { $Matches[1] }
                            elseif ($i + 1 -lt $GameArguments.Count) { $GameArguments[$i + 1] }
                        if (!(Test-BridgeRendererArgument $module $renderer.renderer $start.WorkingDirectory)) {
                            throw 'Conflicting renderer arguments for the selected Vulkan route.'
                        }
                        $vulkanArgument = $true
                    }
                }
                $start.ArgumentList.Add($argument)
            }
            $hint = if ($renderer -and !$vulkanArgument) {
                'Select Vulkan in the game or pass its supported launch option explicitly, e.g. -GameArguments "-vulkan".'
            }
            if ($hint -and !$Json -and !$WhatIf) { Write-Warning $hint }
            # Only the explicitly launched child inherits the layer settings.
            Set-BridgeLayerEnvironment $start $layerDir $wsiDir
            $launched = $null
            Assert-BridgeRhiUnchanged
            Assert-BridgeAdapterUnchanged
            if (!$WhatIf) {
                $principal = [Security.Principal.WindowsPrincipal]::new([Security.Principal.WindowsIdentity]::GetCurrent())
                if ($principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
                    throw 'Start this Vulkan game without elevation. Elevated Vulkan loaders ignore layer path overrides.'
                }
                $child = [Diagnostics.Process]::Start($start)
                try { $launched = $child.Id } finally { $child.Dispose() }
            }
            return [pscustomobject]@{action=$Action;whatIf=[bool]$WhatIf;game=$exe;layerDirectory=$layerDir;wsiDirectory=$wsiDir
                rendererModule=if ($renderer) { $renderer.renderer }
                builtInDxvk=[bool]$builtInDxvk;vulkanArgumentPresent=$vulkanArgument;rendererHint=$hint;pid=$launched}
        }

        $desired = @{}
        $seeds = @{}
        $patches = @{}
        $sourceIniHash = Get-NexusHash $ini
        # Retain the existing ledger key for reversible upgrades.
        $binBase = if ($state.PSObject.Properties['portalBase']) { $state.portalBase } else { '' }
        $priorBase = if ($binBase) { if ($state.PSObject.Properties['proxyBase']) { $state.proxyBase } else { '..' } }
        if ($binBase -and ($state.api -notin 'D3D9','D3D11' -or $binBase -notin 'Key','Section','End' -or
                $priorBase -cnotin '..','../..')) { throw 'Invalid bin base path record.' }
        $proxyBase = ''
        $fullscreenDefault = if ($state.PSObject.Properties['fullscreenDefault']) { $state.fullscreenDefault } else { '' }
        if ($fullscreenDefault -and $fullscreenDefault -notin 'Key','Section','End') { throw 'Invalid fullscreen default record.' }
        $fullscreenDefaultValue = if ($state.PSObject.Properties['fullscreenDefaultValue']) { [string]$state.fullscreenDefaultValue } else { '0' }
        if ($fullscreenDefault -and $fullscreenDefaultValue -notin '0','2') { throw 'Invalid fullscreen default value.' }
        $mode = ''
        $early = ''
        $proxy = $null
        $officialFiles = @{}
        $schema = 0
        $gameHost = 'Bundled'
        if ($Action -ne 'Uninstall') {
            $mode = if ($Api -ne 'Auto') { $Api } elseif ($state.api) { $state.api } elseif ($autoPlan) { $autoPlan.renderer } else {
                if ($image.candidates.Count -ne 1 -or $unresolved.ContainsKey($image.candidates[0])) {
                    throw 'No unique renderer import. Specify the game renderer with -Api.'
                }
                if ($image.bits -eq 64 -and $image.candidates[0] -in 'D3D11','D3D12','Vulkan') {
                    throw 'Use the standard x64 installation for this renderer. An explicit -Api is required for the bridge.'
                }
                $image.candidates[0]
            }
            if ($legacy) { $renderer = $null }
            if ($mode -in 'D3D9','D3D11' -and !$renderer -and !$legacy) {
                $renderer = Get-BridgeSourceRenderer $gameDir $image.bits $mode -Unresolved $unresolved
            }
            $proxy = Get-BridgeProxy $mode $renderer
            if ($proxy -like 'bin/win64/*') { $proxyBase = '../..' }
            elseif ($proxy -like 'bin/*') { $proxyBase = '..' }
            if ($mode -eq $state.api -and $mode -in 'D3D9','D3D11') {
                $previousProxy = if ($state.PSObject.Properties['sourceProxy']) { $state.sourceProxy }
                    elseif ($old.ContainsKey('bin/d3d9.dll')) { 'bin/d3d9.dll' }
                if ($previousProxy -and (!$renderer -or $proxy -ine $previousProxy)) {
                    throw 'The installed renderer is missing or changed. Verify the renderer or uninstall the bridge.'
                }
            }
            if ($unresolved.ContainsKey($mode)) { $modules = $unresolved[$mode] }
            Show-BridgeNotices $modules $proxy
            $root = Get-NexusFullPath $PackageRoot
            if ($root -ieq $gameDir -or $root.StartsWith("$gameDir\", [StringComparison]::OrdinalIgnoreCase) -or
                $gameDir.StartsWith("$root\", [StringComparison]::OrdinalIgnoreCase)) {
                throw 'Extract the installation package outside the game directory.'
            }
            $carrierIni = Get-BridgeDestination 'NR-Nexus-Carrier/ReShade.ini'
            if ($env:RESHADE_BASE_PATH_OVERRIDE) { throw 'A ReShade base directory override conflicts with bridge isolation.' }
            Assert-BridgeConfig $ini $addon -ProxyBase $proxyBase -PreviousBase $priorBase
            Assert-BridgeConfig $carrierIni 'renodx-dlss5.addon64'
            if ([IO.Directory]::Exists($carrierDir)) {
                foreach ($file in Get-ChildItem -LiteralPath $carrierDir -File -Force) {
                    if ($file.Extension -in '.dll','.exe','.addon','.addon32','.addon64' -and
                        !$old.ContainsKey("NR-Nexus-Carrier/$($file.Name)")) {
                        throw "Unexpected host, add-on or application in the carrier directory. $($file.Name)"
                    }
                }
            }
            $payload = Get-BridgePayload $root $RhiStage $RhiRuntimeCache
            $schema = $payload.schema
            if ($schema -eq 2 -and $mode -eq 'Vulkan' -and !$legacy) {
                if (!$renderer) { $renderer = Get-BridgeSourceRenderer $gameDir $image.bits Vulkan }
                if (($recordedDxvk -or $recordedRenderer) -and !$renderer) { throw 'The installed Vulkan renderer is missing.' }
                $builtInDxvk = $renderer -and $renderer.builtInDxvk
            }
            if ($state.PSObject.Properties['payloadSchema'] -and $state.payloadSchema -gt $schema) {
                throw 'Updating to an older Bridge package schema is unsupported.'
            }
            $officialFiles = Read-BridgeOfficialInput $payload.official $OfficialInputDirectory $OfficialSetupPath
            $dllName = "ReShade$($image.bits).dll"
            if ($schema -eq 2 -and $proxy -and !$old.ContainsKey($proxy) -and
                !(Test-BridgeRhiClaim $ownership $proxy) -and
                (Get-NexusHash (Get-BridgeDestination $proxy)) -ieq $payload.official.files[$dllName].sha256) {
                # The player owns this file. Never acquire or remove it on update.
                $externalProxy = $proxy
                $externalHash = $payload.official.files[$dllName].sha256
                $gameHost = 'ExistingOfficial'
            }
            Assert-BridgeGraphicsHosts $mode
            foreach ($name in $payload.carrier.Keys) { $desired["NR-Nexus-Carrier/$name"] = $payload.carrier[$name] }
            $desired['NR-Nexus-Carrier/dxgi.dll'] = Select-BridgeHost 'NR-Nexus-Carrier/dxgi.dll' 'ReShade64.dll' $payload.hosts[64].dll
            $arch = if ($image.bits -eq 32) { 'x86' } else { 'x64' }
            if ($schema -eq 2) {
                if ($mode -eq 'D3D10') {
                    $desired['nexus-dx10.dll'] = $payload.files["Bridge/DX10/$arch/nexus-dx10.dll"]
                }
                # Source may change the desktop mode before D3D9 add-on initialization.
                # Only the verified shaderapidx9.dll route needs this early component.
                if ($mode -eq 'OpenGL' -or ($mode -eq 'D3D9' -and $renderer -and !$legacy) -or
                    ($mode -eq 'Vulkan' -and ($legacy -or $builtInDxvk))) {
                    $early = "nexus-wgl$($image.bits).dll"
                    $desired[$early] = $payload.files["Bridge/$early"]
                }
            }
            $desired[$addon] = $payload.files["Bridge/$addon"]
            $hostFiles = $payload.hosts[$image.bits]
            if ($mode -eq 'Vulkan') {
                $prefix = "NR-Nexus-Carrier/Vulkan/ReShade$($image.bits)"
                $desired["$prefix.dll"] = Select-BridgeHost "$prefix.dll" $dllName $hostFiles.dll
                $desired["$prefix.json"] = Select-BridgeHost "$prefix.json" "ReShade$($image.bits).json" $hostFiles.layer
                $gameHost = $desired["$prefix.dll"].origin
                $directories = @('Vulkan')
                if ($schema -eq 2) {
                    $directories += 'VulkanWSI'
                    foreach ($extension in 'dll','json') {
                        $name = "nexus-vulkan-wsi$($image.bits).$extension"
                        $desired["NR-Nexus-Carrier/VulkanWSI/$name"] = $payload.files["Bridge/VulkanWSI/$arch/$name"]
                    }
                }
                foreach ($dir in $directories) {
                    $path = Get-NexusFullPath (Join-Path $carrierDir $dir)
                    if ([IO.Directory]::Exists($path)) {
                        foreach ($entry in Get-ChildItem -LiteralPath $path -Force) {
                            if (!$old.ContainsKey("NR-Nexus-Carrier/$dir/$($entry.Name)")) {
                                throw "Unexpected file in private Vulkan layer directory. $dir/$($entry.Name)"
                            }
                        }
                    }
                }
                if (![IO.File]::Exists($ini)) { $seeds['ReShade.ini'] = "[ADDON]$([Environment]::NewLine)" }
            } elseif (!$externalProxy) {
                $desired[$proxy] = Select-BridgeHost $proxy $dllName $hostFiles.dll
                $gameHost = $desired[$proxy].origin
            }
            # RHI owns this one hint. A zero explicitly restores automatic display detection.
            # Leave the player's manual peak and all other Carrier settings alone on update.
            $peak = Get-NexusIniValue $ini 'RenoDX.DLSS5' 'NRHdrRhiPeakNits'
            if ($peak -notmatch '^(0|[4-9][0-9]{2}|[1-3][0-9]{3}|4000)$') { $peak = $null }
            if (![IO.File]::Exists($carrierIni)) {
                $lines = @('[GENERAL]','EffectSearchPaths=.\reshade-shaders\Shaders\**','[ADDON]')
                if ([IO.File]::Exists($ini)) {
                    $copy = $false
                    foreach ($line in [IO.File]::ReadAllLines($ini)) {
                        if ($line.TrimStart().StartsWith('[')) { $copy = $line -match '^\s*\[RenoDX\.DLSS5\]\s*$' }
                        # The source EXE owns its window mode, including when the Carrier starts later.
                        if ($copy -and $line -match '^\s*NRFullscreenMode\s*=') { continue }
                        if ($copy -and !$peak -and $line -match '^\s*NRHdrRhiPeakNits\s*=') { continue }
                        if ($copy) { $lines += $line }
                    }
                }
                $seeds['NR-Nexus-Carrier/ReShade.ini'] = ($lines + '') -join [Environment]::NewLine
            } elseif ($peak -and $peak -cne (Get-NexusIniValue $carrierIni 'RenoDX.DLSS5' 'NRHdrRhiPeakNits')) {
                $edit = Edit-BridgeIniKey $carrierIni 'RenoDX.DLSS5' 'NRHdrRhiPeakNits' $peak
                $patches['NR-Nexus-Carrier/ReShade.ini'] = $edit.before
                $seeds['NR-Nexus-Carrier/ReShade.ini'] = $edit.text
            }
        }
        # ReShade looks up INSTALL.BasePath beside the EXE and resolves it relative
        # to the proxy DLL. Keep add-ons and the x64 Carrier at the EXE root.
        if ($binBase -and $priorBase -cne $proxyBase) {
            if ([IO.File]::Exists($ini) -and !(Test-BridgeRhiClaim $ownership 'ReShade.ini')) {
                $edit = Edit-BridgeIniKey $ini 'INSTALL' 'BasePath' $priorBase $binBase
                if ($edit -and ($mode -or !$old.ContainsKey('ReShade.ini') -or $edit.before -ine $old['ReShade.ini'].hash)) {
                    $patches['ReShade.ini'] = $edit.before
                    $seeds['ReShade.ini'] = $edit.text
                }
            } elseif ($mode -and [IO.File]::Exists($ini)) {
                throw 'RHI owns a bridge destination. ReShade.ini'
            }
            $binBase = ''
        }
        if ($proxyBase) {
            if (![IO.File]::Exists($ini)) {
                $seeds['ReShade.ini'] = "[INSTALL]`r`nBasePath=$proxyBase`r`n[ADDON]`r`n"
                $binBase = 'Section'
            } elseif ($patches.ContainsKey('ReShade.ini') -or !(Get-NexusIniValue $ini 'INSTALL' 'BasePath')) {
                if ($patches.ContainsKey('ReShade.ini')) {
                    $edit = Edit-BridgeIniKey $ini 'INSTALL' 'BasePath' $proxyBase -Text $seeds['ReShade.ini']
                } else {
                    $edit = Edit-BridgeIniKey $ini 'INSTALL' 'BasePath' $proxyBase
                    $patches['ReShade.ini'] = $edit.before
                }
                $seeds['ReShade.ini'] = $edit.text
                $binBase = $edit.added
            }
        }
        # A legacy switch, even an explicit zero, belongs to the frontend's migration logic.
        $requestedMode = $FullscreenMode
        if ($FullscreenMode) { $fullscreenDefault = ''; $fullscreenDefaultValue = '' }
        if ($Action -eq 'Install' -and !$bridgeDisabled -and !$FullscreenMode -and !($legacy -and $sourceIniHash) -and
            $null -eq (Get-NexusIniValue $ini 'RenoDX.DLSS5' 'NRFullscreenMode') -and
            $null -eq (Get-NexusIniValue $ini 'NR-Nexus-Bridge' 'SourceWindowed') -and
            $null -eq (Get-NexusIniValue $ini 'NR-Nexus-Bridge' 'SourceBorderless')) {
            $requestedMode = 'Auto'
        }
        $undoDefault = !$mode -and $fullscreenDefault -and [IO.File]::Exists($ini) -and !(Test-BridgeRhiClaim $ownership 'ReShade.ini')
        if ($requestedMode -or $undoDefault) {
            $value = if ($undoDefault) { $fullscreenDefaultValue } elseif ($requestedMode -eq 'Borderless') { '1' } elseif ($requestedMode -eq 'Auto') { '2' } else { '0' }
            $options = @{}
            if ($undoDefault) { $options.Remove = $fullscreenDefault }
            if ($seeds.ContainsKey('ReShade.ini')) { $options.Text = $seeds['ReShade.ini'] }
            elseif (![IO.File]::Exists($ini)) { $options.Text = '' }
            $edit = Edit-BridgeIniKey $ini 'RenoDX.DLSS5' 'NRFullscreenMode' $value @options
            if ($edit) {
                if ($edit.before) { $patches['ReShade.ini'] = $edit.before }
                if ($sourceIniHash -ine $patches['ReShade.ini']) { throw "Configuration changed while planning deployment. $ini" }
                $seeds['ReShade.ini'] = $edit.text
                if (!$mode) { $fullscreenDefault = ''; $fullscreenDefaultValue = '' }
                elseif (!$FullscreenMode -and $patches.ContainsKey('ReShade.ini')) {
                    # Undo an implicit seed in an existing INI, never a player's explicit choice.
                    $fullscreenDefault = $edit.added
                    $fullscreenDefaultValue = $value
                }
            }
        }
        $hookEdits = @()
        $priorEdits = @()
        if ($state.PSObject.Properties['hookEdits']) { $priorEdits = @($state.hookEdits) }
        $delegate = if ($schema -eq 2 -and $mode -eq 'D3D10') { 'nexus-dx10.dll' } elseif ($mode -eq 'OpenGL') { $early }
        $onlyHookPatch = $false
        $deleteIni = !$mode -and $old.ContainsKey('ReShade.ini') -and $old['ReShade.ini'].hash -ieq $sourceIniHash
        if (($early -or $delegate -or $priorEdits.Count) -and !$deleteIni -and
            ($mode -or ($sourceIniHash -and !(Test-BridgeRhiClaim $ownership 'ReShade.ini')))) {
            $text = if ($seeds.ContainsKey('ReShade.ini')) { $seeds['ReShade.ini'] }
                elseif ($sourceIniHash) { [Text.UTF8Encoding]::new($false,$true).GetString([IO.File]::ReadAllBytes($ini)) }
                else { '' }
            $plan = Get-BridgeHookPlan $text $priorEdits $delegate $early ([bool]$mode)
            $hookEdits = $plan.edits
            if ($text -cne $plan.text) {
                $onlyHookPatch = !$patches.ContainsKey('ReShade.ini')
                if ($sourceIniHash) { $patches['ReShade.ini'] = $sourceIniHash }
                $seeds['ReShade.ini'] = $plan.text
            }
        }
        foreach ($key in $seeds.Keys) {
            $desired[$key] = [pscustomobject]@{
                source=$null;origin='Generated';hash=[Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($seeds[$key])))
            }
        }
        $changes = @()
        $preserved = @()
        $next = @()
        foreach ($name in @(@($old.Keys) + @($desired.Keys) | Sort-Object -Unique)) {
            $path = Get-BridgeDestination $name
            if (Test-BridgeRhiClaim $ownership $name) {
                if ($mode) { throw "RHI owns a bridge destination. $name" }
                $preserved += $name
                continue
            }
            if ([IO.Directory]::Exists($path)) { throw "File destination is an existing directory. $path" }
            $actual = Get-NexusHash $path
            $owned = $old.ContainsKey($name)
            if ($patches.ContainsKey($name)) {
                if (($legacy -or $previous) -and !($onlyHookPatch -and $name -eq 'ReShade.ini') -and (!$owned -or $old[$name].hash -ine $actual)) {
                    throw "Will not edit an unowned or changed configuration for a graphics adapter. $name"
                }
                if ($patches[$name] -ine $actual) { throw "Configuration changed while planning deployment. $path" }
            } elseif ($actual -and (!$owned -or $old[$name].hash -ine $actual)) {
                if ($desired.ContainsKey($name) -or ($mode -and $name -notlike '*ReShade.ini')) {
                    throw "Will not overwrite a changed or unowned file. $path"
                }
                $preserved += $name
                continue
            }
            if ($desired.ContainsKey($name)) {
                $entry = $desired[$name]
                if (!$patches.ContainsKey($name) -or ($owned -and $old[$name].hash -ieq $actual)) {
                    $next += [pscustomobject]@{relative=$name;hash=$entry.hash}
                }
                if ($actual -ieq $entry.hash) { continue }
                $changes += [pscustomobject]@{relative=$name;path=$path;before=$actual;hash=$entry.hash;source=$entry.source;origin=$entry.origin;ini=$false;remove=$false}
            } elseif ($actual) {
                if ($name -like '*ReShade.ini' -and $Action -ne 'Uninstall') {
                    $next += $old[$name]
                    continue
                }
                $changes += [pscustomobject]@{relative=$name;path=$path;before=$actual;hash=$actual;ini=$false;remove=$true}
            }
        }
        $converterChanges = @()
        if ($freshDependency) {
            foreach ($name in $freshDependency.hashes.Keys | Sort-Object) {
                $path = Get-BridgeConverterDestination $name $freshDependency
                if ($desired.ContainsKey($name) -or $old.ContainsKey($name) -or (Test-BridgeRhiClaim $ownership $name) -or
                    (Test-Path -LiteralPath $path)) { throw "Existing or shared converter destination. $name" }
                $converterChanges += [pscustomobject]@{relative=$name;path=$path;before=$null;hash=$freshDependency.hashes[$name];source=$null;origin='ConverterArchive';ini=$false;remove=$false}
            }
            $changes = @($converterChanges) + $changes
        } elseif ($dependency -and $Action -eq 'Uninstall') {
            # A converter is a functional group. Keep it intact if another owner
            # has acquired the route or any of its members has changed.
            $shared = @($graphicsLinks | Where-Object Route -EQ $dependency.route).Count -or
                (Get-BridgeRhiMarker $gameDir $true | Where-Object { $_ -ne 'rhi_install.txt' })
            foreach ($name in $dependencyFiles.Keys) {
                if ((Test-BridgeRhiClaim $ownership $name) -or (Get-NexusHash (Get-BridgeConverterDestination $name $dependency)) -ine $dependencyFiles[$name]) { $shared = $true }
            }
            foreach ($name in $dependencyFiles.Keys | Sort-Object) {
                if ($shared) { $preserved += $name; continue }
                $converterChanges += [pscustomobject]@{relative=$name;path=(Get-BridgeConverterDestination $name $dependency);before=$dependencyFiles[$name];hash=$dependencyFiles[$name];ini=$false;remove=$true}
            }
            $changes += $converterChanges
        }
        $result = [pscustomobject]@{
            action=$Action;whatIf=[bool]$WhatIf;game=$exe;api=if ($mode) { $mode } else { $state.api }
            bridgeDisabled=$bridgeDisabled;unresolvedRenderers=$modules
            bits=$image.bits;largeAddressAware=$image.largeAddressAware;proxy=$proxy
            hostSource=if ($mode) { $gameHost }
            payloadSchema=if ($mode) { $schema } elseif ($state.PSObject.Properties['payloadSchema']) { $state.payloadSchema } else { 1 }
            legacy=if ($legacy) { $legacy } else { $previous }
            graphicsPlan=$autoPlan;converterOwnership=if ($freshDependency -or $dependency) { 'created-for-this-install' } elseif ($legacy -or $previous) { 'borrowed' }
            builtInDxvk=[bool]$builtInDxvk
            rendererModule=if ($renderer) { $renderer.renderer }
            fullscreenMode=if ($requestedMode) { $requestedMode }
            x86AddressSpaceGiB=$image.x86AddressSpaceGiB;changed=@($changes | ForEach-Object relative);preserved=$preserved
            carrier=$carrierDir;version=if ($mode) { $payload.version } else { $state.version }
            source=if ($mode) { $payload.source } else { $state.source }
            rhiInputFiles=if ($mode) { $payload.rhiInputFiles } else { 0 }
            rhiInputBytes=if ($mode) { $payload.rhiInputBytes } else { 0 }
        }
        $confirmData=[ordered]@{action=$Action;exe=$exe;exeHash=$exeHash;api=$result.api;bits=$image.bits;version=$result.version;source=$result.source;ledger=(Get-NexusHash $ledger);journal=(Get-NexusHash $journalPath);ownership=$ownership.records;host=$result.hostSource;legacy=if($result.legacy){[ordered]@{api=$result.legacy.api;adapter=$result.legacy.adapter;renderer=$result.legacy.renderer;bits=$result.legacy.bits;hashes=@((Get-BridgeHashTable $result.legacy.hashes).GetEnumerator()|Sort-Object Key|ForEach-Object{[ordered]@{name=$_.Key;hash=$_.Value}})}};changes=@($changes|Sort-Object relative|ForEach-Object{[ordered]@{relative=$_.relative;before=$_.before;hash=$_.hash;remove=$_.remove}})}
        $result|Add-Member -NotePropertyName token -NotePropertyValue (Get-NexusPlanToken $confirmData)
        if($ExpectedPlan -and $result.token -cne $ExpectedPlan){throw 'Plan changed. Refresh the preview before continuing.'}
        Assert-BridgeRhiUnchanged
        Assert-BridgeAdapterUnchanged -BeforeDeployment
        if ($WhatIf) {
            # The same plan can be consumed by an installer. Generated INI content
            # stays local and is never included in the machine-readable preview.
            $plan = foreach ($item in $changes) {
                if (!$item.remove -and $item.source) {
                    $baseDir = switch ($item.origin) {
                        'OfficialDirectory' { $OfficialInputDirectory }
                        'RhiStage' { $RhiStage }
                        'RhiRuntimeCache' { $RhiRuntimeCache }
                        default { $root }
                    }
                }
                [pscustomobject]@{
                    destination=$item.relative; before=$item.before
                    operation=if ($item.remove) { 'Remove' } elseif ($item.before) { 'Update' } else { 'Create' }
                    sourceRoot=if (!$item.remove) { $item.origin }
                    source=if (!$item.remove -and $item.origin -eq 'OfficialSetup') { $item.source }
                        elseif (!$item.remove -and $item.source) { [IO.Path]::GetRelativePath($baseDir,$item.source).Replace('\','/') }
                    sha256=if (!$item.remove) { $item.hash }
                }
            }
            $result | Add-Member -NotePropertyName files -NotePropertyValue @($plan)
            return $result
        }
        if ($freshDependency) {
            $archive = $autoPlan.archivePath
            if (![IO.File]::Exists($archive)) {
                if ($ConverterArchive) { throw "Missing specified converter archive: $archive" }
                [void][IO.Directory]::CreateDirectory($cache)
                $download = Join-Path $cache ('.download-' + [guid]::NewGuid().ToString('N'))
                try {
                    $ProgressPreference = 'SilentlyContinue'
                    $request = @{Uri=$autoPlan.asset.url;OutFile=$download;TimeoutSec=90}
                    # Isolated tests exercise the real network-error path without a remote dependency.
                    if ($TestFailureStep -eq 'Download') { $request.Proxy='http://127.0.0.1:1'; $request.TimeoutSec=5 }
                    Invoke-WebRequest @request
                    if ((Get-NexusHash $download) -ine $autoPlan.asset.sha256 -or
                        (Get-Item -LiteralPath $download).Length -ne $autoPlan.asset.bytes) { throw 'Downloaded converter archive verification failed.' }
                    if (![IO.File]::Exists($archive)) { [IO.File]::Move($download,$archive) }
                } finally { if ([IO.File]::Exists($download)) { [IO.File]::Delete($download) } }
            }
            $preparation = Get-NexusFullPath (Join-Path $stateRoot ('converter-' + $freshDependency.operation))
            Get-BridgeConverterInputs $autoPlan $archive $preparation
            foreach ($item in $converterChanges) { $item.source = Join-Path $preparation $item.relative }
        }
        if ((Get-NexusHash $exe) -ine $exeHash) { throw 'Game executable changed during planning.' }
        Assert-BridgeRhiUnchanged
        Assert-BridgeAdapterUnchanged -BeforeDeployment
        $id = if ($freshDependency) { $freshDependency.operation } else { [guid]::NewGuid().ToString('N') }
        $txDir = Join-Path $stateRoot "transaction-$id"
        [void][IO.Directory]::CreateDirectory($txDir)
        $journal = [pscustomobject]@{id=$id;exe=$exe;ops=@();dirs=@()}
        if ($freshDependency -or $dependency) { $journal | Add-Member -NotePropertyName dependency -NotePropertyValue $(if ($freshDependency) { $freshDependency } else { $dependency }) }
        Save-NexusJson $journalPath $journal
        try {
            $converterCount = 0
            $bridgeCount = 0
            foreach ($item in $changes) {
                Assert-BridgeRhiUnchanged
                if ((Get-NexusHash $item.path) -ine $item.before) { throw "File changed during deployment. $($item.path)" }
                $setupMember = !$item.remove -and $item.origin -eq 'OfficialSetup'
                if ($setupMember) {
                    $data = $officialFiles[$item.source].data
                    $item.source = Join-Path $txDir ("official-" + [guid]::NewGuid().ToString('N'))
                    [IO.File]::WriteAllBytes($item.source,$data)
                } elseif ($seeds.ContainsKey($item.relative)) {
                    $item.source = Join-Path $txDir ("ini-" + [guid]::NewGuid().ToString('N'))
                    [IO.File]::WriteAllText($item.source, $seeds[$item.relative])
                }
                try { Invoke-NexusFileMutation $state $journal $journalPath $txDir $item $item.remove }
                finally {
                    if ($setupMember -or $seeds.ContainsKey($item.relative)) { [IO.File]::Delete($item.source) }
                }
                if ($freshDependency -and $freshDependency.hashes.ContainsKey($item.relative)) {
                    ++$converterCount
                    if ($converterCount -eq 1) { Invoke-BridgeTestPoint 'ConverterFirst' }
                    if ($converterCount -eq $converterChanges.Count) {
                        $actualAdapter = Get-BridgeLegacyAdapter $gameDir $image.bits $legacy.api $legacy.adapter $legacy.renderer @($autoPlan.members.name)
                        foreach ($name in $legacy.hashes.Keys) {
                            if ($actualAdapter.hashes[$name] -ine $legacy.hashes[$name]) { throw "Installed converter verification failed: $name" }
                        }
                        Invoke-BridgeTestPoint 'ConverterLast'
                    }
                } else {
                    ++$bridgeCount
                    if ($bridgeCount -eq 1) { Invoke-BridgeTestPoint 'BridgeFirst' }
                }
            }
            $state.api = $mode
            if ($legacy) { $state | Add-Member -NotePropertyName legacy -NotePropertyValue $legacy -Force }
            if ($freshDependency) { $state | Add-Member -NotePropertyName dependency -NotePropertyValue $freshDependency -Force }
            elseif ($legacy -and !$dependency) {
                $reference = [pscustomobject]@{exe=$exe;owner='borrowed';operation=$id;api=$legacy.api;adapter=$legacy.adapter;
                    renderer=$legacy.renderer;bits=$legacy.bits;version=(Get-BridgeConverterAsset $legacy.adapter).version;hashes=$legacy.hashes}
                if ($autoPlan) { $reference | Add-Member -NotePropertyName route -NotePropertyValue $autoPlan.route }
                elseif ($state.PSObject.Properties['dependencyReference'] -and $state.dependencyReference.PSObject.Properties['route']) {
                    $reference | Add-Member -NotePropertyName route -NotePropertyValue $state.dependencyReference.route
                }
                $state | Add-Member -NotePropertyName dependencyReference -NotePropertyValue $reference -Force
            }
            $module = if ($mode -eq 'Vulkan' -and $schema -eq 2 -and $renderer) { $renderer.renderer }
            if ($module -or $state.PSObject.Properties['builtInDxvk']) {
                $state | Add-Member -NotePropertyName builtInDxvk -NotePropertyValue ([bool]$builtInDxvk) -Force
                $state | Add-Member -NotePropertyName builtInRenderer -NotePropertyValue $module -Force
            }
            $sourceProxy = if ($renderer -and $mode -in 'D3D9','D3D11') { $proxy }
            $state | Add-Member -NotePropertyName sourceProxy -NotePropertyValue $sourceProxy -Force
            $state | Add-Member -NotePropertyName portalBase -NotePropertyValue $binBase -Force
            $state | Add-Member -NotePropertyName proxyBase -NotePropertyValue $proxyBase -Force
            $state | Add-Member -NotePropertyName fullscreenDefault -NotePropertyValue $fullscreenDefault -Force
            $state | Add-Member -NotePropertyName fullscreenDefaultValue -NotePropertyValue $fullscreenDefaultValue -Force
            if ($mode) { $state | Add-Member -NotePropertyName payloadSchema -NotePropertyValue $schema -Force }
            $state | Add-Member -NotePropertyName hookEdits -NotePropertyValue $hookEdits -Force
            $state.files = $next
            $state.lastTransaction = $id
            if ($mode) { $state.version = $payload.version; $state.source = $payload.source }
            Assert-BridgeRhiUnchanged
            Assert-BridgeAdapterUnchanged
            Invoke-BridgeTestPoint 'BeforeCommit'
            Save-NexusJson $ledger $state
            Invoke-BridgeTestPoint 'AfterCommit'
        } catch {
            if ($TestInterrupt -and $_.Exception.Message -eq "Test interruption at $TestFailureStep") { throw }
            if (![IO.File]::Exists($ledger) -or (Get-Content -Raw -LiteralPath $ledger | ConvertFrom-Json).lastTransaction -ne $id) {
                Assert-BridgeRhiUnchanged
                Undo-NexusFiles $journal
                foreach ($op in $journal.ops) {
                    if ((Get-NexusHash $op.path) -ine $op.before) { throw "Rollback requires manual review. $($op.path)" }
                }
                [IO.File]::Delete($journalPath)
                Remove-NexusRollbackBackups $stateRoot $journal
            }
            throw
        }
        [IO.File]::Delete($journalPath)
        foreach ($op in $journal.ops) { Remove-NexusVerifiedBackup $stateRoot $op.backup $op.before }
        if ([IO.Directory]::Exists($txDir) -and !@(Get-ChildItem -LiteralPath $txDir -Force).Count) { [IO.Directory]::Delete($txDir) }
        if (!$mode) {
            foreach ($dir in @($state.dirs | Sort-Object -Unique | Sort-Object Length -Descending)) {
                if (Test-BridgeRhiClaim $ownership ([IO.Path]::GetRelativePath($gameDir, $dir).Replace('\','/'))) { continue }
                if ([IO.Directory]::Exists($dir) -and !@(Get-ChildItem -LiteralPath $dir -Force).Count) { [IO.Directory]::Delete($dir) }
            }
            [IO.File]::Delete($ledger)
        }
        return $result
    } finally {
        if ($preparation -and [IO.Directory]::Exists($preparation)) {
            foreach ($name in $freshDependency.hashes.Keys) { [IO.File]::Delete((Join-Path $preparation $name)) }
            if (!@(Get-ChildItem -LiteralPath $preparation -Force).Count) { [IO.Directory]::Delete($preparation) }
        }
        if ($lock) { $lock.Dispose() }
    }
}

$result = Invoke-BridgeManagement
if ($Json) { $result | ConvertTo-Json -Depth 8 -Compress } else { $result }
