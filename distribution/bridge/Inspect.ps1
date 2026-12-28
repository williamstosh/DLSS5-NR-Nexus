#Requires -Version 7.1
# Static discovery for the selected executable and known renderer. A PE import is a hint,
# not proof that the process will use this renderer at runtime.
function Get-BridgeImage {
    param([string]$Path, [switch]$Dll, [switch]$InspectImports, [switch]$IncludeDxvkD3D9, [switch]$IncludeDxgi)
    $reader = [IO.BinaryReader]::new([IO.File]::OpenRead($Path))
    try {
        $stream = $reader.BaseStream
        if ($reader.ReadUInt16() -ne 0x5a4d) { throw "Missing Windows executable header in $Path" }
        $stream.Position = 0
        $headers = [Reflection.PortableExecutable.PEHeaders]::new($stream)
        $pe = $headers.PEHeader
        $coff = $headers.CoffHeader
        if (!$pe -or $headers.IsDll -ne [bool]$Dll -or !($coff.Characteristics -band 2) -or
            !$headers.SectionHeaders.Length -or $headers.SectionHeaders.Length -gt 96) {
            throw "Invalid executable type in $Path"
        }
        $bits = if ($coff.Machine -eq 'I386' -and $pe.Magic -eq 'PE32') { 32 }
            elseif ($coff.Machine -eq 'Amd64' -and $pe.Magic -eq 'PE32Plus') { 64 }
            else { throw "Expected Intel x86 or AMD64 Windows image in $Path" }
        if ($bits -eq 32 -and $headers.CorHeader -and ($headers.CorHeader.Flags -band 3) -eq 1) {
            throw "The process architecture of this managed launcher is ambiguous. Select the native game EXE."
        }
        $graphics = @{
            'd3d9.dll'='D3D9'; 'd3d10.dll'='D3D10'; 'd3d10_1.dll'='D3D10'; 'd3d11.dll'='D3D11'
            'd3d12.dll'='D3D12'; 'opengl32.dll'='OpenGL'; 'vulkan-1.dll'='Vulkan'
            'ddraw.dll'='ddraw'; 'd3dim.dll'='ddraw'; 'd3dimm.dll'='ddraw'; 'd3dim700.dll'='ddraw'
            'd3d8.dll'='dx8'; 'glide.dll'='glide'; 'glide2x.dll'='glide'; 'glide3x.dll'='glide'
        }
        # These dependencies identify a renderer route, not an EXE's graphics API.
        if ($IncludeDxvkD3D9) { $graphics['dxvk_d3d9.dll'] = 'DXVK' }
        if ($IncludeDxgi) { $graphics['dxgi.dll'] = 'DXGI' }
        $imports = @()
        if ($InspectImports) {
            foreach ($delayed in $false, $true) {
                $table = if ($delayed) { $pe.DelayImportTableDirectory } else { $pe.ImportTableDirectory }
                if (!$table.RelativeVirtualAddress -and !$table.Size) { continue }
                $stride = if ($delayed) { 32 } else { 20 }
                [int]$offset = 0
                if ($table.Size -lt $stride -or !$headers.TryGetDirectoryOffset($table, [ref]$offset) -or
                    $offset -lt 0 -or [long]$offset + $table.Size -gt $stream.Length) {
                    throw "Malformed import directory in $Path"
                }
                $end = [long]$offset + $table.Size
                $terminated = $false
                for ($pos = $offset; $pos + $stride -le $end; $pos += $stride) {
                    $stream.Position = $pos
                    $descriptor = $reader.ReadBytes($stride)
                    [long]$name = [BitConverter]::ToUInt32($descriptor, $(if ($delayed) { 4 } else { 12 }))
                    if (!$name) {
                        if ($descriptor.Where({ $_ -ne 0 }, 'First').Count) { throw "Invalid import record in $Path" }
                        $terminated = $true
                        break
                    }
                    if ($delayed -and !($descriptor[0] -band 1)) { $name -= $pe.ImageBase }
                    [int]$start = 0
                    if ($name -le 0 -or $name -gt [int]::MaxValue -or
                        !$headers.TryGetDirectoryOffset([Reflection.PortableExecutable.DirectoryEntry]::new($name, 1), [ref]$start) -or
                        $start -lt 0 -or $start -ge $stream.Length) {
                        throw "Invalid import name location in $Path"
                    }
                    $stream.Position = $start
                    $bytes = $reader.ReadBytes(260)
                    $size = [Array]::IndexOf($bytes, [byte]0)
                    if ($size -le 0) { continue }
                    $library = [Text.Encoding]::ASCII.GetString($bytes, 0, $size)
                    if ($graphics.ContainsKey($library)) {
                        $imports += [pscustomobject]@{dll=$library; api=$graphics[$library]; delayed=$delayed}
                    }
                }
                if (!$terminated) { throw "Unterminated import directory in $Path" }
            }
        }
        $laa = [bool]($coff.Characteristics -band 0x20)
        return [pscustomobject]@{
            bits=$bits; largeAddressAware=$laa
            x86AddressSpaceGiB=if ($bits -eq 32) { if ($laa) { 4 } else { 2 } } else { $null }
            imports=$imports
            candidates=@($imports | ForEach-Object api | Sort-Object -Unique)
        }
    } finally { $reader.Dispose() }
}

function Get-BridgeDxvkVersion([string]$Path) {
    return [Diagnostics.FileVersionInfo]::GetVersionInfo($Path)
}

function Get-BridgeSourceRenderer([string]$Directory, [int]$Bits, [ValidateSet('D3D9','D3D11','Vulkan')][string]$Api,
        [switch]$Optional, [hashtable]$Unresolved) {
    $names = switch ($Api) {
        'D3D9' { 'shaderapidx9.dll' }
        'D3D11' { 'shaderapidx11.dll'; 'rendersystemdx11.dll' }
        'Vulkan' { 'shaderapivk.dll' }
    }
    $prefixes = @('', 'bin/')
    if ($Bits -eq 64) { $prefixes += 'bin/win64/' }
    $result = $null
    $dynamic = @()
    $otherBits = $orphan = $false
    foreach ($prefix in $prefixes) {
        foreach ($name in $names) {
            $relative = "$prefix$name"
            $path = Join-Path $Directory $relative
            if (!(Test-Path -LiteralPath $path)) { continue }
            $path = Get-NexusFullPath $path
            $hash = Get-NexusHash $path
            $module = Get-BridgeImage $path -Dll -InspectImports -IncludeDxvkD3D9:($Api -eq 'Vulkan') -IncludeDxgi:($Api -eq 'D3D11')
            if ($module.bits -ne $Bits) { $otherBits = $true; continue }
            # A DXGI import alone cannot establish a D3D11 route. Both D3D
            # renderer probes accept ordinary and delayed imports.
            if ($Api -ne 'Vulkan' -and $Api -notin $module.candidates) {
                $dynamic += $relative
                continue
            }
            if ($result) { throw "Ambiguous $Api renderer modules. $($result.renderer) and $relative." }
            $proxy = switch ($Api) {
                'D3D9' { 'd3d9.dll' }
                'D3D11' { if ('DXGI' -in $module.candidates) { 'dxgi.dll' } else { 'd3d11.dll' } }
            }
            $result = [pscustomobject]@{
                hashes=@{$relative=$hash};renderer=$relative;nested=[bool]$prefix;prefix=$prefix;builtInDxvk=$false
                proxy=if ($proxy) { "$prefix$proxy" }
            }
            $selected = $module
        }
        if ($Api -eq 'Vulkan' -and (!$result -or $result.prefix -ne $prefix)) {
            $runtime = Join-Path $Directory "$($prefix)dxvk_d3d9.dll"
            if (Test-Path -LiteralPath $runtime) {
                $sidecar = Get-BridgeImage (Get-NexusFullPath $runtime) -Dll
                if ($sidecar.bits -eq $Bits) { $orphan = $true } else { $otherBits = $true }
            }
        }
    }
    if (!$result) {
        if ($orphan) { throw 'Missing Vulkan renderer for dxvk_d3d9.dll.' }
        # A same-architecture module can load its API dynamically. Only an
        # explicit API choice can use the ordinary root proxy in this case.
        if ($dynamic.Count) {
            if ($null -ne $Unresolved) { $Unresolved[$Api] = $dynamic }
        } elseif ($otherBits -and !$Optional) { throw "Expected a $Bits-bit $Api renderer." }
        return
    }
    if ($Api -ne 'Vulkan') { return $result }

    $direct = @($selected.imports | Where-Object { !$_.delayed } | ForEach-Object dll)
    if ('dxvk_d3d9.dll' -notin $direct) {
        if ('vulkan-1.dll' -in $direct) { return $result }
        throw "Expected a direct import of vulkan-1.dll or dxvk_d3d9.dll in $($result.renderer)."
    }
    if ($orphan) { throw 'Ambiguous Vulkan route. Another dxvk_d3d9.dll could shadow the renderer dependency.' }
    $dependency = Get-NexusFullPath (Join-Path $Directory "$($result.prefix)dxvk_d3d9.dll")
    $hash = Get-NexusHash $dependency
    if (!$hash) { throw 'Missing Vulkan renderer dependency. dxvk_d3d9.dll' }
    $dxvk = Get-BridgeImage $dependency -Dll -InspectImports
    if ($dxvk.bits -ne $Bits) { throw "Expected a $Bits-bit Vulkan renderer dependency." }
    if (!@($dxvk.imports | Where-Object { !$_.delayed -and $_.dll -ieq 'vulkan-1.dll' }).Count) {
        throw 'Expected a direct import of vulkan-1.dll in dxvk_d3d9.dll.'
    }
    $version = Get-BridgeDxvkVersion $dependency
    if ($version.ProductName -cne 'DXVK' -or $version.FileDescription -cne 'Direct3D 9 Runtime') {
        throw 'Unexpected DXVK product or description in dxvk_d3d9.dll.'
    }
    # These game-owned files are read-only observations, never destinations.
    $result.hashes[$result.renderer.Replace('shaderapivk.dll','dxvk_d3d9.dll')] = $hash
    $result.builtInDxvk = $true
    return $result
}

