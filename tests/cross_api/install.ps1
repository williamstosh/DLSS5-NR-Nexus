#Requires -Version 7.1
# Non-executable games. Optional, preverified wrapper inputs are read-only
# test links, never loaded. No driver, registry or game installation is needed.
[CmdletBinding()]
param(
    [string]$OutputDirectory = "tmp/cross-api/install/$([guid]::NewGuid().ToString('N'))",
    [string]$D3D8To9File,
    [string]$DxvkDirectory,
    [string]$DgVoodooDirectory,
    [string]$ConverterArchiveDirectory,
    [switch]$OneClickOnly,
    [switch]$TestConverterDownload,
    [switch]$Schema2Only,
    [string]$OfficialSetupPath,
    [string]$OfficialInputDirectory
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot '../test-support.ps1')
$output = Initialize-TestOutput $OutputDirectory
$root = Join-Path $output 'fixture'
$package = Join-Path $root 'assembled'
$manage = Join-Path $PSScriptRoot '../../distribution/bridge/Manage.ps1'
$run = @{PackageRoot=$package;TestStoreRoot=$root}
$sha = 'a' * 40
$script:checks = 0
$outcome = 'Failed'

function Assert-Install([bool]$Result, [string]$Description) {
    if (!$Result) { throw "Bridge deployment check failed. $Description" }
    ++$script:checks
}

function Assert-Refused([scriptblock]$Command, [string]$Pattern) {
    try { $null = & $Command }
    catch {
        Assert-Install ($_.Exception.Message -match $Pattern) "Wrong failure for $Pattern. $($_.Exception.Message)"
        return
    }
    throw "Expected a failure matching $Pattern"
}

function Write-Fixture([string]$Name, [string]$Content) {
    $path = Join-Path $package $Name
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($path))
    [IO.File]::WriteAllText($path, $Content)
}

function New-FixtureImage([string]$Path, [int]$Bits, [string]$Import, [string]$Delayed, [switch]$Laa, [switch]$Dll) {
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($Path))
    $buffer = [byte[]]::new(1024)
    $pe = 64
    $optional = $pe + 24
    $size = if ($Bits -eq 32) { 224 } else { 240 }
    $section = $optional + $size
    $directories = $section - 128
    [BitConverter]::GetBytes(0x5a4d).CopyTo($buffer,0)
    [BitConverter]::GetBytes($pe).CopyTo($buffer,60)
    [BitConverter]::GetBytes(0x4550).CopyTo($buffer,$pe)
    [BitConverter]::GetBytes([uint16]$(if ($Bits -eq 32) { 0x14c } else { 0x8664 })).CopyTo($buffer,$pe+4)
    [BitConverter]::GetBytes(1).CopyTo($buffer,$pe+6)
    [BitConverter]::GetBytes([uint16]$size).CopyTo($buffer,$pe+20)
    [BitConverter]::GetBytes([uint16](2 + 0x20*[int]$Laa.IsPresent + 0x2000*[int]$Dll.IsPresent)).CopyTo($buffer,$pe+22)
    [BitConverter]::GetBytes([uint16]$(if ($Bits -eq 32) { 0x10b } else { 0x20b })).CopyTo($buffer,$optional)
    [BitConverter]::GetBytes(16).CopyTo($buffer,$directories-4)
    [Text.Encoding]::ASCII.GetBytes('.rdata').CopyTo($buffer,$section)
    [BitConverter]::GetBytes(512).CopyTo($buffer,$section+8)
    [BitConverter]::GetBytes(4096).CopyTo($buffer,$section+12)
    [BitConverter]::GetBytes(512).CopyTo($buffer,$section+16)
    [BitConverter]::GetBytes(512).CopyTo($buffer,$section+20)
    if ($Import) {
        [BitConverter]::GetBytes(4096).CopyTo($buffer,$directories+8)
        [BitConverter]::GetBytes(40).CopyTo($buffer,$directories+12)
        [BitConverter]::GetBytes(4352).CopyTo($buffer,524)
        [Text.Encoding]::ASCII.GetBytes($Import).CopyTo($buffer,768)
    }
    if ($Delayed) {
        [BitConverter]::GetBytes(4160).CopyTo($buffer,$directories+104)
        [BitConverter]::GetBytes(64).CopyTo($buffer,$directories+108)
        [BitConverter]::GetBytes(1).CopyTo($buffer,576)
        [BitConverter]::GetBytes(4416).CopyTo($buffer,580)
        [Text.Encoding]::ASCII.GetBytes($Delayed).CopyTo($buffer,832)
    }
    [IO.File]::WriteAllBytes($Path,$buffer)
}

function Get-FixtureHash([string]$Name) { (Get-FileHash -LiteralPath (Join-Path $package $Name)).Hash }

