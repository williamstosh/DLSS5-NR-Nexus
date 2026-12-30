# Dot-sourced by install.ps1 after the original package tests. Use the real
# transaction script and inert, synthetic PEs. Only their VERSIONINFO is mocked.
function Test-BridgeComponents {
    $dist = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../../distribution'))
    . (Join-Path $dist 'bridge/Inspect.ps1')
    $runner = Join-Path $output 'mock/Bridge/Manage.ps1'
    Add-TestReadOnlyInputLink $output $manage $runner -SharedFixtureRoot $dist
    Add-TestReadOnlyInputLink $output (Join-Path $dist 'vulkan/GameFiles.ps1') (Join-Path $output 'mock/Vulkan/GameFiles.ps1') -SharedFixtureRoot $dist
    $mock = Join-Path $output 'mock/Bridge/Inspect.ps1'
    Register-TestDisposable -Directory $output -Path $mock -Kind synthetic-input
    $real = (Join-Path $dist 'bridge/Inspect.ps1').Replace("'","''")
    [IO.File]::WriteAllLines($mock,@(
        ". '$real'",
        'function Get-BridgeDxvkVersion($Path) { [pscustomobject]@{ProductName="DXVK";FileDescription="Direct3D 9 Runtime"} }',
        'function Assert-BridgeHostVersion($Path,$Bits,$Receipt) { if ($Receipt.fileVersion -cne "6.9.1.1") { throw "Unexpected host fixture" } }',
        'function Assert-BridgeComponentVersion($Path,$Name,$Version) {',
        '    if ($Version -cne "2.2.0" -or (Get-Item -LiteralPath $Path).Length -ne 1024) { throw "Unexpected fixture PE" }',
        '}'
    ))
    New-FixtureImage (Join-Path $package 'Bridge/ReShade32.dll') 32 -Dll
    foreach ($name in Get-BridgeBuildNames) {
        $bits = Get-BridgeComponentBits $name
        if ($name.EndsWith('.json')) {
            Write-Fixture "Bridge/$name" (@{file_format_version='1.2.1';layer=@{
                name='VK_LAYER_NR_Nexus_WSI';type='GLOBAL';library_arch="$bits";library_path=".\nexus-vulkan-wsi$bits.dll"
            }} | ConvertTo-Json)
        } else {
            New-FixtureImage (Join-Path $package "Bridge/$name") $bits -Dll:(!$name.EndsWith('.exe'))
        }
    }
    $lock = Join-Path $PSScriptRoot '../../host/reshade-official.lock.json'
    Write-Fixture 'Bridge/reshade-official.lock.json' ([IO.File]::ReadAllText($lock))
    # Carrier is x64, but the full payload includes both GameInput proxy architectures.
    $gameInputFiles = @(foreach ($arch in 'x86','x64') {
        $bits = if ($arch -eq 'x86') { 32 } else { 64 }
        foreach ($name in 'GameInputRedist.dll','GameInputRawInputProxy.exe') {
            $relative = "NR-Nexus/gameinput/$arch/$name"
            New-FixtureImage (Join-Path $package $relative) $bits -Dll:($name.EndsWith('.dll'))
            $relative
        }
    })
    $base += $gameInputFiles
    Save-FixturePackage 2
    Test-DynamicSourceRoutes $runner
    Test-DisabledBridge $runner
    Test-SourceD3D9Install $runner
    Test-SourceD3D11Install $runner
    Test-NativeVulkanInstall $runner
    Test-BuiltInVulkanInstall $runner
    $game = Join-Path $root 'components'
    $exe = Join-Path $game 'game.exe'
    $ini = Join-Path $game 'ReShade.ini'
    New-FixtureImage $exe 32 'd3d10_1.dll'
    Assert-Refused { & $manage @run Install $exe -WhatIf } 'version or product mismatch'
    [IO.File]::WriteAllText($ini,"[PROXY]$([Environment]::NewLine)ProxyLibrary=other.dll")
    Assert-Refused { & $runner @run Install $exe -WhatIf } 'third-party ProxyLibrary'
    $original = [char]0xfeff + (@('[PROXY]',' EnableProxyLibrary =0','ProxyLibrary=','[ADDON]',
        'LoadFromDllMain=example.dll,escaped,,comma.dll','[OTHER]','Original=1') -join [string][char]10)
    [IO.File]::WriteAllText($ini,$original)
    if ($OfficialSetupPath -or $OfficialInputDirectory) {
        foreach ($inputKind in 'OfficialSetupPath','OfficialInputDirectory') {
            $value = Get-Variable -Name $inputKind -ValueOnly
            if (!$value) { continue }
            $options = @{$inputKind=$value}
            $preview = & $runner @run Install $exe -WhatIf @options
            Assert-Install ($preview.hostSource -like 'Official*' -and
                @($preview.files | Where-Object sourceRoot -like 'Official*').Count -eq 2 -and
                [IO.File]::ReadAllText($ini) -ceq $original) "Local $inputKind in read-only plan"
        }
    }
    if ($OfficialInputDirectory) {
        # A player-provided matching DLL is never a managed destination.
        $proxy = Join-Path $game 'dxgi.dll'
        Add-TestReadOnlyInputLink $output (Join-Path $OfficialInputDirectory 'ReShade32.dll') $proxy
        try {
            $borrow = & $runner @run Install $exe
            Assert-Install ($borrow.hostSource -eq 'ExistingOfficial' -and 'dxgi.dll' -notin $borrow.changed) 'Borrow matching full Add-on host'
            $null = & $runner @run Uninstall $exe
            Assert-Install ([IO.File]::Exists($proxy) -and [IO.File]::ReadAllText($ini) -ceq $original) 'Borrowed host survives uninstall'
        } finally { Remove-TestReadOnlyInputLink $output $proxy }
    }
    if ($DxvkDirectory) {
        $folder = Join-Path $root 'component-dxvk'
        $target = Join-Path $folder 'dx8.exe'
        $settings = Join-Path $folder 'ReShade.ini'
        New-FixtureImage $target 32 'd3d8.dll'
        [IO.File]::WriteAllText($settings,$original)
        foreach ($dll in 'd3d8.dll','d3d9.dll') {
            Add-TestReadOnlyInputLink $output (Join-Path $DxvkDirectory "x32/$dll") (Join-Path $folder $dll)
        }
        $null = & $runner @run Install $target -Api Vulkan -LegacyApi dx8 -Adapter DXVK
        $null = & $runner @run LaunchVulkan $target -WhatIf
        $applied = [IO.File]::ReadAllText($settings)
        Assert-Install ($applied.Contains(',nexus-wgl32.dll') -and !$applied.Contains('ProxyLibrary=nexus-wgl')) 'DXVK early load only'
        [IO.File]::WriteAllText($settings,$original)
        Assert-Refused { & $runner @run LaunchVulkan $target -WhatIf } 'early-load entry'
        [IO.File]::WriteAllText($settings,$applied)
        $null = & $runner @run Uninstall $target
        Assert-Install ([IO.File]::ReadAllText($settings) -ceq $original) 'DXVK player configuration survives uninstall'
        foreach ($dll in 'd3d8.dll','d3d9.dll') { Remove-TestReadOnlyInputLink $output (Join-Path $folder $dll) }
    }
    $dx = & $runner @run Install $exe
    foreach ($relative in $gameInputFiles) {
        $installed = Join-Path $game "NR-Nexus-Carrier/$relative"
        Assert-Install ((Get-FileHash -LiteralPath $installed).Hash -ceq (Get-FixtureHash $relative)) "Carrier mixed-architecture payload $relative"
    }
    $dxIni = [IO.File]::ReadAllText($ini)
    Assert-Install ($dx.payloadSchema -eq 2 -and $dx.proxy -eq 'dxgi.dll' -and 'nexus-dx10.dll' -in $dx.changed -and
        $dxIni.Contains('EnableProxyLibrary=1') -and $dxIni.Contains('ProxyLibrary=nexus-dx10.dll')) 'DX10 delegate'
    $gl = & $runner @run Update $exe -Api OpenGL
    $glIni = [IO.File]::ReadAllText($ini)
    Assert-Install ($gl.proxy -eq 'opengl32.dll' -and 'nexus-wgl32.dll' -in $gl.changed -and
        ![IO.File]::Exists((Join-Path $game 'nexus-dx10.dll')) -and $glIni.Contains('ProxyLibrary=nexus-wgl32.dll') -and
        $glIni.Contains('LoadFromDllMain=example.dll,escaped,,comma.dll,nexus-wgl32.dll')) 'WGL proxy and early-load list'
    Assert-Install ((& $runner @run Update $exe -WhatIf).changed.Count -eq 0) 'Idempotent update'
    $null = & $runner @run Update $exe -Api Vulkan
    $launch = & $runner @run LaunchVulkan $exe -WhatIf
    Assert-Install ($launch.wsiDirectory -and !$launch.pid -and
        [IO.File]::Exists((Join-Path $launch.wsiDirectory 'nexus-vulkan-wsi32.json')) -and
        ![IO.File]::Exists((Join-Path $game 'nexus-wgl32.dll'))) 'Private explicit WSI layer'
    $null = & $runner @run Uninstall $exe
    Assert-Install ([IO.File]::ReadAllText($ini) -ceq $original) 'Byte-preserving migration and uninstall'
    New-FixtureImage $exe 64 'opengl32.dll'
    $null = & $runner @run Install $exe
    Assert-Install ([IO.File]::ReadAllText($ini).Contains('ProxyLibrary=nexus-wgl64.dll')) '64-bit delegate'
    $extra = [Environment]::NewLine + 'Another=2'
    $current = [IO.File]::ReadAllText($ini).Replace(',nexus-wgl64.dll',',nexus-wgl64.dll,new.dll')
    [IO.File]::WriteAllText($ini,$current + $extra)
    $null = & $runner @run Uninstall $exe
    $expected = $original.Replace('comma.dll','comma.dll,new.dll') + $extra
    Assert-Install ([IO.File]::ReadAllText($ini) -ceq $expected) 'Preserve concurrent player edits and additional DLLs'
}

