# Offline sources for isolated Bridge tests. Stage nothing until the selected
# architecture, version, manifest and per-file build hashes all agree.
. (Join-Path $PSScriptRoot '../../tools/project-paths.ps1')

function Get-TestBridgeReceiptFile {
    param([string]$Bridge, $Build, [string]$Name, [int]$Bits)
    $rootPath = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
    $path = Resolve-NexusProjectPath $rootPath (Join-Path $Bridge $Name)
    $entries = @($Build.files | Where-Object { $_.name -ieq $Name })
    if ($entries.Count -ne 1 -or $entries[0].name -cne $Name -or
        (Get-FileHash -LiteralPath $path -ErrorAction Stop).Hash -ine $entries[0].sha256) {
        throw "Missing, duplicate or changed Bridge input: $Name"
    }
    if ($Bits) {
        $identity = [Diagnostics.FileVersionInfo]::GetVersionInfo($path)
        $machine = if ($Bits -eq 32) { 'I386' } else { 'Amd64' }
        $pe = [Reflection.PortableExecutable.PEReader]::new([IO.File]::OpenRead($path))
        try {
            if (!$pe.PEHeaders.IsDll -or $pe.PEHeaders.CoffHeader.Machine.ToString() -cne $machine -or
                $identity.OriginalFilename -cne [IO.Path]::GetFileName($Name) -or
                $identity.ProductVersion -cne $Build.version) {
                throw "Unexpected Bridge image: $Name"
            }
        } finally { $pe.Dispose() }
    }
    return $entries[0].sha256.ToUpperInvariant()
}