function Test-OneClickInstall {
    # Production Manage.ps1, genuine pinned converter archives, inert PE games.
    # Do not install any test dependency outside the fixture.
    $archives = @{
        dgVoodoo=(Join-Path $ConverterArchiveDirectory 'dg/dgVoodoo2_87_8.zip')
        DXVK=(Join-Path $ConverterArchiveDirectory 'vk/dxvk-3.2.1.tar.gz')
        d3d8to9=(Join-Path $ConverterArchiveDirectory '89/d3d8.dll')
    }
    $sandbox = Join-Path $root 'one-click'
    $local = @{PackageRoot=$package;TestStoreRoot=$sandbox}
    $cache = Join-Path $sandbox 'cache'
    $exe = Join-Path $sandbox 'ddraw/game.exe'
    $game = Split-Path -Parent $exe
    New-FixtureImage $exe 32 'ddraw.dll'
    $exeHash = (Get-FileHash $exe).Hash
    $preview = & $manage @local Install $exe -ConverterCache $cache -WhatIf
    $inspect = & $manage @local Inspect $exe -ConverterCache $cache -Json | ConvertFrom-Json
    Assert-Install ($preview.api -eq 'D3D11' -and $preview.graphicsPlan.route -eq 'dgvoodoo-dx11' -and
        $inspect.graphicsPlan.route -eq $preview.graphicsPlan.route -and $preview.graphicsPlan.downloadBytes -eq 9492099 -and
        'ddraw.dll' -in $preview.changed -and 'd3dimm.dll' -in $preview.changed -and 'dgVoodoo.conf' -in $preview.changed -and
        ![IO.Directory]::Exists($cache) -and ![IO.Directory]::Exists((Join-Path $sandbox 'state')) -and
        @(Get-ChildItem -LiteralPath $game -Force).Count -eq 1) 'Read-only plan and download estimate'
    $confirmation = & $manage @local Install $exe -Json -ConverterCache $cache | ConvertFrom-Json
    Assert-Install ($confirmation.action -eq 'needs-confirmation' -and ![IO.Directory]::Exists((Join-Path $sandbox 'state')) -and
        ![IO.Directory]::Exists($cache)) 'Noninteractive confirmation has no writes'
    $dg = @{ConverterArchive=$archives.dgVoodoo;AcceptDependencies=$true}
    $pending = Join-Path $game '.rhi-nexus-bridge-pending.json'
    [IO.File]::WriteAllText($pending,'{}')
    Assert-Install ((& $manage @local Inspect $exe).route -eq 'RhiManaged') 'Inspect recognizes pending RHI Bridge'
    Assert-Refused { & $manage @local Install $exe @dg } 'RHI owns'
    Assert-Install (@(Get-ChildItem -LiteralPath $game -Force).Count -eq 2 -and [IO.File]::ReadAllText($pending) -eq '{}') 'Pending RHI Bridge preserved'
    [IO.File]::Delete($pending)
    $pending = Join-Path $game '.rhi-graphics-dependencies.json'
    @(@{Plugin='NrNexus';Executable='game.exe';Original=0;Route='dgvoodoo-dx11';Bits=32;Created=$true;Pending=$true}) |
        ConvertTo-Json -AsArray | Set-Content -LiteralPath $pending
    Assert-Install ((& $manage @local Inspect $exe).route -eq 'RhiManaged') 'Inspect pending RHI dependency link'
    Assert-Refused { & $manage @local Install $exe @dg } 'pending graphics dependency'
    [IO.File]::Delete($pending)
    foreach ($step in 'ConverterFirst','ConverterLast','BridgeFirst','BeforeCommit','AfterCommit') {
        Assert-Refused { & $manage @local Install $exe @dg -TestFailureStep $step -TestInterrupt } 'Test interruption'
        $recovery = & $manage @local Recover $exe
        if ($step -eq 'AfterCommit') {
            Assert-Install ($recovery.previouslyCommitted -and [IO.File]::Exists((Join-Path $game 'dxgi.dll'))) 'Committed recover retains install'
            $null = & $manage @local Uninstall $exe
        } else { Assert-Install (!$recovery.previouslyCommitted) "Pending $step recovered" }
        Assert-Install (@(Get-ChildItem -LiteralPath $game -Force).Count -eq 1 -and (Get-FileHash $exe).Hash -eq $exeHash) "Rollback $step restores original game"
        Assert-Install ((& $manage @local Recover $exe).status -eq 'NoInterruptedTransaction') 'Repeat Recover is harmless'
    }
    Assert-Refused { & $manage @local Install $exe @dg -TestFailureStep BridgeFirst } 'Test interruption'
    Assert-Install (@(Get-ChildItem -LiteralPath $game -Force).Count -eq 1) 'Ordinary failure rolls back converter and Bridge'
    $installed = & $manage @local Install $exe @dg
    Assert-Install ($installed.converterOwnership -eq 'created-for-this-install' -and $installed.graphicsPlan.cached -and
        $installed.legacy.hashes.Count -eq 3 -and [IO.File]::Exists((Join-Path $game 'dxgi.dll'))) 'Automatic real DG assembly'
    $ledgerKey = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($game.ToUpperInvariant())))
    $ledgerPath = Join-Path $sandbox "state/$ledgerKey/ledger.json"
    $ledgerText = [IO.File]::ReadAllText($ledgerPath)
    $invalidOwner = $ledgerText | ConvertFrom-Json
    $invalidOwner.files += [pscustomobject]@{relative='ddraw.dll';hash=$installed.legacy.hashes['ddraw.dll']}
    [IO.File]::WriteAllText($ledgerPath,($invalidOwner | ConvertTo-Json -Depth 12))
    try { Assert-Refused { & $manage @local Update $exe } 'owned graphics converter|Unexpected bridge destination' }
    finally { [IO.File]::WriteAllText($ledgerPath,$ledgerText) }
    $update = & $manage @local Update $exe
    Assert-Install ($update.changed.Count -eq 0 -and $update.api -eq 'D3D11') 'Update preserves route and performs no duplicate writes'
    $pending = Join-Path $game '.rhi-nexus-bridge-pending.json'
    [IO.File]::WriteAllText($pending,'{}')
    Assert-Refused { & $manage @local Update $exe } 'RHI owns'
    Assert-Install ([IO.File]::Exists((Join-Path $game 'dxgi.dll')) -and [IO.File]::ReadAllText($pending) -eq '{}') 'Pending RHI Bridge blocks update before changes'
    [IO.File]::Delete($pending)
    $null = & $manage @local Uninstall $exe
    Assert-Install (@(Get-ChildItem -LiteralPath $game -Force).Count -eq 1 -and (Get-FileHash $exe).Hash -eq $exeHash) 'Owned DG uninstalled'
    Assert-Install ((& $manage @local Uninstall $exe).status -eq 'NotInstalled') 'Repeat Uninstall harmless'

    # Retain the actual converter when a separate plugin claims its files.
    $null = & $manage @local Install $exe @dg
    $ddrawHash = (Get-FileHash (Join-Path $game 'ddraw.dll')).Hash
    $link = Join-Path $game '.rhi-graphics-dependencies.json'
    @(@{Plugin='AnotherPlugin';Executable='game.exe';Original=0;Route='dgvoodoo-dx11';Bits=32;Created=$false;Pending=$false;Files=@{'ddraw.dll'=$ddrawHash}}) |
        ConvertTo-Json -AsArray | Set-Content -LiteralPath $link
    $removed = & $manage @local Uninstall $exe
    Assert-Install ('ddraw.dll' -in $removed.preserved -and 'd3dimm.dll' -in $removed.preserved -and
        (Get-FileHash (Join-Path $game 'ddraw.dll')).Hash -eq $ddrawHash -and [IO.File]::Exists($link)) 'Shared converter group retained'
    [IO.File]::Delete($link)
    $borrowed = & $manage @local Install $exe
    Assert-Install ($borrowed.converterOwnership -eq 'borrowed' -and $borrowed.graphicsPlan.action -eq 'reuse') 'Automatic verified external reuse'
    $null = & $manage @local Uninstall $exe
    Assert-Install ((Get-FileHash (Join-Path $game 'ddraw.dll')).Hash -eq $ddrawHash) 'Borrowed converter survives uninstall'

    $changed = Join-Path $sandbox 'changed/game.exe'
    New-FixtureImage $changed 32 'ddraw.dll'
    $null = & $manage @local Install $changed @dg
    $changedConfig = Join-Path (Split-Path -Parent $changed) 'dgVoodoo.conf'
    [IO.File]::AppendAllText($changedConfig,"`r`n; player configuration")
    $configHash = (Get-FileHash $changedConfig).Hash
    $removed = & $manage @local Uninstall $changed
    Assert-Install ('ddraw.dll' -in $removed.preserved -and (Get-FileHash $changedConfig).Hash -eq $configHash) 'Changed owned converter config preserves complete group'

    foreach ($case in @(@{bits=32;route='d3d8to9';adapter='d3d8to9';api='D3D9'},@{bits=64;route='dxvk-dx8';adapter='DXVK';api='Vulkan'})) {
        $target = Join-Path $sandbox "$($case.route)/game.exe"
        New-FixtureImage $target $case.bits 'd3d8.dll'
        $result = & $manage @local Install $target -GraphicsRoute $case.route -ConverterArchive $archives[$case.adapter] -AcceptDependencies
        Assert-Install ($result.api -eq $case.api -and $result.converterOwnership -eq 'created-for-this-install') "Genuine $($case.route) assembly"
        if ($case.api -eq 'Vulkan') { Assert-Install ((& $manage @local LaunchVulkan $target -WhatIf).layerDirectory -like '*Vulkan') 'Existing Vulkan launcher works' }
        $null = & $manage @local Uninstall $target
        Assert-Install (@(Get-ChildItem -LiteralPath (Split-Path -Parent $target) -Force).Count -eq 1) "Owned $($case.route) uninstalled"
    }
    $target = Join-Path $sandbox 'invalid/game.exe'
    New-FixtureImage $target 32 'd3d8.dll'
    $invalid = Join-Path $sandbox 'bad.zip'
    [IO.File]::WriteAllText($invalid,'invalid archive')
    Assert-Refused { & $manage @local Install $target -ConverterArchive $invalid -AcceptDependencies } 'archive verification failed'
    Assert-Install (@(Get-ChildItem -LiteralPath (Split-Path -Parent $target) -Force).Count -eq 1) 'Bad archive leaves game unchanged'
    if ($TestConverterDownload) {
        Assert-Refused { & $manage @local Install $target -GraphicsRoute d3d8to9 -ConverterCache $cache -AcceptDependencies -TestFailureStep Download } 'connect|proxy|连接|代理|拒绝'
        Assert-Install (@(Get-ChildItem -LiteralPath (Split-Path -Parent $target) -Force).Count -eq 1 -and
            ![IO.File]::Exists((Join-Path $cache 'd3d8.dll')) -and !@(Get-ChildItem -LiteralPath $cache -Force).Count) 'Network error leaves game and cache unchanged'
        $downloaded = & $manage @local Install $target -GraphicsRoute d3d8to9 -ConverterCache $cache -AcceptDependencies
        Assert-Install (!$downloaded.graphicsPlan.cached -and (Get-FileHash (Join-Path $cache 'd3d8.dll')).Hash -eq
            (Get-FileHash $archives.d3d8to9).Hash) 'Actual HTTP download verified'
        Write-Output "HTTP download: $($downloaded.graphicsPlan.asset.url) bytes=$((Get-Item (Join-Path $cache 'd3d8.dll')).Length) SHA256=$((Get-FileHash (Join-Path $cache 'd3d8.dll')).Hash)"
        $null = & $manage @local Uninstall $target
        $hot = & $manage @local Install $target -GraphicsRoute d3d8to9 -ConverterCache $cache -AcceptDependencies
        Assert-Install ($hot.graphicsPlan.cached -and $hot.graphicsPlan.downloadBytes -eq 0) 'Verified warm cache reuse'
        $null = & $manage @local Uninstall $target
        Assert-Install ([IO.File]::Exists((Join-Path $cache 'd3d8.dll'))) 'Uninstall preserves cache'
    }
}