function Get-BridgeProxy([string]$Renderer, $Source) {
    if ($Source -and $Source.proxy) { return $Source.proxy }
    switch ($Renderer) {
        'D3D9' { return 'd3d9.dll' }
        'OpenGL' { return 'opengl32.dll' }
        { $_ -in 'D3D10','D3D11','D3D12' } { return 'dxgi.dll' }
    }
}

# Only recognize already-installed release binaries. No wrapper belongs to the
# Bridge payload, including when the source DLL name is also a ReShade proxy.
function Get-BridgeLegacyHashes([string]$Adapter, [int]$Bits) {
    switch ($Adapter) {
        'd3d8to9' {
            # crosire/d3d8to9 v1.17.0, d3d8.dll
            if ($Bits -eq 32) {
                return @{ 'd3d8.dll'='900B33CD1CCA7B0EEFBC5915C3A7C5561946D5E087A5825263A8990E4F3CD706' }
            }
        }
        'DXVK' {
            # doitsujin/dxvk v3.2.1, dxvk-3.2.1.tar.gz, x32 and x64
            if ($Bits -eq 32) {
                return @{
                    'd3d8.dll'='0856419C442C9BA5C180AD32F82F45E6D4F90891C8E117CF39CCD07BB8B30CC5'
                    'd3d9.dll'='A55B3977BE2D0772ACDECAB9C8DD77737CA796482CC9153EBD98E4A915BCFA99'
                }
            }
            if ($Bits -eq 64) {
                return @{
                    'd3d8.dll'='9D9E7B65BDFC2C68F41188C5AF9CDFF6955BDD21AC414AA02C1F8E069B17F27C'
                    'd3d9.dll'='4DFA75535232D7197E20D03A04E4929883D0C8090338CD3D6A9D611D9BEDB3DB'
                }
            }
        }
        'dgVoodoo' {
            # dege-diosg/dgVoodoo2 v2.87.8, MS and 3Dfx release DLLs (not Napalm).
            if ($Bits -eq 32) {
                return @{
                    'ddraw.dll'='3CA5E2EA7CBCB9565D9D6A4BB4030C83C06170052A9B4F3552274C5360024AB7'
                    'd3dimm.dll'='930E9061F3A476B9A7B33ED80DF44AE8A9A9A712D05A3E3E2F07A4B22E9C8B74'
                    'd3d8.dll'='B146E52AB045CE870174CA888A14C3E40B43CF3C7F3C4321737066B63DB5FF93'
                    'd3d9.dll'='3E536F76B998388D5BDFC977B7FB7182BD8B8FA788BAF52931986E18EA8402A8'
                    'glide.dll'='F8ECBDA3C174D8D569544F3E58E8FF9A12F3F48E77FE21514F9175CAB6261058'
                    'glide2x.dll'='D34AD00B7290CF6FEC8EE81A0FEDD0EE761A223B922D0DBF973DD8F472DDE9A6'
                    'glide3x.dll'='0062101F92B954ACACAD976EFA7D302FCC908CD879EBAE6AACFFF83FD26B2970'
                }
            }
            if ($Bits -eq 64) {
                return @{
                    'd3d9.dll'='6AD141222A4C372E2A7E9ADD677253BBD5A1DA276C1674AF2056F9AD70B5CABC'
                    'glide.dll'='0A2E80C57925E85445B5DA2B120529D80CE34A406546CF2287302B5308928C9E'
                    'glide2x.dll'='C1482DEB644C0B46833D668304DD41ECB26BE86849562BEA8DA12E2DD29912F1'
                    'glide3x.dll'='D7A3E1092AEB8C377DCA88041D5338ED02D72B3916F9A3DA342757DCABB54500'
                }
            }
        }
    }
    throw "No supported $Bits-bit build of $Adapter."
}

function Assert-BridgeDgConfig([string]$Path, [string]$Renderer) {
    $settings = @{}
    $section = ''
    foreach ($line in [IO.File]::ReadAllLines($Path)) {
        if ($line -match '^\s*(;|$)') { continue }
        if ($line -match '^\s*\[([^\]]+)\]\s*$') { $section = $Matches[1]; continue }
        if ($line -match '^\s*\[') { throw 'Ambiguous dgVoodoo.conf section.' }
        if ($line -notmatch '^\s*(OutputAPI|DisableAndPassThru)\s*=\s*(.*?)\s*$') { continue }
        $key = "$section.$($Matches[1])"
        if ($settings.ContainsKey($key)) { throw "Duplicate dgVoodoo.conf key $key." }
        $settings[$key] = $Matches[2]
    }
    $outputs = if ($Renderer -eq 'D3D11') { 'd3d11_fl10_0','d3d11_fl10_1','d3d11_fl11_0' }
        else { 'd3d12_fl11_0','d3d12_fl12_0' }
    if ($settings['General.OutputAPI'] -notin $outputs -or $settings['DirectX.DisableAndPassThru'] -ne 'false') {
        throw "Set local dgVoodoo.conf [General] OutputAPI explicitly for $Renderer and [DirectX] DisableAndPassThru=false."
    }
}