function Get-TestBridgeSourceComponent {
    param([string]$CandidateDirectory, [ValidateSet(32,64)][int]$Bits, [ValidateSet('VulkanWSI','WGL','DX10')][string]$Kind,
          [Nullable[bool]]$DevControl, [switch]$Offline)
    $rootPath = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
    $candidate = Resolve-NexusProjectPath $rootPath $CandidateDirectory
    $bridge = Join-Path $candidate 'bridge'
    $receipt = Resolve-NexusProjectPath $rootPath (Join-Path $bridge 'bridge-build.json')
    $build = Get-Content -LiteralPath $receipt -Raw | ConvertFrom-Json
    if ($build.schema -cne 'nr-nexus-bridge-build/1' -or $build.configuration -cne 'Release' -or
        $build.commit -cnotmatch '^[0-9a-f]{40}$' -or $build.devControl -isnot [bool] -or
        ($null -ne $DevControl -and $DevControl -ne $build.devControl)) {
        throw 'Unexpected Bridge build or configuration.'
    }
    $arch = if ($Bits -eq 32) { 'x86' } else { 'x64' }
    $files = [ordered]@{}
    $receiptSha = (Get-FileHash -LiteralPath $receipt).Hash
    foreach ($file in "renodx-dlss5-bridge.addon$Bits",'nexus-carrier.exe') {
        $files[$file] = Get-TestBridgeReceiptFile $bridge $build $file
    }
    if ($Kind -in 'WGL','DX10') {
        $file = if ($Kind -eq 'DX10') { "DX10/$arch/nexus-dx10.dll" } else { "nexus-wgl$Bits.dll" }
        $files[$file] = Get-TestBridgeReceiptFile $bridge $build $file $Bits
        return [ordered]@{dll=[IO.Path]::GetFileName($file); relative=$file; files=$files; receiptSha256=$receiptSha}
    }
    $directory = "VulkanWSI/$arch"
    $name = "nexus-vulkan-wsi$Bits"
    $files["$directory/$name.dll"] = Get-TestBridgeReceiptFile $bridge $build "$directory/$name.dll" $Bits
    $files["$directory/$name.json"] = Get-TestBridgeReceiptFile $bridge $build "$directory/$name.json"
    $manifest = Get-Content -LiteralPath (Join-Path $bridge "$directory/$name.json") -Raw | ConvertFrom-Json
    $layer = $manifest.layer
    if ($manifest.file_format_version -cne '1.2.1' -or $layer.name -cne 'VK_LAYER_NR_Nexus_WSI' -or
        $layer.type -cne 'GLOBAL' -or $layer.library_arch -isnot [string] -or $layer.library_arch -cne "$Bits" -or
        $layer.library_path -cne ".\$name.dll" -or $layer.api_version -cne '1.4.321' -or
        $layer.implementation_version -cne '1' -or $layer.PSObject.Properties['disable_environment'] -or
        $layer.PSObject.Properties['enable_environment']) {
        throw 'Invalid explicit Nexus Vulkan WSI manifest.'
    }
    if (!$Offline -and [Security.Principal.WindowsPrincipal]::new([Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
        [Security.Principal.WindowsBuiltInRole]::Administrator)) {
        throw 'Use a non-elevated process for a local Vulkan layer.'
    }
    foreach ($variable in 'VK_LAYER_PATH','VK_IMPLICIT_LAYER_PATH','VK_ADD_LAYER_PATH','VK_ADD_IMPLICIT_LAYER_PATH',
                          'VK_LOADER_LAYERS_DISABLE','DISABLE_VK_LAYER_reshade_1') {
        if ([Environment]::GetEnvironmentVariable($variable)) { throw "Conflicting Vulkan test environment: $variable" }
    }
    $enabled = @($env:VK_LOADER_LAYERS_ENABLE -split ',' | Where-Object { $_ })
    if ($layer.name -cnotin $enabled) { $enabled += $layer.name }
    return [ordered]@{
        directory=$directory; dll="$name.dll"; manifest="$name.json"; enable=($enabled -join ',')
        files=$files; receiptSha256=$receiptSha
    }
}

function Save-TestBridgeModule {
    param([Diagnostics.Process]$Process, [string]$DllPath, [string]$Sha256, [string]$Output)
    # Process is the original held Start-Process handle. The loader can still
    # be initializing when the observer first runs.
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $name = [IO.Path]::GetFileName($DllPath)
    do {
        if ($Process.HasExited) { break }
        $Process.Refresh()
        try { $mapped = @($Process.Modules | Where-Object ModuleName -IEQ $name) }
        catch [ComponentModel.Win32Exception] { $mapped = @() }
        if ($mapped.Count) {
            if ($Process.HasExited -or $mapped.Count -ne 1 -or $mapped[0].FileName -ine $DllPath -or
                (Get-FileHash -LiteralPath $DllPath).Hash -ine $Sha256) { throw "Unexpected mapped Bridge component: $name" }
            [ordered]@{pid=$Process.Id; created=$Process.StartTime.ToFileTimeUtc(); path=$mapped[0].FileName; sha256=$Sha256} |
                ConvertTo-Json | Set-Content -LiteralPath $Output
            return
        }
    } while ($timer.ElapsedMilliseconds -lt 6500 -and !$Process.WaitForExit(50))
    throw "Bridge component was not observed in the source process: $name"
}

function Get-TestWglEvidence {
    param([string]$Log, [uint64]$Generation, [bool]$Forced, [bool]$Covered)
    $entry = [regex]::Match($Log, "NR-WGL-FSE/2 policy=$([int]$Forced) installed=([01]) component=proxy")
    $format = [regex]::Match($Log, 'NR-WGL-PFD/1 GDI native=(\d+) selected=([1-9]\d*)')
    $swap = $Log.Contains('NR-WGL-SWAP/1 import=1')
    if (!$entry.Success -or !$swap -or ($Forced -and !$format.Success)) {
        throw 'Missing official WGL proxy, swap import or GDI format evidence.'
    }
    # New fixtures import both entry points. Installation alone says nothing
    # about a call. Only the dedicated CDS probe can verify an enter/leave.
    $states = [regex]::Matches($Log,"NR-BRIDGE WGL delegated=([01]) [^\r\n]*?generation=$Generation presented=(\d+) visible=([01])\b")
    $initial = $states.Count -gt 0 -and $states[0].Groups[1].Value -eq '0'
    $handoff = @($states | Where-Object {
        $_.Groups[1].Value -eq '1' -and [uint64]$_.Groups[2].Value -gt 0 -and $_.Groups[3].Value -eq '1'
    }).Count -gt 0
    if ($Covered -and $Forced -and (!$initial -or !$handoff)) { throw 'Missing initial source swap or visible WGL handoff.' }
    return [ordered]@{generation=$Generation; cds_installed=($entry.Groups[1].Value -eq '1'); swap_import=$swap
        native_format=$(if ($format.Success) { [int]$format.Groups[1].Value })
        selected_format=$(if ($format.Success) { [int]$format.Groups[2].Value })
        initial_source_swap=$initial; delegated=$handoff; covered_sample=$Covered}
}