function Test-DynamicSourceRoutes([string]$Runner) {
    foreach ($api in 'D3D9','D3D11') {
        $folder = Join-Path $root "unresolved-$api"
        $target = Join-Path $folder 'game.exe'
        $module = if ($api -eq 'D3D9') { 'bin/shaderapidx9.dll' } else { 'bin/rendersystemdx11.dll' }
        $proxy = if ($api -eq 'D3D9') { 'd3d9.dll' } else { 'dxgi.dll' }
        New-FixtureImage $target 32 "$api.dll"
        New-FixtureImage (Join-Path $folder $module) 32 'dxgi.dll' -Dll
        $info = & $Runner @run Inspect $target -Json | ConvertFrom-Json
        Assert-Install ($info.route -eq 'SelectApi' -and !$info.proxy -and !$info.selectedApi -and
            $info.imports[0].dll -eq "$api.dll" -and $info.candidates[0] -eq $api -and
            $info.unresolvedRenderers[0] -eq $module) 'Keep the EXE import but never guess the route for a dynamic module'
        Assert-Refused { & $Runner @run Install $target -WhatIf } 'Specify.*-Api'
        $explicit = & $Runner @run Inspect $target -Api $api -WarningVariable notices -WarningAction SilentlyContinue
        $added = & $Runner @run Install $target -Api $api -Json | ConvertFrom-Json
        $updated = & $Runner @run Update $target -Json | ConvertFrom-Json
        Assert-Install ($explicit.proxy -ceq $proxy -and ($notices -join ' ').Contains($module) -and
            !$added.rendererModule -and $added.unresolvedRenderers[0] -ceq $module -and $added.proxy -ceq $proxy -and
            $updated.unresolvedRenderers[0] -ceq $module -and $updated.changed.Count -eq 0 -and
            'nexus-wgl32.dll' -notin $added.changed -and ![IO.File]::Exists((Join-Path $folder "bin/$proxy"))) 'An explicit dynamic route keeps the root proxy without Source hooks'
        $null = & $Runner @run Uninstall $target
        Assert-Install ([IO.File]::Exists((Join-Path $folder $module)) -and ![IO.File]::Exists((Join-Path $folder $proxy))) 'Leave the unverified player module untouched'
        New-FixtureImage (Join-Path $folder ([IO.Path]::GetFileName($module))) 32 -Delayed "$api.dll" -Dll
        $valid = & $Runner @run Inspect $target
        Assert-Install ($valid.rendererModule -ceq [IO.Path]::GetFileName($module) -and !$valid.unresolvedRenderers.Count) 'Only the matching import supplies a Source route'
    }
}