function Get-BridgeLegacyAdapter([string]$Directory, [int]$Bits, [string]$LegacyApi, [string]$Adapter, [string]$Renderer, [string[]]$RequiredMembers=@()) {
    $eight = $LegacyApi -in 'dx8','dx8.1'
    $names = switch ($Adapter) {
        'd3d8to9' {
            if (!$eight -or $Renderer -ne 'D3D9') { throw 'd3d8to9 requires DX8/8.1 to D3D9.' }
            'd3d8.dll'
        }
        'DXVK' {
            if ((!$eight -and $LegacyApi -ne 'dx9') -or $Renderer -ne 'Vulkan') {
                throw 'DXVK requires DX8/8.1 or DX9 to Vulkan.'
            }
            if ($eight) { 'd3d8.dll' }
            'd3d9.dll'
        }
        'dgVoodoo' {
            if ($Renderer -notin 'D3D11','D3D12') { throw 'dgVoodoo requires D3D11 or D3D12 output.' }
            switch ($LegacyApi) {
                'ddraw' {
                    'ddraw.dll'
                    if ([IO.File]::Exists((Join-Path $Directory 'd3dimm.dll'))) { 'd3dimm.dll' }
                }
                { $_ -in 'dx2','dx3','dx5','dx6','dx7' } { 'ddraw.dll','d3dimm.dll' }
                { $_ -in 'dx8','dx8.1' } { 'd3d8.dll' }
                'dx9' { 'd3d9.dll' }
                'glide' { 'glide.dll' }
                'glide2' { 'glide2x.dll' }
                'glide3' { 'glide3x.dll' }
                default { throw 'Unknown dgVoodoo source.' }
            }
            'dgVoodoo.conf'
        }
        default { throw 'Unknown graphics adapter.' }
    }
    if ($RequiredMembers.Count) {
        $allowed = if ($LegacyApi -in 'glide','glide2','glide3' -and $Adapter -eq 'dgVoodoo') {
            @('glide.dll','glide2x.dll','glide3x.dll')
        } elseif ($LegacyApi -eq 'ddraw' -and $Adapter -eq 'dgVoodoo') { @('ddraw.dll','d3dimm.dll') }
        else { @($names | Where-Object { $_ -like '*.dll' }) }
        foreach ($member in $RequiredMembers) {
            if ($member -notin $allowed) { throw "Unexpected graphics adapter member $member." }
        }
        $required = @($names | Where-Object { $_ -like '*.dll' })
        foreach ($member in $required) {
            if ($member -notin $RequiredMembers) { throw "Missing required graphics adapter member $member." }
        }
        $names = @($RequiredMembers | Sort-Object -Unique)
        if ($Adapter -eq 'dgVoodoo') { $names += 'dgVoodoo.conf' }
    }
    $expected = Get-BridgeLegacyHashes $Adapter $Bits
    $hashes = @{}
    foreach ($name in $names) {
        $path = Get-NexusFullPath (Join-Path $Directory $name)
        if ($name -like '*.dll' -and !$expected.ContainsKey($name)) { throw "No supported $Bits-bit $Adapter $name." }
        if (![IO.File]::Exists($path)) { throw "Missing local $Adapter input $name." }
        $hashes[$name] = Get-NexusHash $path
        if ($name -eq 'dgVoodoo.conf') { Assert-BridgeDgConfig $path $Renderer; continue }
        if ((Get-BridgeImage $path -Dll).bits -ne $Bits) { throw "Expected $Bits-bit $Adapter $name." }
        if ($hashes[$name] -ine $expected[$name]) { throw "Unrecognized $Adapter release or changed DLL. $name" }
    }
    return [pscustomobject]@{api=$LegacyApi;adapter=$Adapter;renderer=$Renderer;bits=$Bits;hashes=$hashes}
}


# Shared route and immutable release facts, synced against RHI f74e9233.
# Keep DLL member fingerprints in Get-BridgeLegacyHashes.
function Get-BridgeConverterAsset([string]$Adapter) {
    switch ($Adapter) {
        'dgVoodoo' {
            [pscustomobject]@{
                name='dgVoodoo2_87_8.zip'; version='2.87.8'; format='zip'
                url='https://github.com/dege-diosg/dgVoodoo2/releases/download/v2.87.8/dgVoodoo2_87_8.zip'
                sha256='8F711A0CADD8D9B74A5092C2CC2805A07C5ACE9940D5ACD5E2EAF8007C979B9F'; bytes=9492099
            }
        }
        'DXVK' {
            [pscustomobject]@{
                name='dxvk-3.2.1.tar.gz'; version='3.2.1'; format='tar.gz'
                url='https://github.com/doitsujin/dxvk/releases/download/v3.2.1/dxvk-3.2.1.tar.gz'
                sha256='18798917339C189A6B310F7F72A52FB85BBFFC3B2C947B7934B5D271E522405C'; bytes=18671440
            }
        }
        'd3d8to9' {
            [pscustomobject]@{
                name='d3d8.dll'; version='1.17.0'; format='dll'
                url='https://github.com/crosire/d3d8to9/releases/download/v1.17.0/d3d8.dll'
                sha256='900B33CD1CCA7B0EEFBC5915C3A7C5561946D5E087A5825263A8990E4F3CD706'; bytes=124928
            }
        }
        default { throw "Unknown graphics adapter $Adapter." }
    }
}

function Get-BridgeConverterRoutes {
    # Order is the default recommendation order. Existing verified inputs win.
    @(
        @{id='dgvoodoo-dx11'; original=@('ddraw','dx8'); renderer='D3D11'; adapter='dgVoodoo'; bits=@(32)}
        @{id='dgvoodoo-glide-dx11'; original=@('glide'); renderer='D3D11'; adapter='dgVoodoo'; bits=@(32,64)}
        @{id='d3d8to9'; original=@('dx8'); renderer='D3D9'; adapter='d3d8to9'; bits=@(32)}
        @{id='dxvk-dx8'; original=@('dx8'); renderer='Vulkan'; adapter='DXVK'; bits=@(32,64)}
        @{id='dgvoodoo-dx12'; original=@('ddraw','dx8'); renderer='D3D12'; adapter='dgVoodoo'; bits=@(32)}
        @{id='dgvoodoo-glide-dx12'; original=@('glide'); renderer='D3D12'; adapter='dgVoodoo'; bits=@(32,64)}
        @{id='dgvoodoo-dx9-dx11'; original=@('D3D9'); renderer='D3D11'; adapter='dgVoodoo'; bits=@(32,64)}
        @{id='dgvoodoo-dx9-dx12'; original=@('D3D9'); renderer='D3D12'; adapter='dgVoodoo'; bits=@(32,64)}
    ) | ForEach-Object { [pscustomobject]$_ }
}

function Get-BridgeRouteMembers([string]$LegacyApi, [string]$Adapter, [int]$Bits, [string]$Renderer,
                                [string[]]$GlideDlls=@()) {
    $eight = $LegacyApi -in 'dx8','dx8.1'
    $names = switch ($Adapter) {
        'd3d8to9' {
            if (!$eight -or $Renderer -ne 'D3D9') { throw 'd3d8to9 requires DX8/8.1 to D3D9.' }
            'd3d8.dll'
        }
        'DXVK' {
            if ((!$eight -and $LegacyApi -ne 'dx9') -or $Renderer -ne 'Vulkan') {
                throw 'DXVK requires DX8/8.1 or DX9 to Vulkan.'
            }
            if ($eight) { 'd3d8.dll' }
            'd3d9.dll'
        }
        'dgVoodoo' {
            if ($Renderer -notin 'D3D11','D3D12') { throw 'dgVoodoo requires D3D11 or D3D12 output.' }
            switch ($LegacyApi) {
                { $_ -in 'ddraw','dx2','dx3','dx5','dx6','dx7' } { 'ddraw.dll'; 'd3dimm.dll' }
                { $_ -in 'dx8','dx8.1' } { 'd3d8.dll' }
                'dx9' { 'd3d9.dll' }
                { $_ -in 'glide','glide2','glide3' } {
                    if ($GlideDlls.Count) {
                        foreach ($name in ($GlideDlls | Sort-Object -Unique)) {
                            if ($name -notin 'glide.dll','glide2x.dll','glide3x.dll') {
                                throw "Invalid Glide ABI: $name"
                            }
                            $name.ToLowerInvariant()
                        }
                    } else {
                        switch ($LegacyApi) {
                            'glide' {'glide.dll'}
                            'glide2' {'glide2x.dll'}
                            'glide3' {'glide3x.dll'}
                        }
                    }
                }
                default { throw 'Unknown dgVoodoo source.' }
            }
        }
        default { throw 'Unknown graphics adapter.' }
    }
    $expected = Get-BridgeLegacyHashes $Adapter $Bits
    foreach ($name in $names) {
        if (!$expected.ContainsKey($name)) { throw "No supported $Bits-bit $Adapter $name." }
        $name
    }
}