function Save-FixturePackage([int]$Schema = 1) {
    foreach ($bits in 32,64) {
        $dll = if ($bits -eq 32) { 'Bridge/ReShade32.dll' } else { 'dxgi.dll' }
        $layer = if ($bits -eq 32) { 'Bridge/ReShade32.json' } else { 'Vulkan/ReShade64.json' }
        $source = if ($bits -eq 32) { 'Bridge/SOURCE32.json' } else { 'licenses/ReShade/SOURCE.json' }
        $notice = 'licenses/ReShade/Runtime/ReShade-LICENSE.md'
        Write-Fixture $layer (@{layer=@{name='VK_LAYER_reshade';library_path=".\ReShade$bits.dll"}} | ConvertTo-Json)
        Write-Fixture $source (@{
            schema='nr-nexus-reshade-source/1';architecture=if ($bits -eq 32) { 'x86' } else { 'x64' }
            dllSha256=Get-FixtureHash $dll;fullAddonLevel=2;addonApi=21;sourceRevision=if ($Schema -eq 2) { '564c6c1b0c5fe5861ce3adc3ce8573ef9ecd492a' } else { $sha }
            sourceTag='v6.9.1';configuration='Release';fileVersion='6.9.1.1';productVersion='6.9.1 UNOFFICIAL'
            vulkanManifest=@{sha256=Get-FixtureHash $layer}
            notices=@(@{path=$notice;sha256=Get-FixtureHash $notice})
        } | ConvertTo-Json -Depth 5)
    }
    $carrier = foreach ($name in $base) { @{path=$name;sha256=Get-FixtureHash $name} }
    Write-Fixture 'Vulkan/PAYLOAD.json' (ConvertTo-Json -InputObject $carrier)
    $files = foreach ($file in Get-ChildItem -LiteralPath $package -File -Recurse) {
        $name = [IO.Path]::GetRelativePath($package,$file.FullName).Replace('\','/')
        if ($name -notin $base -and $name -ne 'Bridge/PAYLOAD.json') {
            @{path=$name;bytes=$file.Length;sha256=Get-FixtureHash $name}
        }
    }
    Write-Fixture 'Bridge/PAYLOAD.json' (@{
        schema=$Schema;version='2.2.0';tag='unpublished';source=$sha;files=$files;coreSha256='c'*64;fullSha256='f'*64
    } | ConvertTo-Json -Depth 6)
}

function Test-LegacyInstall {
    $game = Join-Path $root 'converted'
    $exe = Join-Path $game 'game.exe'
    $wrapper = Join-Path $game 'd3d8.dll'
    $proxy = Join-Path $game 'd3d9.dll'
    $dx8 = @{LegacyApi='dx8';Adapter='d3d8to9';Api='D3D9'}
    $vk = @{LegacyApi='dx8.1';Adapter='DXVK';Api='Vulkan'}
    $dg = @{LegacyApi='dx7';Adapter='dgVoodoo';Api='D3D11'}
    New-FixtureImage $exe 32 'd3d8.dll'
    Assert-Refused { & $manage @run Install $exe -LegacyApi dx8 -Api D3D9 } 'Specify -LegacyApi'
    Assert-Refused { & $manage @run Install $exe -LegacyApi dx8 -Adapter DXVK } 'Specify -LegacyApi'
    Assert-Refused { & $manage @run Install $exe -LegacyApi dx8 -Adapter DXVK -Api D3D9 } 'to Vulkan'
    Assert-Refused { & $manage @run Install $exe @dx8 } 'Missing local'
    New-FixtureImage $wrapper 64 -Dll
    Assert-Refused { & $manage @run Install $exe @dx8 } 'Expected 32-bit'
    New-FixtureImage $wrapper 32 -Dll
    Assert-Refused { & $manage @run Install $exe @dx8 } 'changed DLL'
    Assert-Install ((& $manage @run Install $exe -Api D3D9 -WhatIf).proxy -eq 'd3d9.dll') 'Unrelated bundled renderer does not block native DX9'
    [IO.File]::Delete($wrapper)
    foreach ($name in '.rhi-legacy-graphics.json','rhi_install.txt','NR-Nexus-Carrier/rhi-bridge-install.json',
            'NR-Nexus-Carrier/NR-Nexus/rhi-nr-nexus.txt','RDXC_VULKAN_FOOTPRINT') {
        $marker = Join-Path $game $name
        [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($marker))
        [IO.File]::WriteAllText($marker,'{}')
        Assert-Install ((& $manage @run Inspect $exe @dx8).route -eq 'RhiManaged') 'RHI marker takes priority'
        Assert-Refused { & $manage @run Install $exe @dx8 } 'RHI owns'
        Assert-Install ([IO.File]::ReadAllText($marker) -ceq '{}') 'RHI marker preserved'
        [IO.File]::Delete($marker)
    }
    $pending = Join-Path $game '.rhi-legacy-graphics.pending'
    [void][IO.Directory]::CreateDirectory($pending)
    Assert-Refused { & $manage @run Install $exe @dx8 } 'RHI owns'
    [IO.Directory]::Delete($pending)
    New-FixtureImage $exe 64 'd3d8.dll'
    Assert-Refused { & $manage @run Install $exe @dx8 } 'No supported 64-bit'
    Assert-Refused { & $manage @run Install $exe @dg } 'No supported 64-bit'

    # Exercise configuration semantics without requiring a proprietary DLL.
    . (Join-Path $PSScriptRoot '../../distribution/bridge/Inspect.ps1')
    $conf = Join-Path $game 'dgVoodoo.conf'
    $config = "[General]`nOutputAPI = d3d11_fl11_0`n[DirectX]`nDisableAndPassThru = false`n"
    [IO.File]::WriteAllText($conf,$config)
    Assert-BridgeDgConfig $conf D3D11
    Assert-Refused { Assert-BridgeDgConfig $conf D3D12 } 'OutputAPI'
    [IO.File]::WriteAllText($conf,$config.Replace('false','true'))
    Assert-Refused { Assert-BridgeDgConfig $conf D3D11 } 'DisableAndPassThru'
    [IO.File]::WriteAllText($conf,$config + "[General]`nOutputAPI = d3d12_fl11_0")
    Assert-Refused { Assert-BridgeDgConfig $conf D3D11 } 'Duplicate'
    [IO.File]::Delete($conf)
    if ($D3D8To9File) {
        New-FixtureImage $exe 32 'd3d8.dll'
        Add-TestReadOnlyInputLink $output $D3D8To9File $wrapper
        Assert-Refused { & $manage @run Install $exe -Api D3D9 } 'Detected d3d8to9'
        $ini = Join-Path $game 'ReShade.ini'
        [IO.File]::WriteAllText($ini,"[GENERAL]`nUser=1")
        $preview = & $manage @run Install $exe @dx8 -WhatIf
        Assert-Install ($preview.proxy -eq 'd3d9.dll' -and 'd3d8.dll' -notin $preview.changed -and
            'ReShade.ini' -notin $preview.changed) 'd3d8to9 and existing settings are external'
        Assert-Refused { & $manage @run Install $exe @dx8 -FullscreenMode Borderless } 'unowned or changed configuration'
        $null = & $manage @run Install $exe @dx8
        Assert-Install ((Get-FileHash $proxy).Hash -eq (Get-FixtureHash 'Bridge/ReShade32.dll') -and
            (& $manage @run Update $exe).legacy.adapter -eq 'd3d8to9') 'Upgrade validates original adapter'
        Assert-Refused { & $manage @run Update $exe @vk } 'changing the graphics adapter route'
        $null = & $manage @run Uninstall $exe
        Assert-Install (![IO.File]::Exists($proxy) -and [IO.File]::ReadAllText($ini) -ceq "[GENERAL]`nUser=1" -and
            (Get-FileHash $wrapper).Hash -eq $preview.legacy.hashes['d3d8.dll']) 'Remove only the Bridge host'
        Remove-TestReadOnlyInputLink $output $wrapper
    }
    if ($DxvkDirectory) {
        foreach ($bits in 32,64) {
            $folder = Join-Path $root "dxvk$bits"
            $target = Join-Path $folder 'game.exe'
            New-FixtureImage $target $bits 'd3d8.dll'
            Add-TestReadOnlyInputLink $output (Join-Path $DxvkDirectory "x$bits/d3d8.dll") (Join-Path $folder 'd3d8.dll')
            Assert-Refused { & $manage @run Install $target @vk } 'Missing local DXVK input d3d9.dll'
            Add-TestReadOnlyInputLink $output (Join-Path $DxvkDirectory "x$bits/d3d9.dll") (Join-Path $folder 'd3d9.dll')
            $preview = & $manage @run Install $target @vk -WhatIf
            Assert-Install (!$preview.proxy -and $preview.legacy.hashes.Count -eq 2 -and
                "NR-Nexus-Carrier/Vulkan/ReShade$bits.dll" -in $preview.changed) 'DXVK uses the matched private layer'
            if ($bits -eq 32) {
                $null = & $manage @run Install $target @vk
                $null = & $manage @run LaunchVulkan $target -WhatIf
                Remove-TestReadOnlyInputLink $output (Join-Path $folder 'd3d8.dll')
                Assert-Refused { & $manage @run LaunchVulkan $target -WhatIf } 'Missing local DXVK input'
                Assert-Refused { & $manage @run Update $target } 'Missing local DXVK input'
                $null = & $manage @run Uninstall $target
                Assert-Install ([IO.File]::Exists((Join-Path $folder 'd3d9.dll'))) 'DXVK remains external even after losing a peer'
            }
        }
    }
    if ($DgVoodooDirectory) {
        $folder = Join-Path $root 'dg'
        $target = Join-Path $folder 'game.exe'
        $local = Join-Path $folder 'dgVoodoo.conf'
        New-FixtureImage $target 32 'ddraw.dll'
        Add-TestReadOnlyInputLink $output (Join-Path $DgVoodooDirectory 'MS/x86/DDraw.dll') (Join-Path $folder 'ddraw.dll')
        Assert-Refused { & $manage @run Install $target @dg } 'Missing local dgVoodoo input d3dimm.dll'
        Add-TestReadOnlyInputLink $output (Join-Path $DgVoodooDirectory 'MS/x86/D3DImm.dll') (Join-Path $folder 'd3dimm.dll')
        Assert-Refused { & $manage @run Install $target @dg } 'Missing local dgVoodoo input dgVoodoo.conf'
        [IO.File]::WriteAllText($local,$config)
        New-FixtureImage (Join-Path $folder 'dxgi.dll') 32 -Dll
        Assert-Refused { & $manage @run Install $target @dg } 'Existing graphics host'
        [IO.File]::Delete((Join-Path $folder 'dxgi.dll'))
        $actual = & $manage @run Install $target @dg
        Assert-Install ($actual.proxy -eq 'dxgi.dll' -and $actual.legacy.hashes.Count -eq 3) 'Verified local dgVoodoo DX11 path'
        [IO.File]::WriteAllText($local,$config.Replace('d3d11','d3d12'))
        Assert-Refused { & $manage @run Update $target } 'OutputAPI'
        $null = & $manage @run Uninstall $target
        Assert-Install ([IO.File]::ReadAllText($local) -ceq $config.Replace('d3d11','d3d12') -and
            @(Get-ChildItem -LiteralPath $folder -File).Count -eq 4) 'Preserve dgVoodoo DLLs and edited local settings'
    }
}

function Test-FullscreenMode {
    $dir = Join-Path $root 'source-mode'
    $exe = Join-Path $dir 'render.exe'
    $ini = Join-Path $dir 'ReShade.ini'
    $carrierIni = Join-Path $dir 'NR-Nexus-Carrier/ReShade.ini'
    New-FixtureImage $exe 32 'd3d11.dll'
    $choices = (Get-Command $manage).Parameters['FullscreenMode'].Attributes | Where-Object { $_ -is [Management.Automation.ValidateSetAttribute] }
    Assert-Install (($choices.ValidValues -join ',') -ceq 'Follow,Borderless,Auto') 'Follow, Force and Auto retain stable source preferences'
    foreach ($content in "[NR-Nexus-Bridge]`nSourceWindowed=1","[NR-Nexus-Bridge]`nSourceBorderless=0","[NR-Nexus-Bridge]`nSourceWindowed=0",
            "[RenoDX.DLSS5]`nNRFullscreenMode=0","[RenoDX.DLSS5]`nNRFullscreenMode=1","[RenoDX.DLSS5]`nNRFullscreenMode=2","[RenoDX.DLSS5]`nNRFullscreenMode=7") {
        [IO.File]::WriteAllText($ini,$content)
        $preview = & $manage @run Install $exe -WhatIf
        Assert-Install (!$preview.fullscreenMode -and 'ReShade.ini' -notin $preview.changed -and
            [IO.File]::ReadAllText($ini) -ceq $content) 'Default cannot supersede a saved mode or legacy switch'
    }
    $original = [string][char]0xfeff + "[NR-Nexus-Bridge]`nSourceWindowed=1`nSourceBorderless=1`n[RenoDX.DLSS5]`nNRFullscreenMode=7`nNRHdrPeakNits=1800`n[OTHER]`nKeep=1"
    [IO.File]::WriteAllText($ini,$original)
    $preview = & $manage @run Install $exe -FullscreenMode Follow -WhatIf -Json | ConvertFrom-Json
    $planned = $preview.files | Where-Object destination -eq 'ReShade.ini'
    Assert-Install ($preview.fullscreenMode -eq 'Follow' -and $planned.operation -eq 'Update' -and
        $planned.sourceRoot -eq 'Generated' -and [IO.File]::ReadAllText($ini) -ceq $original) 'Read-only source mode preview'
    $null = & $manage @run Install $exe -FullscreenMode Follow
    $follow = $original.Replace('NRFullscreenMode=7','NRFullscreenMode=0')
    Assert-Install ([IO.File]::ReadAllText($ini) -ceq $follow.Substring(1) -and (Get-FileHash -LiteralPath $ini).Hash -eq $planned.sha256 -and
        [IO.File]::ReadAllText($carrierIni).Contains('NRHdrPeakNits=1800') -and
        ![IO.File]::ReadAllText($carrierIni).Contains('NRFullscreenMode')) 'Follow is source-only and leaves both legacy keys intact'
    foreach ($choice in 'Borderless','Auto','Follow') {
        $value = if ($choice -eq 'Borderless') { 1 } elseif ($choice -eq 'Auto') { 2 } else { 0 }
        $result = & $manage @run Update $exe -FullscreenMode $choice
        Assert-Install ($result.changed.Count -eq 1 -and 'ReShade.ini' -in $result.changed -and
            [IO.File]::ReadAllText($ini) -ceq $original.Substring(1).Replace('NRFullscreenMode=7',"NRFullscreenMode=$value")) "Explicit $choice preserves unrelated settings"
    }
    [IO.File]::WriteAllText($ini,"[RenoDX.DLSS5]`nNRHdrPeakNits=1800")
    $result = & $manage @run Update $exe
    Assert-Install (!$result.fullscreenMode -and $result.changed.Count -eq 0 -and
        ![IO.File]::ReadAllText($ini).Contains('NRFullscreenMode')) 'An omitted Update choice never seeds a missing value'
    Assert-Refused { & $manage @run Uninstall $exe -FullscreenMode Follow -WhatIf } 'only for Install or Update'
    $null = & $manage @run Uninstall $exe
    $result = & $manage @run Install $exe
    Assert-Install ($result.fullscreenMode -eq 'Auto' -and [IO.File]::ReadAllText($ini) -ceq
        "[RenoDX.DLSS5]`nNRFullscreenMode=2`nNRHdrPeakNits=1800") 'New installs default to Auto without changing line endings'
    [IO.File]::WriteAllText($ini,"[RenoDX.DLSS5]`nNRFullscreenMode=1`nNRHdrPeakNits=1800")
    $null = & $manage @run Uninstall $exe
    Assert-Install ([IO.File]::ReadAllText($ini).Contains('NRFullscreenMode=1')) 'Preserve a later player choice on uninstall'
}

function Test-PortalInstall {
    $game = Join-Path $root 'Portal 2 [x86]'
    $exe = Join-Path $game 'portal2.exe'
    $renderer = Join-Path $game 'bin/shaderapidx9.dll'
    $proxy = Join-Path $game 'bin/d3d9.dll'
    $legacy = Join-Path $game 'd3d9.dll'
    $ini = Join-Path $game 'ReShade.ini'
    $carrierIni = Join-Path $game 'NR-Nexus-Carrier/ReShade.ini'
    $nested = Join-Path $game 'bin/rhi_install.txt'
    $receipt = Join-Path $game 'rhi_install.txt'
    New-FixtureImage $exe 32 -Laa
    Assert-Install ((& $manage @run Inspect $exe).route -eq 'SelectApi') 'Filename alone does not select a renderer'
    New-FixtureImage $renderer 64 'd3d9.dll' -Dll
    Assert-Refused { & $manage @run Install $exe -Api D3D9 } '32-bit D3D9 renderer'
    New-FixtureImage $renderer 32 -Delayed 'D3D9.dll' -Dll
    $other = Join-Path $game 'shaderapidx9.dll'
    New-FixtureImage $other 64 'd3d9.dll' -Dll
    $hint = & $manage @run Inspect $exe
    Assert-Install ($hint.selection -eq 'RendererImportHint' -and $hint.imports.Count -eq 0 -and
        $hint.selectedApi -eq 'D3D9' -and $hint.proxy -ceq 'bin/d3d9.dll' -and $hint.x86AddressSpaceGiB -eq 4 -and
        $hint.rendererModule -ceq 'bin/shaderapidx9.dll') 'Only the matching x86 renderer supplies the D3D9 hint'
    New-FixtureImage $other 32 'd3d9.dll' -Dll
    Assert-Refused { & $manage @run Install $exe -Api D3D9 -WhatIf } 'Ambiguous D3D9'
    [IO.File]::Delete($other)
    [IO.File]::WriteAllText($nested,'{"nrMethod":"NrNexus"}')
    Assert-Install ((& $manage @run Inspect $exe).route -eq 'RhiManaged') 'RHI management in bin'
    Assert-Refused { & $manage @run Install $exe } 'RHI already manages'
    [IO.File]::WriteAllText($nested,'{"installedAs":"D3D9.dll"}')
    Assert-Refused { & $manage @run Install $exe } 'RHI owns a bridge destination'
    [IO.File]::Delete($nested)
    [IO.File]::WriteAllText($receipt,'{"folders":["bin"]}')
    Assert-Refused { & $manage @run Install $exe } 'RHI owns a bridge destination'
    [IO.File]::Delete($receipt)
    [IO.File]::WriteAllText($proxy,'not ours')
    Assert-Refused { & $manage @run Install $exe } 'Existing graphics'
    [IO.File]::Delete($proxy)
    $preview = & $manage @run Install $exe -WhatIf
    Assert-Install ($preview.payloadSchema -eq 1 -and 'nexus-wgl32.dll' -notin $preview.changed -and
        ($preview.files | Where-Object destination -eq 'bin/d3d9.dll').source -ceq 'Bridge/ReShade32.dll' -and
        'ReShade.ini' -in $preview.changed -and ![IO.File]::Exists($ini)) 'Preview maps the 32-bit host to bin'
    $null = & $manage @run Install $exe
    $seed = [IO.File]::ReadAllText($ini)
    Assert-Install ($seed.Contains("[INSTALL]`r`nBasePath=..`r`n") -and $seed.Contains("[RenoDX.DLSS5]`r`nNRFullscreenMode=2`r`n") -and ![IO.File]::Exists($legacy) -and
        (Get-FileHash -LiteralPath $proxy).Hash -eq (Get-FixtureHash 'Bridge/ReShade32.dll') -and
        [IO.File]::Exists((Join-Path $game 'renodx-dlss5-bridge.addon32')) -and
        ![IO.File]::Exists((Join-Path $game 'renodx-dlss5-bridge.addon64')) -and
        [IO.File]::Exists((Join-Path $game 'NR-Nexus-Carrier/renodx-dlss5.addon64')) -and
        @(Get-ChildItem -LiteralPath (Split-Path -Parent $proxy) -Force).Count -eq 2) 'Portal 2 frontend and Carrier isolation'
    $user = "[RenoDX.DLSS5]`r`nNRHdrPeakNits=1700`r`nNeuralUplift=1`r`n[OTHER]`r`nPrivate=1`r`n"
    [IO.File]::AppendAllText($carrierIni,$user)
    $rootSettings = "[RenoDX.DLSS5]`r`nNRHdrRhiPeakNits=800`r`nNRHdrPeakNits=500`r`nNeuralUplift=0`r`n"
    [IO.File]::AppendAllText($ini,$rootSettings)
    $preview = & $manage @run Update $exe -WhatIf -Json
    Assert-Install ($preview -notmatch 'Private|Uplift|1700' -and [IO.File]::ReadAllText($carrierIni).EndsWith($user)) 'Preview protects settings'
    $updated = & $manage @run Update $exe
    $changed = [IO.File]::ReadAllText($carrierIni)
    Assert-Install ($updated.changed.Count -eq 1 -and $changed.Contains("NRHdrRhiPeakNits=800`r`n") -and
        $changed.Replace("NRHdrRhiPeakNits=800`r`n",'').EndsWith($user)) 'Update synchronizes only the installer peak'
    [IO.File]::WriteAllText($ini,$seed + $rootSettings.Replace('800','4001'))
    Assert-Install ((& $manage @run Update $exe).changed.Count -eq 0) 'Invalid RHI hint does not overwrite a valid peak'
    [IO.File]::WriteAllText($ini,$seed + $rootSettings.Replace('800','0'))
    $null = & $manage @run Update $exe -Api Vulkan -FullscreenMode Borderless
    $restored = [IO.File]::ReadAllText($ini)
    Assert-Install (![IO.File]::Exists($proxy) -and !$restored.Contains('BasePath') -and $restored.Contains('NRFullscreenMode=1') -and
        $restored.EndsWith($rootSettings.Replace('800','0')) -and [IO.File]::ReadAllText($carrierIni) -ceq
        $changed.Replace('NRHdrRhiPeakNits=800','NRHdrRhiPeakNits=0')) 'Switch to Vulkan undoes just the redirect and honors RHI auto'
    $null = & $manage @run LaunchVulkan $exe -WhatIf
    $null = & $manage @run Update $exe -Api D3D9
    Assert-Install ([IO.File]::Exists($proxy) -and [IO.File]::ReadAllText($ini).Contains('BasePath=..') -and
        ![IO.File]::Exists((Join-Path $game 'NR-Nexus-Carrier/Vulkan/ReShade32.dll'))) 'Return to the nested proxy'
    $null = & $manage @run Uninstall $exe
    Assert-Install (![IO.File]::Exists($proxy) -and [IO.File]::ReadAllText($ini) -ceq $restored -and
        [IO.File]::Exists($renderer) -and [IO.File]::Exists($carrierIni)) 'Uninstall removes the managed key while preserving user changes'

    # Simulate a previous kit which owned a root proxy and had no portalBase field.
    $original = [string][char]0xfeff + "[INSTALL]`nKeep=1`n[RenoDX.DLSS5]`nNRHdrRhiPeakNits=1000`n[NR-Nexus-Bridge]`nEnabled=0`n"
    [IO.File]::WriteAllText($ini,$original)
    $iniHash = (Get-FileHash -LiteralPath $ini).Hash
    New-FixtureImage $legacy 32 -Dll
    $key = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($game.ToUpperInvariant())))
    $owner = Join-Path $root "state/$key"
    $ledger = Join-Path $owner 'ledger.json'
    $old = @{schema=1;exe=$exe;api='D3D9';lastTransaction='';version='old';source=$sha;dirs=@()
        files=@(@{relative='d3d9.dll';hash=(Get-FileHash -LiteralPath $legacy).Hash})}
    [IO.File]::WriteAllText($ledger,($old | ConvertTo-Json -Depth 5))
    $locked = [IO.File]::Open($legacy,'Open','Read','Read')
    try { Assert-Refused { & $manage @run Update $exe } 'Delete|used by another process|占用|正在使用' }
    finally { $locked.Dispose() }
    Assert-Install ([IO.File]::Exists($legacy) -and ![IO.File]::Exists($proxy) -and
        (Get-FileHash -LiteralPath $ini).Hash -eq $iniHash -and ![IO.File]::Exists((Join-Path $owner 'journal.json'))) 'Rollback removes partially migrated bin proxy'
    $null = & $manage @run Update $exe
    Assert-Install (![IO.File]::Exists($legacy) -and [IO.File]::Exists($proxy) -and
        [IO.File]::ReadAllText($ini).Contains("[INSTALL]`nBasePath=..`nKeep=1")) 'Migrate an owned legacy root proxy without replacing the existing INI'
    $id = [guid]::NewGuid().ToString('N')
    $journal = Join-Path $owner 'journal.json'
    $backup = Join-Path $owner "transaction-$id/backup-$id"
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($backup))
    [IO.File]::Move($proxy,$backup)
    $op = @{path=$proxy;before=(Get-FileHash -LiteralPath $backup).Hash;after=$null;backup=$backup}
    $backupIni = Join-Path $owner "transaction-$id/backup-$([guid]::NewGuid().ToString('N'))"
    [IO.File]::Move($ini,$backupIni)
    [IO.File]::WriteAllText($ini,$original)
    $opIni = @{path=$ini;before=(Get-FileHash -LiteralPath $backupIni).Hash;after=$iniHash;backup=$backupIni}
    @{exe=$exe;id=$id;ops=@($op,$opIni);dirs=@()} | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath $journal
    [IO.File]::WriteAllText($nested,'{"files":["d3d9.dll"]}')
    Assert-Refused { & $manage @run Recover $exe } 'RHI owns a recovery target'
    [IO.File]::Delete($nested)
    $savedIni = [IO.File]::ReadAllBytes($backupIni)
    [IO.File]::AppendAllText($backupIni,'external change')
    Assert-Refused { & $manage @run Recover $exe } 'Recovery backup missing or changed'
    Assert-Install ((Get-FileHash -LiteralPath $ini).Hash -eq $iniHash -and ![IO.File]::Exists($proxy)) 'A changed backup stops recovery before any mutation'
    [IO.File]::WriteAllBytes($backupIni,$savedIni)
    $null = & $manage @run Recover $exe
    Assert-Install ((Get-FileHash -LiteralPath $proxy).Hash -eq $op.before -and
        (Get-FileHash -LiteralPath $ini).Hash -eq $opIni.before) 'Recover the nested proxy and redirected configuration together'
    Assert-Install ([IO.File]::ReadAllText($ini).Contains("[NR-Nexus-Bridge]`nEnabled=0")) 'Recover retains the disabled Bridge setting'
    [IO.File]::WriteAllText($nested,'{"files":["d3d9.dll"]}')
    [IO.File]::Delete($renderer)
    $removed = & $manage @run Uninstall $exe
    Assert-Install ('bin/d3d9.dll' -in $removed.preserved -and [IO.File]::Exists($proxy) -and
        (Get-FileHash -LiteralPath $ini).Hash -eq $iniHash) 'Uninstall honors new nested ownership and restores the original BOM and line endings'

    $custom = Join-Path $root 'dynamic/Portal2.exe'
    $customIni = Join-Path $root 'dynamic/ReShade.ini'
    New-FixtureImage $custom 32
    New-FixtureImage (Join-Path $root 'dynamic/bin/shaderapidx9.dll') 32 -Dll
    [IO.File]::WriteAllText($customIni,'[INSTALL]')
    Assert-Install ((& $manage @run Inspect $custom).route -eq 'SelectApi' -and
        (& $manage @run Inspect $custom -Api D3D9).route -eq 'Bridge') 'A dynamic renderer needs an explicit choice'
    $null = & $manage @run Install $custom -Api D3D9
    $null = & $manage @run Uninstall $custom
    Assert-Install ([IO.File]::ReadAllText($customIni) -ceq '[INSTALL]') 'Preserve a header without a trailing line ending'
    [IO.File]::Delete($customIni)
    $null = & $manage @run Install $custom -Api D3D9
    $override = "[INSTALL]`r`nBasePath=..\UserProfile`r`n"
    [IO.File]::WriteAllText($customIni,$override)
    Assert-Refused { & $manage @run Update $custom -Api Vulkan } 'Non-default ReShade'
    $null = & $manage @run Uninstall $custom
    Assert-Install ([IO.File]::ReadAllText($customIni) -ceq $override) 'Do not restore over a user-edited redirect'
}