function Test-DisabledBridge([string]$Runner) {
    $folder = Join-Path $root 'bridge-disabled'
    $target = Join-Path $folder 'game.exe'
    $ini = Join-Path $folder 'ReShade.ini'
    $carrierIni = Join-Path $folder 'NR-Nexus-Carrier/ReShade.ini'
    New-FixtureImage $target 32 'vulkan-1.dll'
    $original = "[NR-Nexus-Bridge]`nEnabled=0`n[OTHER]`nKeep=1"
    [IO.File]::WriteAllText($ini,$original)
    $hint = & $Runner @run Inspect $target -Json | ConvertFrom-Json
    $added = & $Runner @run Install $target -WarningAction SilentlyContinue -WarningVariable notices
    $updated = & $Runner @run Update $target -Json | ConvertFrom-Json
    Assert-Refused { & $Runner @run LaunchVulkan $target -WhatIf } 'Enabled=0'
    Assert-Install ($hint.bridgeDisabled -and $added.bridgeDisabled -and $updated.bridgeDisabled -and
        ($notices -join ' ') -match 'Enabled=0' -and [IO.File]::ReadAllText($ini) -ceq $original) 'Maintain a disabled Bridge without changing the source configuration'
    [IO.File]::Delete($ini)
    Assert-Refused { & $Runner @run LaunchVulkan $target -WhatIf } 'ReShade.ini'
    [IO.File]::WriteAllText($ini,$original.Replace('Enabled=0','Enabled=1'))
    [IO.File]::Delete($carrierIni)
    Assert-Refused { & $Runner @run LaunchVulkan $target -WhatIf } 'Carrier.*ReShade.ini'
    $repaired = & $Runner @run Update $target
    Assert-Install (!$repaired.bridgeDisabled -and [IO.File]::Exists($carrierIni) -and
        !(& $Runner @run LaunchVulkan $target -WhatIf).pid) 'An enabled launch needs both INIs and Update can repair the Carrier'
    [IO.File]::WriteAllText($ini,$original)
    $null = & $Runner @run Uninstall $target
    Assert-Install ([IO.File]::ReadAllText($ini) -ceq $original) 'Uninstall preserves the disabled player configuration'
}