function Get-BridgeConverterMembers([string]$Adapter, [int]$Bits, [string[]]$Names) {
    $expected = Get-BridgeLegacyHashes $Adapter $Bits
    foreach ($name in $Names) {
        if (!$expected.ContainsKey($name)) { throw "No supported $Bits-bit $Adapter $name." }
        $entry = switch ($Adapter) {
            'dgVoodoo' {
                $arch = if ($Bits -eq 32) { 'x86' } else { 'x64' }
                $prefix = if ($name -like 'glide*.dll') { '3Dfx' } else { 'MS' }
                $leaf = switch ($name) {
                    'ddraw.dll' {'DDraw.dll'}
                    'd3dimm.dll' {'D3DImm.dll'}
                    'd3d8.dll' {'D3D8.dll'}
                    'd3d9.dll' {'D3D9.dll'}
                    'glide.dll' {'Glide.dll'}
                    'glide2x.dll' {'Glide2x.dll'}
                    'glide3x.dll' {'Glide3x.dll'}
                }
                "$prefix/$arch/$leaf"
            }
            'DXVK' {
                $arch = if ($Bits -eq 32) { 'x32' } else { 'x64' }
                "dxvk-3.2.1/$arch/$name"
            }
            'd3d8to9' { $name }
        }
        [pscustomobject]@{name=$name; entry=$entry; sha256=$expected[$name]}
    }
}

function Get-BridgeDgConfigText([string]$Renderer, [string]$FullscreenMode='Follow') {
    $api = switch ($Renderer) {
        'D3D11' { 'd3d11_fl11_0' }
        'D3D12' { 'd3d12_fl11_0' }
        default { throw "Unexpected dgVoodoo output: $Renderer" }
    }
    if ($FullscreenMode -notin 'Follow','Borderless','Auto') { throw "Unexpected fullscreen mode: $FullscreenMode" }
    $lines = @('[General]',"OutputAPI = $api")
    if ($FullscreenMode -eq 'Borderless') {
        $lines += @('FullScreenMode = false','ScalingMode = stretched_ar','','[GeneralExt]',
            'WindowedAttributes = borderless,fullscreensize','FullscreenAttributes = fake')
    }
    $lines += @('','[Glide]','3DfxWatermark = false','','[DirectX]','DisableAndPassThru = false','dgVoodooWatermark = false')
    if ($FullscreenMode -eq 'Borderless') { $lines += 'AppControlledScreenMode = false' }
    return ($lines + '') -join [Environment]::NewLine
}

function Get-BridgeAutomaticPlan($Directory, $Image, [string]$Api='Auto', [string]$LegacyApi='',
                                 [string]$Adapter='', [hashtable]$Unresolved=@{}, [string]$GraphicsRoute='') {
    # The caller has already augmented Image.candidates with verified Source modules.
    $bits = $Image.bits
    $candidates = @($Image.candidates)
    $result = [pscustomobject]@{
        action='needs-choice'; renderer=$null; legacy=$null; route=$null; original=$null; candidates=$candidates
        routes=@(); startup=$null; source='PE imports or verified renderer module (static hint)'
        message=$null; asset=$null; members=@(); configName=$null; bits=$bits
    }
    if ($bits -notin 32,64) {
        $result.action='unsupported'; $result.message="No supported $bits-bit Bridge."
        return $result
    }
    # Manual overrides retain their existing semantics: the three-part route
    # borrows a verified installed adapter, while -Api selects a renderer.
    if ($LegacyApi -or $Adapter) {
        if (!$LegacyApi -or !$Adapter -or $Api -eq 'Auto') {
            $result.message='Specify -LegacyApi, -Adapter and the output -Api together.'
            return $result
        }
        try {
            $result.legacy = Get-BridgeLegacyAdapter $Directory $bits $LegacyApi $Adapter $Api
        } catch {
            $result.action='conflict'; $result.message=$_.Exception.Message
            return $result
        }
        $result.original = $LegacyApi
        $result.source='Explicit installed graphics adapter'
        $result.action='reuse'; $result.renderer=$Api
        $result.startup=if ($Api -eq 'Vulkan') {'LaunchVulkan'} else {'Normal'}
        $result.asset=Get-BridgeConverterAsset $Adapter
        return $result
    }
    if ($Api -ne 'Auto' -and !$GraphicsRoute) {
        $result.original=$Api; $result.renderer=$Api; $result.action='direct'; $result.route='native'
        $result.source='Explicit API selection'; $result.startup=if ($Api -eq 'Vulkan') {'LaunchVulkan'} else {'Normal'}
        return $result
    }
    if ($candidates.Count -ne 1 -or $Unresolved.ContainsKey($candidates[0])) {
        $result.message='No unique renderer. Specify the game renderer with -Api, select the actual game executable, or use the explicit adapter route for an existing conversion.'
        return $result
    }
    $original = $candidates[0]
    $result.original=$original
    $native = $original -in 'D3D9','D3D10','D3D11','D3D12','Vulkan','OpenGL'
    $routes = @(Get-BridgeConverterRoutes | Where-Object { $original -in $_.original -and $bits -in $_.bits })
    $result.routes=@($routes | ForEach-Object id)
    if ($GraphicsRoute -and $GraphicsRoute -notin $result.routes) {
        $result.action='unsupported'; $result.message="The requested route '$GraphicsRoute' is not supported for $bits-bit $original."
        return $result
    }

    $legacyName = switch ($original) {
        'D3D9' { 'dx9' }
        'glide' {
            $glideNames = @($Image.imports | Where-Object { $_.api -eq 'glide' } | ForEach-Object { $_.dll.ToLowerInvariant() } | Sort-Object -Unique)
            if ($glideNames.Count) {
                switch ($glideNames[0]) { 'glide.dll' {'glide'}; 'glide2x.dll' {'glide2'}; 'glide3x.dll' {'glide3'} }
            }
        }
        default { $original }
    }
    if ($original -eq 'glide' -and !$legacyName) {
        $result.message='Glide ABI is not known. Select the executable with a Glide import or the explicit adapter route.'
        return $result
    }
    if ($native -and !$routes.Count -and !$GraphicsRoute) {
        $result.renderer=$original; $result.route='native'; $result.action='direct'
        $result.startup=if ($bits -eq 64 -and $original -in 'D3D11','D3D12','Vulkan') {'Standard'}
            elseif ($original -eq 'Vulkan') {'LaunchVulkan'} else {'Normal'}
        return $result
    }
    if (!$routes.Count) {
        $result.action='unsupported'; $result.message="No supported converter for $bits-bit $original."
        return $result
    }

    # Existing route candidates must have complete, verified members. A d3d9.dll
    # can be a ReShade host for d3d8to9 and is not by itself proof of a DXVK pair.
    # A DX9 game with an unrecognized local d3d9.dll still uses the existing
    # native-host validation; we never infer a legacy adapter from its name.
    $observed = @{}
    $present = @{}
    $probeNames = @($routes | ForEach-Object {
        $glides = if ($original -eq 'glide') { $glideNames } else { @() }
        Get-BridgeRouteMembers $legacyName $_.adapter $bits $_.renderer $glides
        if ($_.adapter -eq 'dgVoodoo') { 'dgVoodoo.conf' }
    } | Sort-Object -Unique)
    foreach ($name in $probeNames) {
        $path = Get-NexusFullPath (Join-Path $Directory $name)
        if (Test-Path -LiteralPath $path) { $present[$name]=$true; $observed[$name]=Get-NexusHash $path }
    }
    $matches = @()
    $problems = @()
    $recognizedAdapters = @{}
    # Preserve the historical verified DX9 -> DXVK input, but do not offer
    # an unsupported new installation route for the single DX9 DLL.
    if ($original -eq 'D3D9' -and $observed.ContainsKey('d3d9.dll') -and
        $observed['d3d9.dll'] -ieq (Get-BridgeLegacyHashes DXVK $bits)['d3d9.dll']) {
        try {
            $recognizedAdapters['DXVK']=$true
            $verified = Get-BridgeLegacyAdapter $Directory $bits dx9 DXVK Vulkan
            $matches += [pscustomobject]@{
                route=[pscustomobject]@{id='dxvk-dx9-existing';adapter='DXVK';renderer='Vulkan'}
                legacy=$verified
            }
        } catch { $problems += $_.Exception.Message }
    }
    foreach ($r in $routes) {
        $glides = if ($original -eq 'glide') { $glideNames } else { @() }
        $names = @(Get-BridgeRouteMembers $legacyName $r.adapter $bits $r.renderer $glides)
        $expected = Get-BridgeLegacyHashes $r.adapter $bits
        # Distinguish alternatives by actual converter hashes, not merely names.
        $recognized = @($names | Where-Object { $observed.ContainsKey($_) -and $observed[$_] -ieq $expected[$_] })
        if (!$recognized.Count) { continue }
        $recognizedAdapters[$r.adapter]=$true
        try {
            $verified = Get-BridgeLegacyAdapter $Directory $bits $legacyName $r.adapter $r.renderer $names
            $matches += [pscustomobject]@{route=$r; legacy=$verified}
        } catch {
            $problems += $_.Exception.Message
        }
    }
    if ($matches.Count -gt 0 -and $recognizedAdapters.Count -gt 1) {
        $result.action='conflict'; $result.message='Multiple graphics adapters are present, including incomplete alternative routes. Remove incompatible converter files before proceeding.'
        return $result
    }
    if ($matches.Count -gt 1) {
        $result.action='conflict'; $result.message='Multiple existing graphics routes match. Remove the conflicting converter before proceeding.'
        return $result
    }
    if ($matches.Count) {
        $chosen=$matches[0].route
        if ($GraphicsRoute -and $chosen.id -ne $GraphicsRoute) {
            $result.action='conflict'; $result.message="Existing verified route '$($chosen.id)' differs from '$GraphicsRoute'. Remove the existing converter before changing routes."
            return $result
        }
        # Also protect a partially installed alternative that would collide
        # with the verified route's ReShade proxy or convert from the wrong ABI.
        if ($original -eq 'dx8' -and $chosen.adapter -eq 'd3d8to9' -and
            $present.ContainsKey('d3d9.dll') -and
            $observed['d3d9.dll'] -in (Get-BridgeLegacyHashes DXVK $bits)['d3d9.dll'],(Get-BridgeLegacyHashes dgVoodoo $bits)['d3d9.dll']) {
            $result.action='conflict'; $result.message='Existing d3d8to9 and an incompatible D3D9 graphics converter both present.'
            return $result
        }
        if ($chosen.adapter -ne 'dgVoodoo' -and $present.ContainsKey('dgVoodoo.conf')) {
            $result.action='conflict'; $result.message='Conflicting dgVoodoo configuration present beside another converter.'
            return $result
        }
        $result.action='reuse'; $result.legacy=$matches[0].legacy
        $result.route=$chosen.id; $result.renderer=$chosen.renderer; $result.asset=Get-BridgeConverterAsset $chosen.adapter
        $result.configName=if ($chosen.adapter -eq 'dgVoodoo') {'dgVoodoo.conf'}
        $result.startup=if ($chosen.renderer -eq 'Vulkan') {'LaunchVulkan'} else {'Normal'}
        return $result
    }

    if ($native -and !$GraphicsRoute) {
        if (!$problems.Count) {
            $result.action='direct'; $result.route='native'; $result.renderer=$original; $result.startup='Normal'
            return $result
        }
    }
    if ($present.Count) {
        $result.action='conflict'
        $detail = if ($problems.Count) { $problems -join '; ' } else { 'Existing converter-adjacent files: ' + (@($present.Keys | Sort-Object) -join ', ') }
        $result.message="Cannot verify a complete supported converter. $detail. Remove or repair existing files before installing a different route."
        return $result
    }
    $chosen = if ($GraphicsRoute) { $routes | Where-Object id -eq $GraphicsRoute } else { $routes[0] }
    $glides = if ($original -eq 'glide') { $glideNames } else { @() }
    $names = @(Get-BridgeRouteMembers $legacyName $chosen.adapter $bits $chosen.renderer $glides)
    $result.members=@(Get-BridgeConverterMembers $chosen.adapter $bits $names)
    $hashes=@{}
    foreach ($member in $result.members) { $hashes[$member.name]=$member.sha256 }
    $result.legacy=[pscustomobject]@{api=$legacyName; adapter=$chosen.adapter; renderer=$chosen.renderer; bits=$bits; hashes=$hashes}
    $result.action='install'; $result.route=$chosen.id; $result.renderer=$chosen.renderer
    $result.asset=Get-BridgeConverterAsset $chosen.adapter
    $result.configName=if ($chosen.adapter -eq 'dgVoodoo') {'dgVoodoo.conf'}
    $result.startup=if ($chosen.renderer -eq 'Vulkan') {'LaunchVulkan'} else {'Normal'}
    return $result
}