function Test-RhiInputs {
    $game = Join-Path $root 'rhi-target'
    $exe = Join-Path $game 'render.exe'
    $manifest = Join-Path $game 'rhi_install.txt'
    $stage = Join-Path $root 'Data/nr-nexus'
    $cache = Join-Path $root 'Data/nr-nexus-runtime-cache'
    $index = 'RHI-Nexus-v2.2.0-manifest.json'
    $runtime = 'NR-Nexus/nvngx_dlssnr.dll'
    $digest = Get-FixtureHash $runtime
    $cacheFile = Join-Path $cache $digest
    $receipt = Join-Path $stage 'rhi-payload.json'
    $versionFile = Join-Path $stage 'version.txt'
    New-FixtureImage $exe 32 'd3d9.dll'
    [void][IO.Directory]::CreateDirectory($cache)
    Assert-Refused { & $manage @run Install $exe -RhiStage $game } 'must not overlap'
    Assert-Refused { & $manage @run Install $exe -RhiStage $stage -RhiRuntimeCache $cache } 'Use only one'
    [IO.File]::WriteAllText($manifest,'{broken')
    Assert-Refused { & $manage @run Install $exe } 'Cannot verify RHI ownership'
    [IO.File]::WriteAllText($manifest,'{"nrMethod":"Uplift","files":[]}')
    Assert-Install ((& $manage @run Inspect $exe).route -eq 'RhiManaged') 'Existing RHI method takes priority'
    Assert-Refused { & $manage @run Install $exe } 'RHI already manages'
    [IO.File]::WriteAllText($manifest,'{"components":{"NrNexus":{"files":["renodx-dlss5.addon64"]}}}')
    Assert-Refused { & $manage @run Install $exe } 'RHI already manages'
    foreach ($conflict in '{"installedAs":"d3d9.dll"}','{"sharedFiles":{"D3D9.DLL":["OptiScaler"]}}',
            '{"folders":["NR-Nexus-Carrier"]}','{"components":{"Other":{"files":["NR-Nexus-Carrier\\dxgi.dll"]}}}') {
        [IO.File]::WriteAllText($manifest,$conflict)
        Assert-Refused { & $manage @run Install $exe } 'RHI owns a bridge destination'
    }
    $disjoint = '{"component":"OptiScaler","installedAs":"winmm.dll","files":["winmm.dll"],"folders":["OptiScaler"],"components":{},"nrMethod":null}'
    [IO.File]::WriteAllText($manifest,$disjoint)
    $rows = foreach ($name in $base + 'licenses/LICENSE') {
        $path = Join-Path $package $name
        $dest = if ($name -like 'licenses/*') { "NR-Nexus/$name" } else { $name }
        $row = @{path=$name;destination=$dest;bytes=(Get-Item -LiteralPath $path).Length;sha256=Get-FixtureHash $name}
        if ($name -eq $runtime) { $row.source='dlssnr'; $row.entry='nvngx_dlssnr.dll' }
        # Only generated, inert fixture data is moved between these test directories.
        $staged = Join-Path $stage $dest
        [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($staged))
        if ($name -eq $dest) { [IO.File]::Move($path,$staged) }
        else { [IO.File]::WriteAllText($staged,"Fixture $name") }
        $row
    }
    $receiptRows = foreach ($row in $rows) { @{path=$row.destination;bytes=$row.bytes;sha256=$row.sha256} }
    @{version='2.2.0';files=$receiptRows} | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $receipt
    [IO.File]::WriteAllText($versionFile,'2.1.0')
    Assert-Refused { & $manage @run Install $exe -RhiStage $stage } 'staging receipt'
    [IO.File]::WriteAllText($versionFile,'2.2.0')
    $preview = & $manage @run Install $exe -RhiStage $stage -WhatIf -Json | ConvertFrom-Json
    $mapped = $preview.files | Where-Object destination -eq "NR-Nexus-Carrier/$runtime"
    Assert-Install ($preview.rhiInputFiles -eq $base.Count -and $mapped.sourceRoot -eq 'RhiStage' -and
        $mapped.source -ceq $runtime) 'Kit and staged RHI receipt map without Full'
    $null = & $manage @run Install $exe -RhiStage $stage
    $installed = Join-Path $game "NR-Nexus-Carrier/$runtime"
    Assert-Install ((Get-FileHash -LiteralPath $installed).Hash -eq $digest -and
        [IO.File]::ReadAllText($manifest) -ceq $disjoint) 'Read-only reuse with unrelated RHI components'
    foreach ($row in $rows) {
        $staged = Join-Path $stage $row.destination
        Assert-Install ((Get-FileHash -LiteralPath $staged).Hash -eq $row.sha256) "Staging file untouched $($row.path)"
        if ($row.path -in $base) {
            $target = if ($row.path -eq $runtime) { $cacheFile } else { Join-Path $package $row.path }
            [IO.File]::Move($staged,$target)
        }
    }
    $metadata = @{
        schema=1;version='2.2.0';files=$rows;sources=@{dlssnr=@{version='310.9.16.0'}}
        core=@{name='RHI-Nexus-v2.2.0-core.zip';sha256='b'*64;bytes=100}
        full=@{name='NR-Nexus-v2.2.0-windows-x64.zip';sha256='f'*64;bytes=1000}
    }
    Write-Fixture $index ($metadata | ConvertTo-Json -Depth 5)
    Assert-Refused { & $manage @run Update $exe -RhiRuntimeCache $cache } 'same Full and Core'
    $metadata.core.sha256='c'*64
    Write-Fixture $index ($metadata | ConvertTo-Json -Depth 5)
    [IO.File]::AppendAllText($cacheFile,'bad')
    Assert-Refused { & $manage @run Update $exe -RhiRuntimeCache $cache } 'mismatched package file'
    New-FixtureImage $cacheFile 64 -Dll
    [IO.File]::Delete($installed)
    $preview = & $manage @run Update $exe -RhiRuntimeCache $cache -WhatIf
    $mapped = $preview.files | Where-Object destination -eq "NR-Nexus-Carrier/$runtime"
    Assert-Install ($preview.rhiInputFiles -eq 1 -and $preview.rhiInputBytes -eq (Get-Item -LiteralPath $cacheFile).Length -and
        $mapped.sourceRoot -eq 'RhiRuntimeCache' -and $mapped.source -ceq $digest) 'Core and verified cache object'
    $null = & $manage @run Update $exe -RhiRuntimeCache $cache
    Assert-Install ((Get-FileHash -LiteralPath $installed).Hash -eq $digest) 'Update restored a missing runtime'
    [IO.File]::WriteAllText($manifest,'{"files":["D3D9.dll"]}')
    Assert-Refused { & $manage @run Update $exe -RhiRuntimeCache $cache } 'RHI owns a bridge destination'
    $remove = & $manage @run Uninstall $exe
    Assert-Install ('d3d9.dll' -in $remove.preserved -and [IO.File]::Exists((Join-Path $game 'd3d9.dll')) -and
        [IO.File]::ReadAllText($manifest) -ceq '{"files":["D3D9.dll"]}' -and (Get-FileHash -LiteralPath $cacheFile).Hash -eq $digest -and
        ![IO.File]::Exists($installed)) 'Keep new RHI owner and cache on uninstall'
    [IO.File]::Move($cacheFile,(Join-Path $package $runtime))
    [IO.File]::Delete((Join-Path $package $index))
}