function Test-SourceD3D9Install([string]$Runner) {
    $folder = Join-Path $root 'source-dx9'
    $target = Join-Path $folder 'renamed.exe'
    $shader = Join-Path $folder 'bin/shaderapidx9.dll'
    $proxy = Join-Path $folder 'bin/d3d9.dll'
    $ini = Join-Path $folder 'ReShade.ini'
    $early = Join-Path $folder 'nexus-wgl32.dll'
    New-FixtureImage $target 32 'd3d9.dll'
    New-FixtureImage $shader 32 -Dll
    $ordinary = & $Runner @run Install $target -Api D3D9 -WhatIf
    Assert-Install ($ordinary.proxy -eq 'd3d9.dll' -and !$ordinary.rendererModule -and
        'nexus-wgl32.dll' -notin $ordinary.changed) 'Ordinary D3D9 needs no early component'
    New-FixtureImage $shader 32 -Delayed 'D3D9.DLL' -Dll
    foreach ($setting in 'nexus-wgl64.dll','sub/nexus-wgl32.dll','nexus-wgl32.dll,nexus-wgl32.dll',
            'player.dll, nexus-wgl32.dll','sub/nexus-wgl32') {
        [IO.File]::WriteAllText($ini,"[ADDON]`nLoadFromDllMain=$setting")
        Assert-Refused { & $Runner @run Install $target -WhatIf } 'Conflicting WGL'
    }
    foreach ($setting in 'AddonPath=..\elsewhere',"AddonPath=.`nAddonPath=mods","[PROXY]`nProxyLibrary=nexus-wgl32.dll") {
        [IO.File]::WriteAllText($ini,"[ADDON]`n$setting")
        Assert-Refused { & $Runner @run Install $target -WhatIf } 'Non-default ReShade|Ambiguous AddonPath|conflicting WGL'
    }
    $original = "[ADDON]`nAddonPath=./`nLoadFromDllMain=first.dll,escaped,,comma.dll`n[OTHER]`nKeep=1"
    [IO.File]::WriteAllText($ini,$original)
    New-FixtureImage $early 32 -Dll
    Assert-Refused { & $Runner @run Install $target } 'Existing graphics'
    [IO.File]::Delete($early)
    $preview = & $Runner @run Install $target -WhatIf
    Assert-Install ($preview.rendererModule -ceq 'bin/shaderapidx9.dll' -and $preview.proxy -ceq 'bin/d3d9.dll' -and
        ($preview.files | Where-Object destination -eq 'nexus-wgl32.dll').source -ceq 'Bridge/nexus-wgl32.dll' -and
        ![IO.File]::Exists($early) -and ![IO.File]::Exists($proxy) -and [IO.File]::ReadAllText($ini) -ceq $original) 'Source D3D9 preview'
    $added = & $Runner @run Install $target
    $installed = [IO.File]::ReadAllText($ini)
    Assert-Install ($added.fullscreenMode -eq 'Auto' -and !$added.builtInDxvk -and !$added.legacy -and
        $installed.Contains('NRFullscreenMode=2') -and $installed.Contains('BasePath=..') -and
        $installed.Contains('LoadFromDllMain=first.dll,escaped,,comma.dll,nexus-wgl32.dll') -and
        !$installed.Contains('ProxyLibrary') -and [IO.File]::Exists($proxy) -and [IO.File]::Exists($early) -and
        ![IO.File]::Exists((Join-Path $folder 'bin/nexus-wgl32.dll'))) 'Default Auto installs at the redirected base, without a proxy delegate'
    Assert-Install ((& $Runner @run Update $target -WhatIf).changed.Count -eq 0) 'Native D3D9 update is idempotent'
    $null = & $Runner @run Uninstall $target
    Assert-Install ([IO.File]::ReadAllText($ini) -ceq $original -and ![IO.File]::Exists($early) -and
        ![IO.File]::Exists($proxy) -and [IO.File]::Exists($shader)) 'Restore original INI and preserve game-owned renderer'

    $folder = Join-Path $root 'source-dx9-root'
    $target = Join-Path $folder 'render.exe'
    $shader = Join-Path $folder 'shaderapidx9.dll'
    $ini = Join-Path $folder 'ReShade.ini'
    $early = Join-Path $folder 'nexus-wgl64.dll'
    New-FixtureImage $target 64
    New-FixtureImage $shader 64 'd3d9.dll' -Dll
    $original = "[ADDON]`nLoadFromDllMain=user.dll`n[RenoDX.DLSS5]`nNRFullscreenMode=1"
    [IO.File]::WriteAllText($ini,$original)
    $added = & $Runner @run Install $target -Api D3D9 -FullscreenMode Borderless
    $installed = $original.Replace('user.dll','user.dll,nexus-wgl64.dll')
    Assert-Install ($added.proxy -ceq 'd3d9.dll' -and $added.rendererModule -ceq 'shaderapidx9.dll' -and
        [IO.File]::ReadAllText($ini) -ceq $installed -and [IO.File]::Exists($early) -and
        'nexus-wgl32.dll' -notin $added.changed) 'Explicit Borderless on native x64 D3D9'
    # Simulate a schema 2 receipt from before Source D3D9 used early loading.
    $key = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($folder.ToUpperInvariant())))
    $ledger = Join-Path $root "state/$key/ledger.json"
    $state = Get-Content -LiteralPath $ledger -Raw | ConvertFrom-Json
    $state.files = @($state.files | Where-Object relative -NE 'nexus-wgl64.dll')
    $state.PSObject.Properties.Remove('hookEdits')
    [IO.File]::WriteAllText($ledger,($state | ConvertTo-Json -Depth 8))
    [IO.File]::Delete($early)
    [IO.File]::WriteAllText($ini,$original)
    $upgrade = & $Runner @run Update $target
    Assert-Install ('nexus-wgl64.dll' -in $upgrade.changed -and [IO.File]::ReadAllText($ini) -ceq $installed -and
        (& $Runner @run Update $target -WhatIf).changed.Count -eq 0) 'Existing D3D9 receipt gains the shared component once'
    [IO.File]::WriteAllText($ini,$installed.Replace('64.dll','64.dll,later.dll'))
    [IO.File]::Delete($shader)
    $null = & $Runner @run Uninstall $target
    Assert-Install (![IO.File]::Exists($early) -and [IO.File]::ReadAllText($ini) -ceq
        $original.Replace('user.dll','user.dll,later.dll')) 'Uninstall after renderer removal retains other early entries'
}