function Assert-BridgeRelativePath([string]$Relative) {
    if ($Relative -cnotmatch '^[A-Za-z0-9_. /-]+$' -or
        @($Relative.Split('/') | Where-Object {
            $_ -in '', '.', '..' -or $_.EndsWith('.') -or $_.EndsWith(' ') -or
            $_ -match '^(CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])(\.|$)'
        }).Count) {
        throw "Unexpected package or ownership path $Relative"
    }
}

function Read-BridgeRhiOwnership([string]$Directory, [switch]$IncludeBin, [switch]$IncludeWin64) {
    $path = Get-NexusFullPath (Join-Path $Directory 'rhi_install.txt')
    $hash = Get-NexusHash $path
    $claims = @{}
    $method = ''
    if ($hash) {
        try {
            $record = Get-Content -Raw -LiteralPath $path | ConvertFrom-Json -AsHashtable
            if ($record -isnot [Collections.IDictionary]) { throw 'Expected a JSON object.' }
            $method = [string]$record['nrMethod']
            $names = @()
            if ($record['installedAs']) { $names += $record['installedAs'] }
            foreach ($key in 'files','folders') {
                if ($null -eq $record[$key]) { continue }
                if ($record[$key] -isnot [array]) { throw "Invalid $key list." }
                $names += $record[$key]
            }
            foreach ($key in 'sharedFiles','components') {
                if ($null -eq $record[$key]) { continue }
                if ($record[$key] -isnot [Collections.IDictionary]) { throw "Invalid $key table." }
                foreach ($id in $record[$key].psbase.Keys) {
                    if ($key -eq 'sharedFiles') { $names += $id; continue }
                    $files = $record[$key][$id]['files']
                    if ($files -isnot [array]) { throw "Invalid ownership list for $id." }
                    if (!$method -and $id -eq 'NrNexus' -and $files.Count) { $method = $id }
                    $names += $files
                }
            }
            foreach ($name in $names) {
                if ($name -isnot [string] -or !$name.Trim() -or [IO.Path]::IsPathRooted($name)) { throw 'Invalid path.' }
                # RHI paths are comparison keys only. Never use them as mutation targets.
                $relative = [IO.Path]::GetRelativePath($Directory, [IO.Path]::GetFullPath($name, $Directory)).Replace('\','/').TrimEnd('/')
                if ($relative -in '.', '..' -or $relative.StartsWith('../')) { throw 'Path outside the installation.' }
                $claims[$relative] = $true
            }
        } catch { throw "Cannot verify RHI ownership in rhi_install.txt. $($_.Exception.Message)" }
    } elseif ([IO.Directory]::Exists($path)) { throw 'Expected a file at rhi_install.txt.' }
    $records = @([pscustomobject]@{path=$path;hash=$hash})
    $folders = @()
    if ($IncludeBin -or $IncludeWin64) { $folders += 'bin' }
    if ($IncludeWin64) { $folders += 'bin/win64' }
    foreach ($folder in $folders) {
        $child = Read-BridgeRhiOwnership (Join-Path $Directory $folder)
        $records += $child.records
        foreach ($relative in $child.claims.Keys) { $claims["$folder/$relative"] = $true }
        if (!$method) { $method = $child.method }
    }
    return [pscustomobject]@{records=$records;claims=$claims;method=$method}
}

function Get-BridgeRhiMarker([string]$Directory, [bool]$Converted) {
    # The RHI bridge can have a valid receipt even if its shared manifest is lost.
    $markers = @('.rhi-nexus-bridge-pending.json','NR-Nexus-Carrier/rhi-bridge-install.json','NR-Nexus-Carrier/NR-Nexus/rhi-nr-nexus.txt')
    if ($Converted) {
        $markers += 'rhi_install.txt','.rhi-legacy-graphics.json','.rhi-legacy-graphics.pending','RDXC_VULKAN_FOOTPRINT'
    }
    foreach ($name in $markers) {
        if (Test-Path -LiteralPath (Join-Path $Directory $name)) { return $name }
    }
}

function Read-BridgeGraphicsLinks([string]$Directory, $Ownership, [string]$ActionName='Inspect') {
    $path = Get-NexusFullPath (Join-Path $Directory '.rhi-graphics-dependencies.json')
    $hash = Get-NexusHash $path
    $links = @()
    if ($hash) {
        $links = @(Get-Content -Raw -LiteralPath $path | ConvertFrom-Json)
        foreach ($link in $links) {
            if (!$link.Plugin -or $link.Executable -ne [IO.Path]::GetFileName($link.Executable) -or
                $link.Bits -notin 32,64 -or $link.Route -notin 'dgvoodoo-dx11','dgvoodoo-glide-dx11','d3d8to9','dxvk-dx8',
                    'dgvoodoo-dx12','dgvoodoo-glide-dx12','dgvoodoo-dx9-dx11','dgvoodoo-dx9-dx12' -or
                $link.Pending -isnot [bool]) { throw 'Invalid RHI graphics dependency link.' }
            if ($link.Pending) {
                if ($ActionName -ne 'Inspect') { throw 'RHI owns a pending graphics dependency operation. Finish recovery in RHI.' }
                $Ownership.method = 'RHI pending graphics dependency operation'
            }
            if ($link.Plugin -eq 'NrNexus') { $Ownership.method = 'NrNexus' }
            if ($link.PSObject.Properties['Files'] -and $link.Files) {
                foreach ($file in $link.Files.PSObject.Properties) {
                    $relative = $file.Name.Replace('\','/')
                    Assert-BridgeRelativePath $relative
                    if ($file.Value -notmatch '^[0-9a-f]{64}$') { throw 'Invalid RHI graphics dependency hash.' }
                    $Ownership.claims[$relative] = $true
                }
            }
        }
    } elseif ([IO.Directory]::Exists($path)) { throw 'Expected an RHI graphics dependency file.' }
    $Ownership.records += [pscustomobject]@{path=$path;hash=$hash}
    foreach ($name in '.rhi-legacy-graphics.json','.rhi-legacy-graphics.pending','RDXC_VULKAN_FOOTPRINT') {
        $receipt = Get-NexusFullPath (Join-Path $Directory $name)
        if ([IO.Directory]::Exists($receipt)) {
            if ($ActionName -ne 'Inspect') { throw "RHI owns a graphics installation. $name" }
            $Ownership.method = $name
        }
        $receiptHash = Get-NexusHash $receipt
        if ($receiptHash -and $name -eq '.rhi-legacy-graphics.pending') {
            if ($ActionName -ne 'Inspect') { throw 'RHI owns a pending graphics installation.' }
            $Ownership.method = $name
        }
        $Ownership.records += [pscustomobject]@{path=$receipt;hash=$receiptHash}
    }
    return ,$links
}

function Test-BridgeRhiClaim($Ownership, [string]$Relative) {
    while ($Relative) {
        if ($Ownership.claims.ContainsKey($Relative)) { return $true }
        $separator = $Relative.LastIndexOf('/')
        if ($separator -lt 0) { break }
        $Relative = $Relative.Substring(0, $separator)
    }
    return $false
}

# RHI schema 1 uses destination paths in its staging receipt and archive paths
# in its public index. The kit supplies licenses independently of both routes.
function Read-BridgeRhiInputs([string]$Root, [string]$Stage, [string]$Cache, $Manifest, $Entries, $KitFiles) {
    if ($Stage) {
        $index = Get-Content -Raw -LiteralPath (Get-NexusFullPath (Join-Path $Stage 'rhi-payload.json')) | ConvertFrom-Json
        $version = [IO.File]::ReadAllText((Get-NexusFullPath (Join-Path $Stage 'version.txt'))).Trim()
        if ($index.version -cne $Manifest.version -or $version -cne $index.version) {
            throw 'The RHI staging receipt, version and bridge build must match.'
        }
    } else {
        $prefix = "RHI-Nexus-v$($Manifest.version)"
        $index = Get-Content -Raw -LiteralPath (Get-NexusFullPath (Join-Path $Root "$prefix-manifest.json")) | ConvertFrom-Json
        if ($index.schema -ne 1 -or $index.version -cne $Manifest.version -or $index.core.name -cne "$prefix-core.zip" -or
            $index.core.bytes -le 0 -or $index.full.bytes -le 0 -or
            $index.core.sha256 -notmatch '^[A-Fa-f0-9]{64}$' -or $index.core.sha256 -ine $Manifest.coreSha256 -or
            $index.full.sha256 -notmatch '^[A-Fa-f0-9]{64}$' -or $index.full.sha256 -ine $Manifest.fullSha256) {
            throw 'The RHI manifest and bridge package must identify the same Full and Core archives.'
        }
    }
    $expected = @{}
    foreach ($entry in $Entries) { $expected[$entry.path] = $entry.sha256 }
    $inputs = @{}
    $seen = @{}
    foreach ($row in $index.files) {
        Assert-BridgeRelativePath $row.path
        $destination = if (!$Stage -and $row.path -clike 'licenses/*') { "NR-Nexus/$($row.path)" } else { $row.path }
        if ((!$Stage -and $row.destination -cne $destination) -or $seen.ContainsKey($destination) -or
            $row.bytes -le 0 -or $row.sha256 -notmatch '^[a-f0-9]{64}$') {
            throw "Invalid RHI payload row $destination"
        }
        $seen[$destination] = $true
        if (!$expected.ContainsKey($destination)) {
            if ($destination -cnotlike 'NR-Nexus/licenses/*' -or (!$Stage -and $row.path -cnotlike 'licenses/*')) {
                throw "Unexpected file in RHI payload. $destination"
            }
            $notice = $KitFiles[$destination.Substring('NR-Nexus/'.Length)]
            if (!$notice -or $notice.hash -ine $row.sha256 -or (Get-Item -LiteralPath $notice.source).Length -ne $row.bytes) {
                throw "Mismatched RHI notice. $destination"
            }
            if ($Stage -and (Get-NexusHash (Get-NexusFullPath (Join-Path $Stage $destination))) -ine $row.sha256) {
                throw "Missing or mismatched RHI staging notice. $destination"
            }
            continue
        }
        if ($expected[$destination] -ine $row.sha256) { throw "Wrong RHI build or dependency. $destination" }
        $origin = 'Package'
        $path = $row.path
        if ($Stage) { $origin = 'RhiStage' }
        elseif ($row.PSObject.Properties['source'] -and $null -ne $row.source) {
            Assert-BridgeRelativePath $row.entry
            if ($row.path -cnotlike 'NR-Nexus/*' -or !$index.sources.PSObject.Properties[$row.source] -or
                !$index.sources.($row.source).version) { throw "Invalid RHI runtime reference. $destination" }
            $origin = 'RhiRuntimeCache'
            $path = $row.sha256.ToUpperInvariant()
        }
        $directory = switch ($origin) { 'RhiStage' { $Stage } 'RhiRuntimeCache' { $Cache } default { $Root } }
        $inputs[$destination] = [pscustomobject]@{
            source=Get-NexusFullPath (Join-Path $directory $path)
            origin=$origin;bytes=$row.bytes
        }
    }
    if ($inputs.Count -ne $expected.Count) { throw 'The RHI payload is missing one or more required components.' }
    return $inputs
}

function Get-BridgeBuildNames {
    'renodx-dlss5-bridge.addon32','renodx-dlss5-bridge.addon64','nexus-carrier.exe'
    foreach ($bits in 32,64) {
        $arch = if ($bits -eq 32) { 'x86' } else { 'x64' }
        "nexus-wgl$bits.dll"
        "DX10/$arch/nexus-dx10.dll"
        "VulkanWSI/$arch/nexus-vulkan-wsi$bits.dll"
        "VulkanWSI/$arch/nexus-vulkan-wsi$bits.json"
    }
}

function Get-BridgeComponentBits([string]$Name) {
    if ($Name -cmatch '(^|/)x86/|\.addon32$|(^|/)(ReShade|nexus-wgl)32\.dll$') { return 32 }
    return 64
}

function Assert-BridgeComponentVersion([string]$Path, [string]$Name, [string]$Version) {
    $info = [Diagnostics.FileVersionInfo]::GetVersionInfo($Path)
    if ($info.IsDebug -or $info.FileVersion -cne $Version -or $info.ProductVersion -cne $Version -or
        $info.ProductName -cne 'NR Nexus' -or $info.OriginalFilename -cne [IO.Path]::GetFileName($Name)) {
        throw "Bridge component version or product mismatch: $Name"
    }
}

function Assert-BridgeHostVersion([string]$Path, [int]$Bits, $Receipt) {
    $info = [Diagnostics.FileVersionInfo]::GetVersionInfo($Path)
    if ($info.IsDebug -or $info.FileVersion -cne $Receipt.fileVersion -or $info.ProductVersion -cne $Receipt.productVersion -or
        $info.ProductName -cne 'ReShade' -or $info.OriginalFilename -cne "ReShade$Bits.dll") {
        throw "ReShade host version or architecture mismatch: $Bits"
    }
}

function Assert-BridgeWsiManifest([byte[]]$Bytes, [int]$Bits) {
    $doc = [Text.Encoding]::UTF8.GetString($Bytes) | ConvertFrom-Json -AsHashtable
    $layer = $doc.layer
    if ($doc.file_format_version -cne '1.2.1' -or $layer.name -cne 'VK_LAYER_NR_Nexus_WSI' -or
        $layer.library_path -cne ".\nexus-vulkan-wsi$Bits.dll" -or $layer.library_arch -cne "$Bits" -or
        $layer.type -cne 'GLOBAL' -or $doc.ContainsKey('layers') -or $layer.ContainsKey('disable_environment') -or
        $layer.ContainsKey('enable_environment') -or $layer.ContainsKey('component_layers')) {
        throw "Invalid $Bits-bit explicit Vulkan WSI layer."
    }
}

function Read-BridgeOfficialLock([byte[]]$Bytes) {
    # The lock itself travels in the kit. Pin it independently of the editable PAYLOAD.json.
    $text = [Text.UTF8Encoding]::new($false,$true).GetString($Bytes)
    $canonical = [Text.Encoding]::UTF8.GetBytes($text.Replace([Environment]::NewLine, [string][char]10))
    if ([Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($canonical)) -cne
        'D0F6D32FB73F1D1570F05266A44B51AC4CFF06DCF63649C87D6537B1409200C9') {
        throw 'Unexpected official ReShade input lock.'
    }
    return $text | ConvertFrom-Json -AsHashtable
}

# A local Setup is a signed-by-hash input, never an executable action. Read only the
# four locked members from the embedded ZIP. No temporary extraction for -WhatIf.
function Read-BridgeOfficialInput($Pin, [string]$Directory, [string]$SetupPath) {
    $result = @{}
    if (!$Directory -and !$SetupPath) { return $result }
    if (!$Pin) { throw 'Official input requires a schema 2 bridge package.' }
    $zip = $null
    try {
        if ($SetupPath) {
            $file = Get-Item -LiteralPath (Get-NexusFullPath $SetupPath)
            if ($file.Length -ne $Pin.setup.bytes) { throw 'Unexpected official full Add-on Setup length.' }
            $bytes = [IO.File]::ReadAllBytes($file.FullName)
            if ([Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($bytes)) -cne $Pin.setup.sha256) {
                throw 'Official full Add-on Setup hash mismatch.'
            }
            $offset = $Pin.setup.zipOffset
            $stream = [IO.MemoryStream]::new($bytes,$offset,($bytes.Length-$offset),$false)
            $zip = [IO.Compression.ZipArchive]::new($stream,[IO.Compression.ZipArchiveMode]::Read)
        }
        foreach ($name in $Pin.files.Keys) {
            $expected = $Pin.files[$name]
            if ($zip) {
                $entry = $zip.GetEntry($name)
                if (!$entry -or $entry.Length -ne $expected.bytes) { throw "Incorrect official Setup member: $name" }
                $memory = [IO.MemoryStream]::new()
                $reader = $entry.Open()
                try { $reader.CopyTo($memory); $data = $memory.ToArray() }
                finally { $reader.Dispose(); $memory.Dispose() }
                $hash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($data))
                $result[$name] = [pscustomobject]@{source=$name;origin='OfficialSetup';hash=$hash;data=$data}
            } else {
                $path = Get-NexusFullPath (Join-Path $Directory $name)
                $hash = Get-NexusHash $path
                $result[$name] = [pscustomobject]@{source=$path;origin='OfficialDirectory';hash=$hash}
            }
            if ($hash -cne $expected.sha256) { throw "Missing or modified official full Add-on input: $name" }
        }
        return $result
    } finally { if ($zip) { $zip.Dispose() } }
}

function Set-BridgeLayerEnvironment($Start, [string]$ReShadeDir, [string]$WsiDir) {
    $environment = $Start.Environment
    $wsi = 'VK_LAYER_NR_Nexus_WSI'
    if ($environment['VK_IMPLICIT_LAYER_PATH'] -or $environment['DISABLE_VK_LAYER_reshade_1'] -or
        $environment['RESHADE_BASE_PATH_OVERRIDE'] -or $environment['RESHADE_DISABLE_GRAPHICS_HOOK'] -or
        ($WsiDir -and $environment['VK_LAYER_PATH'])) {
        throw 'An existing Vulkan or ReShade environment override conflicts with this launch.'
    }
    foreach ($pattern in ([string]$environment['VK_LOADER_LAYERS_DISABLE']).Split(',')) {
        $filter = $pattern.Trim()
        if ($filter -and ($filter -in '~all~','~implicit~' -or 'VK_LAYER_reshade' -like $filter -or
            ($WsiDir -and ($filter -eq '~explicit~' -or $wsi -like $filter)))) {
            throw 'An existing Vulkan layer filter conflicts with this launch.'
        }
    }
    foreach ($name in 'VK_ADD_IMPLICIT_LAYER_PATH','VK_ADD_LAYER_PATH') {
        $dir = if ($name -eq 'VK_ADD_LAYER_PATH') { $WsiDir } else { $ReShadeDir }
        if (!$dir) { continue }
        if ($dir.Contains(';')) { throw 'Invalid Vulkan layer directory.' }
        $inherited = $environment[$name]
        $environment[$name] = if ($inherited) { "$dir;$inherited" } else { $dir }
    }
    if ($WsiDir) {
        $enabled = $environment['VK_LOADER_LAYERS_ENABLE']
        if ($wsi -cnotin ([string]$enabled).Split(',')) {
            $environment['VK_LOADER_LAYERS_ENABLE'] = if ($enabled) { "$enabled,$wsi" } else { $wsi }
        }
    }
}

function Get-BridgePayload([string]$Root, [string]$RhiStage, [string]$RhiRuntimeCache) {
    $manifest = Get-Content -Raw -LiteralPath (Get-NexusFullPath (Join-Path $Root 'Bridge/PAYLOAD.json')) | ConvertFrom-Json
    if ($manifest.schema -isnot [long] -or $manifest.schema -notin 1,2 -or $manifest.source -cnotmatch '^[0-9a-f]{40}$' -or
        $manifest.version -cnotmatch '^\d+\.\d+\.\d+(-[0-9A-Za-z.-]+)?$' -or
        $manifest.tag -cnotin 'unpublished', "v$($manifest.version)") {
        throw 'Invalid bridge package identity.'
    }
    $files = @{}
    $carrier = @{}
    $inputs = @{}
    $rhiFiles = 0
    [long]$rhiBytes = 0
    $kit = @(
        'Bridge/Manage.ps1','Bridge/Inspect.ps1','Bridge/nexus-carrier.exe','Bridge/renodx-dlss5-bridge.addon32',
        'Bridge/renodx-dlss5-bridge.addon64','Bridge/ReShade32.dll','Bridge/ReShade32.json','Bridge/SOURCE32.json',
        'Vulkan/GameFiles.ps1','Vulkan/Compatibility.ini','Vulkan/ReShade64.json','Vulkan/PAYLOAD.json','dxgi.dll'
    )
    $components = @(Get-BridgeBuildNames | ForEach-Object { "Bridge/$_" })
    $official = $null
    if ($manifest.schema -eq 2) {
        $kit += @($components | Where-Object { $_ -cnotin $kit }) + 'Bridge/reshade-official.lock.json'
    }
    $effect = 'reshade-shaders/Shaders/NR Nexus.fx'
    foreach ($bridge in $true, $false) {
        # The kit pins the exact Full payload list before it is used.
        $entries = if ($bridge) { $manifest.files } else {
            Get-Content -Raw -LiteralPath $files['Vulkan/PAYLOAD.json'].source | ConvertFrom-Json
        }
        if (!$bridge -and ($RhiStage -or $RhiRuntimeCache)) {
            $inputs = Read-BridgeRhiInputs $Root $RhiStage $RhiRuntimeCache $manifest $entries $files
        }
        foreach ($entry in $entries) {
            $relative = [string]$entry.path
            Assert-BridgeRelativePath $relative
            if ($files.ContainsKey($relative) -or
                ($bridge -and $relative -cnotin $kit -and $relative -cnotlike 'licenses/*') -or
                (!$bridge -and $relative -cnotin $effect, 'renodx-dlss5.addon64' -and $relative -cnotlike 'NR-Nexus/*')) {
                throw "Duplicate or unexpected payload $relative"
            }
            $origin = 'Package'
            $bytes = if ($bridge) { $entry.bytes } else { $null }
            if ($inputs.ContainsKey($relative)) {
                $inputFile = $inputs[$relative]
                $source = $inputFile.source
                $bytes = $inputFile.bytes
                $origin = $inputFile.origin
                if ($origin -ne 'Package') { ++$rhiFiles; $rhiBytes += $bytes }
            } else {
                $source = Get-NexusFullPath (Join-Path $Root $relative)
            }
            if ($entry.sha256 -notmatch '^[0-9a-f]{64}$' -or (Get-NexusHash $source) -ine $entry.sha256 -or
                ($null -ne $bytes -and ((Get-Item -LiteralPath $source).Length -ne $bytes -or $bytes -le 0))) {
                throw "Missing or mismatched package file $relative ($origin)"
            }
            if ($relative -match '\.(dll|exe|addon32|addon64)$') {
                $expectedBits = if ($bridge) { Get-BridgeComponentBits $relative } else { 64 }
                $image = Get-BridgeImage $source -Dll:($relative -notlike '*.exe')
                if ($image.bits -ne $expectedBits) { throw "Expected $expectedBits-bit image in $relative" }
            }
            if ($bridge -and $manifest.schema -eq 2) {
                if ($relative -ceq 'Bridge/reshade-official.lock.json') {
                    $official = Read-BridgeOfficialLock ([IO.File]::ReadAllBytes($source))
                } elseif ($relative -cin $components) {
                    if ($relative.EndsWith('.json')) {
                        Assert-BridgeWsiManifest ([IO.File]::ReadAllBytes($source)) (Get-BridgeComponentBits $relative)
                    } else { Assert-BridgeComponentVersion $source $relative $manifest.version }
                }
            }
            $files[$relative] = [pscustomobject]@{source=$source;hash=$entry.sha256;origin=$origin}
            if (!$bridge -or $relative -clike 'licenses/*' -or $relative -ceq 'dxgi.dll') {
                $carrier[$relative] = $files[$relative]
            }
        }
        $required = if ($bridge) {
            $kit + @('licenses/LICENSE','licenses/THIRD_PARTY_NOTICES.md','licenses/ReShade/SOURCE.json',
                'licenses/ReShade/Runtime/ReShade-LICENSE.md','licenses/RenoDX/LICENSE','licenses/NVIDIA-DLSS/LICENSE.txt')
        } else {
            @($effect,'renodx-dlss5.addon64','NR-Nexus/VERSION.txt','NR-Nexus/DEPENDENCIES.json',
                'NR-Nexus/nexus-temporal.dll','NR-Nexus/nvngx_dlssnr.dll','NR-Nexus/licenses/RenoFX/LICENSE',
                'NR-Nexus/licenses/temporal/NVIDIA-VFG/Notice.txt')
        }
        foreach ($name in $required) {
            if (!$files.ContainsKey($name)) { throw "Package lacks $name" }
        }
    }
    $version = [IO.File]::ReadAllLines($files['NR-Nexus/VERSION.txt'].source)
    if ($version[0] -cne "Version: $($manifest.version)" -or $version[1] -cne "Tag: $($manifest.tag)" -or
        $version[2] -cne "Source: $($manifest.source)") {
        throw 'The bridge and the assembled x64 package are different builds.'
    }
    $hosts = @{}
    foreach ($bits in 32, 64) {
        $is32 = $bits -eq 32
        $source = if ($is32) { 'Bridge/SOURCE32.json' } else { 'licenses/ReShade/SOURCE.json' }
        $dll = if ($is32) { 'Bridge/ReShade32.dll' } else { 'dxgi.dll' }
        $layer = if ($is32) { 'Bridge/ReShade32.json' } else { 'Vulkan/ReShade64.json' }
        $architecture = if ($is32) { 'x86' } else { 'x64' }
        $receipt = Get-Content -Raw -LiteralPath $files[$source].source | ConvertFrom-Json
        $vk = (Get-Content -Raw -LiteralPath $files[$layer].source | ConvertFrom-Json).layer
        if ($receipt.schema -cne 'nr-nexus-reshade-source/1' -or $receipt.architecture -cne $architecture -or
            $receipt.sourceRevision -cnotmatch '^[0-9a-f]{40}$' -or
            $receipt.dllSha256 -ine $files[$dll].hash -or $receipt.fullAddonLevel -ne 2 -or $receipt.addonApi -lt 18 -or
            $receipt.vulkanManifest.sha256 -ine $files[$layer].hash -or $vk.name -cne 'VK_LAYER_reshade' -or
            $vk.library_path -cne ".\ReShade$bits.dll" -or !$receipt.notices.Count) {
            throw "Invalid full add-on host receipt for $architecture"
        }
        foreach ($notice in $receipt.notices) {
            if ($notice.path -cnotlike 'licenses/ReShade/Runtime/*' -or !$files.ContainsKey($notice.path) -or
                $files[$notice.path].hash -ine $notice.sha256) { throw "Missing or mismatched notice $($notice.path)" }
        }
        if ($manifest.schema -eq 2 -and ($receipt.PSObject.Properties['bridgeHdr'] -or $receipt.PSObject.Properties['compatibility'] -or
            $receipt.sourceTag -cne 'v6.9.1' -or $receipt.sourceRevision -cne '564c6c1b0c5fe5861ce3adc3ce8573ef9ecd492a' -or
            $receipt.fileVersion -cne '6.9.1.1' -or $receipt.productVersion -cne '6.9.1 UNOFFICIAL' -or
            $receipt.configuration -cne 'Release' -or $receipt.addonApi -ne 21)) {
            throw "Expected unmodified ReShade 6.9.1 for $architecture."
        }
        if ($manifest.schema -eq 2) { Assert-BridgeHostVersion $files[$dll].source $bits $receipt }
        $hosts[$bits] = [pscustomobject]@{dll=$files[$dll];layer=$files[$layer];revision=$receipt.sourceRevision}
    }
    if ($hosts[32].revision -cne $hosts[64].revision) { throw 'ReShade source revisions differ.' }
    $carrier['nexus-carrier.exe'] = $files['Bridge/nexus-carrier.exe']
    $carrier['licenses/ReShade/SOURCE32.json'] = $files['Bridge/SOURCE32.json']
    return [pscustomobject]@{
        schema=$manifest.schema;official=$official
        files=$files;carrier=$carrier;hosts=$hosts;version=$manifest.version;source=$manifest.source
        rhiInputFiles=$rhiFiles;rhiInputBytes=$rhiBytes
    }
}