try {
    $base = @('NR-Nexus/VERSION.txt','NR-Nexus/DEPENDENCIES.json','NR-Nexus/nexus-temporal.dll',
        'NR-Nexus/nvngx_dlssnr.dll','NR-Nexus/licenses/RenoFX/LICENSE','NR-Nexus/licenses/temporal/NVIDIA-VFG/Notice.txt',
        'renodx-dlss5.addon64','reshade-shaders/Shaders/NR Nexus.fx')
    foreach ($name in $base + @('Bridge/Manage.ps1','Bridge/Inspect.ps1','Vulkan/GameFiles.ps1',
            'licenses/LICENSE','licenses/THIRD_PARTY_NOTICES.md','licenses/ReShade/Runtime/ReShade-LICENSE.md',
            'licenses/RenoDX/LICENSE','licenses/NVIDIA-DLSS/LICENSE.txt')) { Write-Fixture $name "Fixture $name" }
    Write-Fixture 'Vulkan/Compatibility.ini' ("[blocked.exe]" + [Environment]::NewLine + 'Banned=1')
    $version = @('Version: 2.2.0','Tag: unpublished',"Source: $sha") -join [Environment]::NewLine
    Write-Fixture 'NR-Nexus/VERSION.txt' $version
    foreach ($file in @('dxgi.dll','renodx-dlss5.addon64','NR-Nexus/nexus-temporal.dll','NR-Nexus/nvngx_dlssnr.dll',
            'Bridge/renodx-dlss5-bridge.addon64','Bridge/nexus-carrier.exe','Bridge/renodx-dlss5-bridge.addon32','Bridge/ReShade32.dll')) {
        New-FixtureImage (Join-Path $package $file) $(if ($file -match '32(\.dll)?$') { 32 } else { 64 }) -Dll:(!$file.EndsWith('.exe'))
    }
    Save-FixturePackage
    if ($ConverterArchiveDirectory) { Test-OneClickInstall }
    if ($OneClickOnly) {
        if (!$ConverterArchiveDirectory) { throw 'Supply the verified converter archive directory.' }
        [pscustomobject]@{status='Passed';evidence='STATIC+MOCK+REAL_CONVERTER';checks=$script:checks;gameStarted=$false} |
            ConvertTo-Json | Set-Content -LiteralPath (Join-Path $output 'result.json')
        $outcome = 'Passed'
        Write-Output "$script:checks one-click deployment checks passed. $output"
        return
    }
    if ($Schema2Only) {
        . (Join-Path $PSScriptRoot 'package-install.ps1')
        Test-BridgeComponents
        $outcome = 'Passed'
        Write-Output "$script:checks schema 2 deployment checks passed. $output"
        return
    }
    Test-LegacyInstall
    Test-FullscreenMode
    Test-PortalInstall
    $game = Join-Path $root 'game [case] 用户'
    $exe = Join-Path $game 'render.exe'
    $ini = Join-Path $game 'ReShade.ini'
    $carrier = Join-Path $game 'NR-Nexus-Carrier'
    $proxy = Join-Path $game 'd3d9.dll'
    $addon = Join-Path $game 'renodx-dlss5-bridge.addon32'
    $config = Join-Path $carrier 'ReShade.ini'
    $blocked = Join-Path $game 'blocked.exe'
    New-FixtureImage $blocked 32 'd3d9.dll'
    Assert-Refused { & $manage @run Install $blocked } 'Banned'
    New-FixtureImage $exe 32 'D3D10_1.dll' 'd3d10.dll' -Laa
    $info = & $manage @run Inspect $exe -Json | ConvertFrom-Json
    Assert-Install ($info.route -eq 'Bridge' -and $info.bits -eq 32 -and $info.x86AddressSpaceGiB -eq 4 -and
        $info.imports[1].delayed -and $info.candidates.Count -eq 1 -and $info.candidates[0] -eq 'D3D10') 'x86 LAA, D3D10.1 and delay import'
    New-FixtureImage $exe 32 'opengl32.dll' 'vulkan-1.dll'
    $info = & $manage @run Inspect $exe -Api OpenGL
    Assert-Install ($info.selection -eq 'Explicit' -and $info.selectedApi -eq 'OpenGL' -and $info.candidates.Count -eq 2) 'Explicit choice retains actual import evidence'
    Assert-Refused { & $manage @run Install $exe } 'No unique renderer'
    New-FixtureImage $exe 32 'd3d9.dll'
    $exeHash = (Get-FileHash -LiteralPath $exe).Hash
    [IO.File]::WriteAllText($ini,(@('[GENERAL]','UserValue=Mine','[RenoDX.DLSS5]','NeuralUplift=1','[OTHER]','Private=1') -join [Environment]::NewLine))
    $iniHash = (Get-FileHash -LiteralPath $ini).Hash
    $preview = & $manage @run Install $exe -WhatIf
    Assert-Install ($preview.x86AddressSpaceGiB -eq 2 -and !$preview.largeAddressAware -and ![IO.Directory]::Exists($carrier)) 'Preview or LAA changed'
    Assert-Install (($preview.files | Where-Object destination -eq 'd3d9.dll').source -ceq 'Bridge/ReShade32.dll' -and
        ($preview.files | Where-Object destination -eq 'NR-Nexus-Carrier/dxgi.dll').source -ceq 'dxgi.dll') 'Package mappings'
    [IO.File]::WriteAllText($proxy, 'Existing ReShade')
    Assert-Refused { & $manage @run Install $exe } 'Existing graphics'
    [IO.File]::Delete($proxy)
    $actual = & $manage @run Install $exe
    Assert-Install ($actual.api -eq 'D3D9' -and (Get-FileHash -LiteralPath $proxy).Hash -eq (Get-FixtureHash 'Bridge/ReShade32.dll')) 'x86 proxy'
    Assert-Install ((Get-FileHash -LiteralPath (Join-Path $carrier 'dxgi.dll')).Hash -eq (Get-FixtureHash 'dxgi.dll')) 'x64 carrier host'
    Assert-Install ([IO.File]::Exists($addon) -and ![IO.File]::Exists((Join-Path $game 'renodx-dlss5.addon64'))) 'Only frontend installed beside game'
    $seed = [IO.File]::ReadAllText($config)
    Assert-Install ($seed.Contains('NeuralUplift=1') -and $seed -notmatch 'UserValue|Private') 'Only the Nexus section migrates'
    [IO.File]::AppendAllText($config, 'UserUpdate=1')
    $before = (Get-FileHash -LiteralPath $config).Hash
    $again = & $manage @run Update $exe
    Assert-Install ($again.changed.Count -eq 0 -and (Get-FileHash -LiteralPath $config).Hash -eq $before) 'Idempotent update'
    $ledger = (Get-ChildItem -LiteralPath (Join-Path $root 'state') -Filter ledger.json -Recurse).FullName
    $owner = Split-Path -Parent $ledger
    $id = [guid]::NewGuid().ToString('N')
    $backup = Join-Path $owner "transaction-$id/backup-$id"
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($backup))
    [IO.File]::Move($proxy,$backup)
    [IO.File]::WriteAllText($proxy,'paused during update')
    $journal = Join-Path $owner 'journal.json'
    $op = @{path=$proxy;before=(Get-FileHash -LiteralPath $backup).Hash;after=(Get-FileHash -LiteralPath $proxy).Hash;backup=$backup}
    @{exe=$exe;id=$id;ops=@($op);dirs=@()} | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath $journal
    Assert-Refused { & $manage @run Update $exe } 'Interrupted transaction'
    $rhi = Join-Path $game 'rhi_install.txt'
    [IO.File]::WriteAllText($rhi,'{"files":["d3d9.dll"]}')
    Assert-Refused { & $manage @run Recover $exe } 'RHI owns a recovery target'
    [IO.File]::Delete($rhi)
    $null = & $manage @run Recover $exe -WhatIf
    Assert-Install ((Get-FileHash -LiteralPath $proxy).Hash -eq $op.after) 'Recovery preview is read-only'
    $null = & $manage @run Recover $exe
    Assert-Install ((Get-FileHash -LiteralPath $proxy).Hash -eq $op.before -and ![IO.File]::Exists($journal) -and
        ![IO.File]::Exists($backup)) 'Interrupted update recovery'
    [IO.File]::AppendAllText($proxy,'foreign')
    Assert-Refused { & $manage @run Update $exe -Api OpenGL } 'Will not overwrite'
    New-FixtureImage $proxy 32 -Dll
    $helper = Join-Path $carrier 'nexus-carrier.exe'
    [IO.File]::AppendAllText((Join-Path $package 'Bridge/nexus-carrier.exe'),'next build')
    Save-FixturePackage
    $locked = [IO.File]::Open($helper, 'Open', 'Read', 'Read')
    try { Assert-Refused { & $manage @run Update $exe -Api OpenGL } 'Replace|used by another process|占用|正在使用' }
    finally { $locked.Dispose() }
    Assert-Install ([IO.File]::Exists($proxy) -and !(Test-Path -LiteralPath (Join-Path $game 'opengl32.dll'))) 'Original proxy restored on failure'
    $actual = & $manage @run Update $exe -Api OpenGL
    Assert-Install (![IO.File]::Exists($proxy) -and [IO.File]::Exists((Join-Path $game 'opengl32.dll')) -and
        (Get-FileHash -LiteralPath $helper).Hash -eq (Get-FixtureHash 'Bridge/nexus-carrier.exe')) 'Explicit API migration and helper upgrade'
    [IO.File]::AppendAllText($addon,'changed')
    Assert-Refused { & $manage @run Update $exe } 'Will not overwrite'
    $removed = & $manage @run Uninstall $exe
    Assert-Install ('renodx-dlss5-bridge.addon32' -in $removed.preserved -and [IO.File]::Exists($addon) -and
        (Get-FileHash -LiteralPath $config).Hash -eq $before -and (Get-FileHash -LiteralPath $ini).Hash -eq $iniHash -and
        (Get-FileHash -LiteralPath $exe).Hash -eq $exeHash) 'Uninstall preserves changes and source files'
    foreach ($bits in 32,64) {
        $vkDir = Join-Path $root "vulkan$bits"
        $vk = Join-Path $vkDir 'game.exe'
        New-FixtureImage $vk $bits 'vulkan-1.dll'
        if ($bits -eq 64) {
            Assert-Install ((& $manage @run Inspect $vk).route -eq 'NativeX64') 'Recommend existing native route'
            Assert-Refused { & $manage @run Install $vk } 'standard x64'
        }
        $null = & $manage @run Install $vk -Api Vulkan
        $environment = $env:VK_ADD_IMPLICIT_LAYER_PATH
        $launch = & $manage @run LaunchVulkan $vk -WhatIf
        Assert-Install (![IO.File]::Exists((Join-Path $vkDir 'dxgi.dll')) -and !$launch.pid -and
            [IO.File]::Exists((Join-Path $launch.layerDirectory "ReShade$bits.dll")) -and
            $env:VK_ADD_IMPLICIT_LAYER_PATH -ceq $environment) "Local $bits-bit Vulkan layer"
        $null = & $manage @run Uninstall $vk
        Assert-Install (@(Get-ChildItem -LiteralPath $vkDir -Force).Count -eq 1) "Complete $bits-bit Vulkan uninstall"
    }
    $fresh = Join-Path $root 'test64/game.exe'
    New-FixtureImage $fresh 64 'd3d10_1.dll'
    $redirect = Join-Path (Split-Path -Parent $fresh) 'ReShade.ini'
    [IO.File]::WriteAllText($redirect,("[ADDON]" + [Environment]::NewLine + 'AddonPath=..\outside'))
    Assert-Refused { & $manage @run Install $fresh } 'Non-default ReShade'
    [IO.File]::Delete($redirect)
    $null = & $manage @run Install $fresh
    Assert-Install ([IO.File]::Exists((Join-Path $root 'test64/renodx-dlss5-bridge.addon64'))) 'x64 legacy path'
    $null = & $manage @run Uninstall $fresh
    foreach ($api in 'd3d11','d3d12') {
        New-FixtureImage $fresh 32 "$api.dll"
        $preview = & $manage @run Install $fresh -WhatIf
        Assert-Install ($preview.api -eq $api -and 'dxgi.dll' -in $preview.changed -and
            'renodx-dlss5-bridge.addon32' -in $preview.changed) "DXGI proxy for $api"
    }
    New-FixtureImage $fresh 64 'd3d10_1.dll'
    Test-RhiInputs
    Write-Fixture 'NR-Nexus/VERSION.txt' 'Version: 9.0.0'
    Assert-Refused { & $manage @run Install $fresh } 'mismatched package'
    Save-FixturePackage
    Assert-Refused { & $manage @run Install $fresh } 'different builds'
    Write-Fixture 'NR-Nexus/VERSION.txt' $version
    New-FixtureImage (Join-Path $package 'Bridge/ReShade32.dll') 64 -Dll
    Save-FixturePackage
    Assert-Refused { & $manage @run Install $fresh } 'Expected 32-bit'
    $document = Get-Content -Raw -LiteralPath (Join-Path $package 'Bridge/PAYLOAD.json') | ConvertFrom-Json
    $document.files[0].path = '../unexpected.dll'
    Write-Fixture 'Bridge/PAYLOAD.json' ($document | ConvertTo-Json -Depth 6)
    Assert-Refused { & $manage @run Install $fresh } 'Unexpected package'
    Assert-Install (@(Get-ChildItem -LiteralPath (Split-Path -Parent $fresh) -Force).Count -eq 1) 'Rejected packages leave game unchanged'
    . (Join-Path $PSScriptRoot 'package-install.ps1')
    Test-BridgeComponents
    [pscustomobject]@{status='Passed';evidence='STATIC+MOCK';checks=$script:checks;gameStarted=$false} |
        ConvertTo-Json | Set-Content -LiteralPath (Join-Path $output 'result.json')
    $outcome = 'Passed'
    Write-Output "$script:checks deployment checks passed. $output"
} finally {
    if ([IO.Directory]::Exists($root)) {
        foreach ($file in Get-ChildItem -LiteralPath $root -File -Force -Recurse) {
            Register-TestDisposable -Directory $output -Path $file.FullName -Kind 'synthetic-input'
        }
    }
    Complete-TestOutput $output $outcome
}