function Test-SourceD3D11Install([string]$Runner) {
    $folder = Join-Path $root 'source-dx11'
    $target = Join-Path $folder 'client.exe'
    $shader = Join-Path $folder 'shaderapidx11.dll'
    $system = Join-Path $folder 'bin/rendersystemdx11.dll'
    $ini = Join-Path $folder 'ReShade.ini'
    New-FixtureImage $target 32
    New-FixtureImage $shader 32 'dxgi.dll' -Dll
    Assert-Install ((& $Runner @run Inspect $target).route -eq 'SelectApi') 'DXGI alone is not a D3D11 renderer'
    New-FixtureImage $shader 32 'D3D11.dll' -Dll
    New-FixtureImage (Join-Path $folder 'bin/win64/shaderapidx11.dll') 32 'd3d11.dll' -Dll
    $hint = & $Runner @run Inspect $target
    Assert-Install ($hint.proxy -ceq 'd3d11.dll' -and $hint.rendererModule -ceq 'shaderapidx11.dll' -and
        $hint.selection -eq 'RendererImportHint' -and $hint.selectedApi -eq 'D3D11') 'x86 ignores win64 and uses the imported D3D11 proxy'
    $original = "[NR-Nexus-Bridge]`nSourceWindowed=0`nSourceBorderless=0"
    [IO.File]::WriteAllText($ini,$original)
    $installed = & $Runner @run Install $target
    Assert-Install ('d3d11.dll' -in $installed.changed -and 'dxgi.dll' -notin $installed.changed -and
        [IO.File]::ReadAllText($ini) -ceq $original) 'Root D3D11 install preserves explicit legacy zero values'
    $null = & $Runner @run Uninstall $target
    New-FixtureImage $system 32 'DXGI.DLL' 'D3D11.DLL' -Dll
    Assert-Refused { & $Runner @run Inspect $target } 'Ambiguous D3D11'
    New-FixtureImage $shader 64 'd3d11.dll' -Dll
    $installed = & $Runner @run Install $target
    Assert-Install ($installed.proxy -ceq 'bin/dxgi.dll' -and [IO.File]::ReadAllText($ini) -ceq
        "[INSTALL]`nBasePath=..`n$original") 'DXGI with delayed D3D11 uses the matching bin module'
    [IO.File]::Delete($system)
    Assert-Refused { & $Runner @run Update $target } '32-bit D3D11 renderer'
    $null = & $Runner @run Uninstall $target
    Assert-Install ([IO.File]::ReadAllText($ini) -ceq $original) 'Restore only the managed base after the renderer is removed'

    $folder = Join-Path $root 'source-dual-arch'
    $target = Join-Path $folder 'renamed.exe'
    $system = Join-Path $folder 'bin/win64/rendersystemdx11.dll'
    $shader = Join-Path $folder 'bin/shaderapidx9.dll'
    $claim = Join-Path $folder 'bin/win64/rhi_install.txt'
    $ini = Join-Path $folder 'ReShade.ini'
    $proxy = Join-Path $folder 'bin/win64/dxgi.dll'
    $dx9 = Join-Path $folder 'bin/d3d9.dll'
    $other = Join-Path $folder 'bin/win64/d3d11.dll'
    New-FixtureImage $target 64
    New-FixtureImage (Join-Path $folder 'bin/shaderapidx11.dll') 32 'd3d11.dll' -Dll
    New-FixtureImage $system 64 'd3d11.dll' 'dxgi.dll' -Dll
    New-FixtureImage $shader 32 'd3d9.dll' -Dll
    $hint = & $Runner @run Inspect $target
    Assert-Install ($hint.proxy -ceq 'bin/win64/dxgi.dll' -and $hint.route -eq 'NativeX64' -and
        $hint.rendererModule -ceq 'bin/win64/rendersystemdx11.dll') 'Delayed DXGI in win64 and independent x86 renderers'
    New-FixtureImage $shader 64 'd3d9.dll' -Dll
    Assert-Install ((& $Runner @run Inspect $target).route -eq 'SelectApi') 'Multiple Direct3D APIs require a selection'
    [IO.File]::WriteAllText($claim,'{"files":["DXGI.dll"]}')
    Assert-Refused { & $Runner @run Install $target -Api D3D11 } 'RHI owns a bridge destination'
    [IO.File]::Delete($claim)
    New-FixtureImage $other 64 -Dll
    Assert-Refused { & $Runner @run Install $target -Api D3D11 } 'Existing graphics host'
    [IO.File]::Delete($other)
    $original = "[RenoDX.DLSS5]`nNRFullscreenMode=1`n[NR-Nexus-Bridge]`nSourceWindowed=0`n[INSTALL]`nKeep=1"
    [IO.File]::WriteAllText($ini,"$original`nBasePath=..")
    Assert-Refused { & $Runner @run Install $target -Api D3D11 } 'Non-default ReShade paths'
    [IO.File]::WriteAllText($ini,$original)
    $installed = & $Runner @run Install $target -Api D3D11
    $redirect = $original.Replace('Keep=1',"BasePath=../..`nKeep=1")
    Assert-Install ($installed.proxy -ceq 'bin/win64/dxgi.dll' -and ![IO.File]::Exists($other) -and
        [IO.File]::ReadAllText($ini) -ceq $redirect -and (& $Runner @run Update $target -WhatIf).changed.Count -eq 0) 'Managed two-level base preserves new and old fullscreen keys'
    $locked = [IO.File]::Open($proxy,'Open','Read','Read')
    try { Assert-Refused { & $Runner @run Update $target -Api D3D9 } 'Delete|used by another process|占用|正在使用' }
    finally { $locked.Dispose() }
    Assert-Install ([IO.File]::Exists($proxy) -and ![IO.File]::Exists($dx9) -and
        [IO.File]::ReadAllText($ini) -ceq $redirect) 'Rollback retains the original DLL and two-level redirect'
    $changed = & $Runner @run Update $target -Api D3D9
    Assert-Install ($changed.proxy -ceq 'bin/d3d9.dll' -and ![IO.File]::Exists($proxy) -and
        [IO.File]::ReadAllText($ini).Contains("BasePath=..`nKeep=1")) 'Switch to one-level D3D9 without losing unrelated settings'
    $null = & $Runner @run Update $target -Api D3D11
    Assert-Install ([IO.File]::ReadAllText($ini) -ceq $redirect -and [IO.File]::Exists($proxy)) 'Switch back to win64 DXGI'
    [IO.File]::Delete($system)
    [IO.File]::Delete((Join-Path $folder 'bin/shaderapidx11.dll'))
    Assert-Refused { & $Runner @run Update $target } 'installed renderer is missing'
    $null = & $Runner @run Uninstall $target
    Assert-Install ([IO.File]::ReadAllText($ini) -ceq $original -and ![IO.File]::Exists($proxy)) 'Uninstall with missing DX11 module'

    New-FixtureImage $system 64 -Delayed 'd3d11.dll' -Dll
    $existing = "$original`nBasePath=..\.."
    [IO.File]::WriteAllText($ini,$existing)
    $installed = & $Runner @run Install $target -Api D3D11
    Assert-Install ($installed.proxy -ceq 'bin/win64/d3d11.dll' -and 'ReShade.ini' -notin $installed.changed) 'Existing equivalent base is player-owned'
    Assert-Refused { & $Runner @run Update $target -Api D3D9 } 'Non-default ReShade paths'
    $null = & $Runner @run Uninstall $target
    Assert-Install ([IO.File]::ReadAllText($ini) -ceq $existing -and ![IO.File]::Exists($other)) 'Uninstall preserves player-owned base'
    [IO.File]::WriteAllText($ini,$original)
    [IO.File]::Move($shader,(Join-Path $folder 'bin/win64/shaderapidx9.dll'))
    Assert-Install ((& $Runner @run Install $target -Api D3D9 -WhatIf).proxy -ceq 'bin/win64/d3d9.dll') 'Win64 D3D9 route'
    New-FixtureImage (Join-Path $folder 'bin/win64/shaderapivk.dll') 64 'dxvk_d3d9.dll' -Dll
    New-FixtureImage (Join-Path $folder 'bin/win64/dxvk_d3d9.dll') 64 'vulkan-1.dll' -Dll
    New-FixtureImage (Join-Path $folder 'bin/shaderapivk.dll') 32 'vulkan-1.dll' -Dll
    $installed = & $Runner @run Install $target -Api Vulkan
    $launch = & $Runner @run LaunchVulkan $target -GameArguments '-vulkan' -WhatIf
    Assert-Install ($installed.builtInDxvk -and $launch.rendererModule -ceq 'bin/win64/shaderapivk.dll' -and
        $launch.vulkanArgumentPresent -and !$launch.pid) 'Win64 DXVK selects the verified Vulkan chain'
    $relative = & $Runner @run LaunchVulkan $target -WhatIf -GameArguments '-shaderapi=.\bin\WIN64\ShaderApiVk'
    $absolute = Join-Path $folder 'bin/win64/shaderapivk.dll'
    $qualified = & $Runner @run LaunchVulkan $target -WhatIf -GameArguments '-shaderapi',$absolute
    Assert-Install ($relative.vulkanArgumentPresent -and $qualified.vulkanArgumentPresent) 'Resolve the selected module relative to the game working directory'
    Assert-Refused { & $Runner @run LaunchVulkan $target -WhatIf -GameArguments '-shaderapi','bin/shaderapivk.dll' } 'Conflicting renderer'
    Assert-Refused { & $Runner @run LaunchVulkan $target -WhatIf -GameArguments '-vulkan','-shaderapi=bin/win64/../shaderapivk' } 'Conflicting renderer'
    New-FixtureImage (Join-Path $folder 'bin/dxvk_d3d9.dll') 64 'vulkan-1.dll' -Dll
    Assert-Refused { & $Runner @run LaunchVulkan $target -WhatIf } 'could shadow'
    $null = & $Runner @run Uninstall $target

    $null = & $Runner @run Install $target -Api D3D11
    [IO.File]::WriteAllText($claim,'{"files":["d3d11.dll"]}')
    New-FixtureImage $target 32
    $removed = & $Runner @run Uninstall $target
    Assert-Install ('bin/win64/d3d11.dll' -in $removed.preserved -and [IO.File]::Exists($other) -and
        [IO.File]::ReadAllText($ini) -ceq $original) 'A new x86 EXE does not hide RHI claims against the former x64 proxy'
}

function Test-NativeVulkanInstall([string]$Runner) {
    $folder = Join-Path $root 'source-native-vk'
    $target = Join-Path $folder 'client.exe'
    $shader = Join-Path $folder 'bin/shaderapivk.dll'
    $dxvk = Join-Path $folder 'bin/dxvk_d3d9.dll'
    $other = Join-Path $folder 'shaderapivk.dll'
    $otherRuntime = Join-Path $folder 'dxvk_d3d9.dll'
    $early = Join-Path $folder 'nexus-wgl32.dll'
    $ini = Join-Path $folder 'ReShade.ini'
    New-FixtureImage $target 32
    $plain = & $Runner @run Inspect $target -Api Vulkan
    Assert-Install (!$plain.rendererModule -and !$plain.builtInDxvk) 'Ordinary Vulkan needs no Source modules'
    New-FixtureImage $dxvk 32 'vulkan-1.dll' -Dll
    Assert-Refused { & $Runner @run Inspect $target -Api Vulkan } 'Missing Vulkan renderer'
    [IO.File]::Delete($dxvk)
    New-FixtureImage $shader 32 -Delayed 'vulkan-1.dll' -Dll
    Assert-Refused { & $Runner @run Install $target -Api Vulkan -WhatIf } 'direct import'
    New-FixtureImage $shader 32 'VULKAN-1.DLL' -Dll
    New-FixtureImage $other 64 'dxvk_d3d9.dll' -Dll
    New-FixtureImage $otherRuntime 64 'vulkan-1.dll' -Dll
    $hint = & $Runner @run Inspect $target
    Assert-Install ($hint.selection -eq 'RendererImportHint' -and $hint.selectedApi -eq 'Vulkan' -and
        !$hint.builtInDxvk -and $hint.rendererModule -ceq 'bin/shaderapivk.dll') 'Native x86 Vulkan beside a separate x64 DXVK renderer'
    $original = '[ADDON]' + [Environment]::NewLine + 'LoadFromDllMain=player.dll'
    [IO.File]::WriteAllText($ini,$original)
    $added = & $Runner @run Install $target
    $launch = & $Runner @run LaunchVulkan $target -WhatIf -GameArguments '-vulkan'
    Assert-Install (!$added.builtInDxvk -and !$added.proxy -and !$launch.builtInDxvk -and
        $launch.rendererModule -ceq 'bin/shaderapivk.dll' -and $launch.vulkanArgumentPresent -and
        $launch.wsiDirectory -and !$launch.pid -and ![IO.File]::Exists($early) -and
        ![IO.File]::ReadAllText($ini).Contains('nexus-wgl')) 'Native Vulkan uses private layers without a DXVK early hook'
    Assert-Refused { & $Runner @run LaunchVulkan $target -WhatIf -GameArguments '-dx9' } 'Conflicting renderer'
    Assert-Refused { & $Runner @run LaunchVulkan $target -WhatIf -GameArguments "-shaderapi=$other" } 'Conflicting renderer'
    New-FixtureImage $other 32 'vulkan-1.dll' -Dll
    Assert-Refused { & $Runner @run LaunchVulkan $target -WhatIf } 'Ambiguous Vulkan'
    [IO.File]::Delete($other)
    [IO.File]::Delete($otherRuntime)
    New-FixtureImage $shader 32 'dxvk_d3d9.dll' -Dll
    New-FixtureImage $dxvk 32 'vulkan-1.dll' -Dll
    Assert-Refused { & $Runner @run LaunchVulkan $target -WhatIf } 'Update this Vulkan'
    $upgrade = & $Runner @run Update $target
    Assert-Install ($upgrade.builtInDxvk -and [IO.File]::Exists($early)) 'Verified Vulkan to DXVK migration'
    New-FixtureImage $shader 32 'vulkan-1.dll' -Dll
    Assert-Refused { & $Runner @run LaunchVulkan $target -WhatIf } 'Update this Vulkan'
    $native = & $Runner @run Update $target
    Assert-Install (!$native.builtInDxvk -and ![IO.File]::Exists($early) -and [IO.File]::Exists($dxvk) -and
        !$native.proxy -and (& $Runner @run Update $target -WhatIf).changed.Count -eq 0) 'Native Vulkan ignores the unused game runtime'
    [IO.File]::Delete($dxvk)
    [IO.File]::Delete($shader)
    Assert-Refused { & $Runner @run LaunchVulkan $target -WhatIf } 'Update this Vulkan'
    Assert-Refused { & $Runner @run Update $target } 'installed Vulkan renderer is missing'
    $null = & $Runner @run Uninstall $target
    Assert-Install ([IO.File]::ReadAllText($ini) -ceq $original -and ![IO.File]::Exists($early)) 'Uninstall survives game renderer removal'
}

function Test-BuiltInVulkanInstall([string]$Runner) {
    $folder = Join-Path $root 'source-vk'
    $target = Join-Path $folder 'renamed-launcher.exe'
    $shader = Join-Path $folder 'bin/shaderapivk.dll'
    $dxvk = Join-Path $folder 'bin/dxvk_d3d9.dll'
    $ini = Join-Path $folder 'ReShade.ini'
    $early = Join-Path $folder 'nexus-wgl32.dll'
    $proxy = Join-Path $folder 'bin/d3d9.dll'
    New-FixtureImage $target 32
    New-FixtureImage (Join-Path $folder 'bin/shaderapidx9.dll') 32 'd3d9.dll' -Dll
    New-FixtureImage $shader 32 'DXVK_D3D9.DLL' -Dll
    Assert-Refused { & $Runner @run Inspect $target -Api Vulkan } 'Missing Vulkan'
    New-FixtureImage $dxvk 64 'vulkan-1.dll' -Dll
    Assert-Refused { & $Runner @run Inspect $target -Api Vulkan } '32-bit Vulkan'
    New-FixtureImage $dxvk 32 '' 'vulkan-1.dll' -Dll
    Assert-Refused { & $Runner @run Inspect $target -Api Vulkan } 'direct import'
    New-FixtureImage $dxvk 32 'vulkan-1.dll' -Dll
    New-FixtureImage $shader 32 '' 'DXVK_D3D9.DLL' -Dll
    Assert-Refused { & $Runner @run Inspect $target -Api Vulkan } 'direct import'
    New-FixtureImage $shader 32 'DXVK_D3D9.DLL' -Dll
    Assert-Refused { & $manage @run Inspect $target -Api Vulkan } 'DXVK product'
    $shadow = Join-Path $folder 'dxvk_d3d9.dll'
    New-FixtureImage $shadow 32 'vulkan-1.dll' -Dll
    Assert-Refused { & $Runner @run Inspect $target -Api Vulkan } 'Ambiguous Vulkan'
    [IO.File]::Delete($shadow)
    $info = & $Runner @run Inspect $target -Api Vulkan
    Assert-Install ($info.builtInDxvk -and $info.rendererModule -eq 'bin/shaderapivk.dll' -and
        (& $Runner @run Inspect $target).proxy -eq 'bin/d3d9.dll') 'Renamed EXE follows both verified renderers'
    $original = @('[ADDON]','LoadFromDllMain=one.dll,escaped,,comma.dll','[RenoDX.DLSS5]','NRFullscreenMode=0') -join [Environment]::NewLine
    [IO.File]::WriteAllText($ini,$original.Replace('one.dll','nexus-wgl64.dll'))
    Assert-Refused { & $Runner @run Install $target -Api Vulkan -WhatIf } 'Conflicting WGL'
    [IO.File]::WriteAllText($ini,$original)
    $sourceHashes = @((Get-FileHash -LiteralPath $shader,$dxvk).Hash)
    $added = & $Runner @run Install $target -Api Vulkan
    $installed = [IO.File]::ReadAllText($ini)
    Assert-Install ($added.builtInDxvk -and !$added.legacy -and !$added.proxy -and [IO.File]::Exists($early) -and
        $installed -ceq $original.Replace('comma.dll','comma.dll,nexus-wgl32.dll') -and
        ![IO.File]::Exists($proxy)) 'Follow preserves the mode and only adds early load'
    $launch = & $Runner @run LaunchVulkan $target -WhatIf -GameArguments '-game','custom'
    $explicit = & $Runner @run LaunchVulkan $target -WhatIf -GameArguments '-VULKAN','-novid'
    $explicitShader = & $Runner @run LaunchVulkan $target -WhatIf -GameArguments '-shaderapi','bin/shaderapivk.dll'
    $inlineShader = & $Runner @run LaunchVulkan $target -WhatIf -GameArguments '-shaderapi=ShaderApiVk'
    $notASwitch = & $Runner @run LaunchVulkan $target -WhatIf -GameArguments '+name','Team " -vulkan " pick'
    Assert-Install ($explicitShader.vulkanArgumentPresent -and $inlineShader.vulkanArgumentPresent -and
        !$notASwitch.vulkanArgumentPresent) 'Only complete Vulkan renderer arguments select a route'
    Assert-Refused { & $Runner @run LaunchVulkan $target -WhatIf -GameArguments '-dx11' } 'Conflicting renderer'
    Assert-Refused { & $Runner @run LaunchVulkan $target -WhatIf -GameArguments '-vulkan','-shaderapi=shaderapidx9' } 'Conflicting renderer'
    Assert-Refused { & $Runner @run LaunchVulkan $target -WhatIf -GameArguments '-shaderapi' } 'Conflicting renderer'
    Assert-Refused { & $Runner @run LaunchVulkan $target -WhatIf -GameArguments '-shaderapi','../other/shaderapivk.dll' } 'Conflicting renderer'
    Assert-Install ($launch.builtInDxvk -and !$launch.vulkanArgumentPresent -and $launch.rendererHint -and
        $launch.wsiDirectory -and $explicit.vulkanArgumentPresent -and !$explicit.rendererHint -and !$launch.pid) 'No implicit launch switch'
    Assert-Refused { & $Runner @run LaunchVulkan $target -WhatIf -GameArguments '-dx9' } 'Conflicting renderer'
    [IO.File]::WriteAllText($ini,$installed.Replace('one.dll','nexus-wgl64.dll'))
    Assert-Refused { & $Runner @run LaunchVulkan $target -WhatIf } 'early-load entry'
    foreach ($bad in $installed.Replace('one.dll','sub/nexus-wgl32'),$installed.Replace(',nexus-wgl32.dll',', nexus-wgl32.dll')) {
        [IO.File]::WriteAllText($ini,$bad)
        Assert-Refused { & $Runner @run LaunchVulkan $target -WhatIf } 'early-load entry'
    }
    [IO.File]::WriteAllText($ini,$installed)
    $key = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($folder.ToUpperInvariant())))
    $owner = Join-Path $root "state/$key"
    $ledger = Join-Path $owner 'ledger.json'
    # Recreate the earlier schema 2 layout without the optional early component.
    $state = Get-Content -LiteralPath $ledger -Raw | ConvertFrom-Json
    $state.PSObject.Properties.Remove('builtInDxvk')
    $state.PSObject.Properties.Remove('builtInRenderer')
    $state.files = @($state.files | Where-Object relative -NE 'nexus-wgl32.dll')
    $state.hookEdits = @()
    [IO.File]::WriteAllText($ledger,($state | ConvertTo-Json -Depth 8))
    [IO.File]::Delete($early)
    [IO.File]::WriteAllText($ini,$original)
    Assert-Refused { & $Runner @run LaunchVulkan $target -WhatIf } 'Update this Vulkan'
    $updated = & $Runner @run Update $target
    Assert-Install ($updated.builtInDxvk -and [IO.File]::ReadAllText($ini) -ceq $installed -and
        (& $Runner @run Update $target -WhatIf).changed.Count -eq 0) 'Old Vulkan installation gains early load once'
    # Native Source D3D9 reuses the early component. Lock a Vulkan-only
    # destination so this still exercises rollback of a failed migration.
    $locked = [IO.File]::Open((Join-Path $folder 'NR-Nexus-Carrier/Vulkan/ReShade32.dll'),'Open','Read','Read')
    try { Assert-Refused { & $Runner @run Update $target -Api D3D9 } 'Delete|used by another process|占用|正在使用' }
    finally { $locked.Dispose() }
    Assert-Install (![IO.File]::Exists($proxy) -and [IO.File]::ReadAllText($ini) -ceq $installed -and
        ![IO.File]::Exists((Join-Path $owner 'journal.json')) -and (& $Runner @run LaunchVulkan $target -WhatIf).builtInDxvk) 'Failed switch rolls back'
    $dx = & $Runner @run Update $target -Api D3D9
    Assert-Install (!$dx.builtInDxvk -and [IO.File]::Exists($proxy) -and [IO.File]::Exists($early) -and
        'nexus-wgl32.dll' -notin $dx.changed -and [IO.File]::ReadAllText($ini).Contains($installed) -and
        ![IO.File]::Exists((Join-Path $folder 'NR-Nexus-Carrier/Vulkan/ReShade32.dll'))) 'D3D9 retains only the shared early hook'
    $null = & $Runner @run Update $target -Api Vulkan
    Assert-Install ([IO.File]::ReadAllText($ini) -ceq $installed -and
        ((Get-FileHash -LiteralPath $shader,$dxvk).Hash -join '/') -ceq ($sourceHashes -join '/')) 'Leave the game DLLs unchanged'
    New-FixtureImage $dxvk 64 'vulkan-1.dll' -Dll
    Assert-Refused { & $Runner @run LaunchVulkan $target -WhatIf } '32-bit Vulkan'
    $null = & $Runner @run Uninstall $target
    Assert-Install ([IO.File]::ReadAllText($ini) -ceq $original -and ![IO.File]::Exists($early) -and
        [IO.File]::Exists($shader) -and [IO.File]::Exists($dxvk)) 'Uninstall is independent of the current game renderer'

    $folder = Join-Path $root 'root-vk'
    $target = Join-Path $folder 'other.exe'
    New-FixtureImage $target 64 'vulkan-1.dll'
    New-FixtureImage (Join-Path $folder 'shaderapivk.dll') 64 'dxvk_d3d9.dll' -Dll
    New-FixtureImage (Join-Path $folder 'dxvk_d3d9.dll') 64 'VULKAN-1.DLL' -Dll
    $preview = & $Runner @run Install $target -Api Vulkan -WhatIf
    Assert-Install ($preview.builtInDxvk -and $preview.rendererModule -eq 'shaderapivk.dll' -and
        'nexus-wgl64.dll' -in $preview.changed -and 'nexus-wgl32.dll' -notin $preview.changed) 'Matching x64 renderer beside the EXE'
    New-FixtureImage (Join-Path $folder 'bin/shaderapivk.dll') 32 'vulkan-1.dll' -Dll
    $mixed = & $Runner @run Install $target -Api Vulkan -WhatIf
    Assert-Install ($mixed.builtInDxvk -and $mixed.rendererModule -ceq 'shaderapivk.dll' -and
        'nexus-wgl64.dll' -in $mixed.changed) 'An x86 native renderer cannot displace the x64 DXVK route'
    New-FixtureImage (Join-Path $folder 'bin/shaderapivk.dll') 64 'dxvk_d3d9.dll' -Dll
    New-FixtureImage (Join-Path $folder 'bin/dxvk_d3d9.dll') 64 'vulkan-1.dll' -Dll
    Assert-Refused { & $Runner @run Inspect $target -Api Vulkan } 'Ambiguous Vulkan'
}
