#Requires -Version 7.1
# Offline route parity with RHI f74e9233 (Nexus capability): no deployment,
# download, registry writes or running games.
[CmdletBinding()]
param(
    [string]$OutputDirectory = "tmp/bridge-oneclick/routes/$([guid]::NewGuid().ToString('N'))",
    [string]$WrapperRoot
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot '../test-support.ps1')
. (Join-Path $PSScriptRoot '../../distribution/vulkan/GameFiles.ps1')
. (Join-Path $PSScriptRoot '../../distribution/bridge/Inspect.ps1')
$output = Initialize-TestOutput $OutputDirectory
$fixture = Join-Path $output 'fixtures'
[void][IO.Directory]::CreateDirectory($fixture)
$script:checks = 0
$script:results = @()
$outcome = 'Failed'

function Assert-Route([bool]$Pass,[string]$Description) {
    if (!$Pass) { throw "Bridge route check failed: $Description" }
    ++$script:checks
    $script:results += $Description
}

# Self-contained minimal PE fixture: normal and delay import descriptor tables.
# Deliberately not a runnable PE. Same byte layout as install.ps1's test images.
function New-RouteImage([string]$Path,[int]$Bits,[string]$Import='',[string]$Delayed='',[switch]$Dll) {
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($Path))
    $b=[byte[]]::new(1024)
    $pe=64; $optional=$pe+24
    $size=if ($Bits -eq 32) {224} else {240}
    $section=$optional+$size; $directories=$section-128
    foreach ($v in @(@(0,0x5a4d),@(60,$pe),@($pe,0x4550),@(($pe+6),1),@(($directories-4),16),
                      @(($section+8),512),@(($section+12),4096),@(($section+16),512),@(($section+20),512))) {
        [BitConverter]::GetBytes([int]$v[1]).CopyTo($b,$v[0])
    }
    [BitConverter]::GetBytes([uint16]$(if ($Bits -eq 32) {0x14c} else {0x8664})).CopyTo($b,$pe+4)
    [BitConverter]::GetBytes([uint16]$size).CopyTo($b,$pe+20)
    [BitConverter]::GetBytes([uint16](2 + 0x2000 * [int]$Dll.IsPresent)).CopyTo($b,$pe+22)
    [BitConverter]::GetBytes([uint16]$(if ($Bits -eq 32) {0x10b} else {0x20b})).CopyTo($b,$optional)
    [Text.Encoding]::ASCII.GetBytes('.rdata').CopyTo($b,$section)
    if ($Import) {
        [BitConverter]::GetBytes(4096).CopyTo($b,$directories+8)
        [BitConverter]::GetBytes(40).CopyTo($b,$directories+12)
        [BitConverter]::GetBytes(4352).CopyTo($b,524)
        [Text.Encoding]::ASCII.GetBytes($Import).CopyTo($b,768)
    }
    if ($Delayed) {
        [BitConverter]::GetBytes(4160).CopyTo($b,$directories+104)
        [BitConverter]::GetBytes(64).CopyTo($b,$directories+108)
        [BitConverter]::GetBytes(1).CopyTo($b,576)
        [BitConverter]::GetBytes(4416).CopyTo($b,580)
        [Text.Encoding]::ASCII.GetBytes($Delayed).CopyTo($b,832)
    }
    [IO.File]::WriteAllBytes($Path,$b)
}

function New-RouteCase([string]$Name,[int]$Bits,[string]$Import='',[string]$Delayed='') {
    $d=Join-Path $fixture $Name
    $e=Join-Path $d 'game.exe'
    New-RouteImage $e $Bits $Import $Delayed
    [pscustomobject]@{dir=$d; image=(Get-BridgeImage $e -InspectImports); exe=$e}
}

function Get-CasePlan($Case,[string]$GraphicsRoute='') {
    Get-BridgeAutomaticPlan $Case.dir $Case.image -GraphicsRoute $GraphicsRoute
}

function Assert-Plan($Plan,[string]$Action,[string]$Renderer,[string]$Route,[string]$Startup,[string]$What) {
    Assert-Route ($Plan.action -eq $Action -and $Plan.renderer -eq $Renderer -and $Plan.route -eq $Route -and
        $Plan.startup -eq $Startup) "$What ($Action, $Renderer, $Route, $Startup)"
}

function Link-Wrapper($Case,[string]$Source,[string]$Leaf) {
    Add-TestReadOnlyInputLink $output (Join-Path $WrapperRoot $Source) (Join-Path $Case.dir $Leaf)
}

function Write-DgConfig($Case,[string]$Renderer='D3D11') {
    [IO.File]::WriteAllText((Join-Path $Case.dir 'dgVoodoo.conf'),(Get-BridgeDgConfigText $Renderer))
}

try {
    # Inputs/output parity from RHI Defaults and Unsupported tests. DirectDraw
    # is one family, not an inferred precise Direct3D version.
    foreach ($row in @(
        @('ddraw',32,'ddraw.dll','ddraw','install','D3D11','dgvoodoo-dx11','Normal'),
        @('legacyD3D',32,'d3dim700.dll','ddraw','install','D3D11','dgvoodoo-dx11','Normal'),
        @('glide64',64,'glide2x.dll','glide','install','D3D11','dgvoodoo-glide-dx11','Normal'),
        @('dx8_32',32,'d3d8.dll','dx8','install','D3D11','dgvoodoo-dx11','Normal'),
        @('dx8_64',64,'d3d8.dll','dx8','install','Vulkan','dxvk-dx8','LaunchVulkan'),
        @('dx9',32,'d3d9.dll','D3D9','direct','D3D9','native','Normal'),
        @('dx10',64,'d3d10.dll','D3D10','direct','D3D10','native','Normal'),
        @('dx10_1',32,'d3d10_1.dll','D3D10','direct','D3D10','native','Normal'),
        @('gl',64,'opengl32.dll','OpenGL','direct','OpenGL','native','Normal'),
        @('dx11_64',64,'d3d11.dll','D3D11','direct','D3D11','native','Standard'),
        @('dx12_64',64,'d3d12.dll','D3D12','direct','D3D12','native','Standard'),
        @('vk_64',64,'vulkan-1.dll','Vulkan','direct','Vulkan','native','Standard'),
        @('dx11_32',32,'d3d11.dll','D3D11','direct','D3D11','native','Normal'),
        @('dx12_32',32,'d3d12.dll','D3D12','direct','D3D12','native','Normal'),
        @('vk_32',32,'vulkan-1.dll','Vulkan','direct','Vulkan','native','LaunchVulkan')
    )) {
        $case=New-RouteCase $row[0] $row[1] $row[2]
        $plan=Get-CasePlan $case
        Assert-Route ($plan.original -eq $row[3] -and $plan.bits -eq $row[1]) "Original API family and bitness $($row[0])"
        Assert-Plan $plan $row[4] $row[5] $row[6] $row[7] $row[0]
        Assert-Route (@(Get-ChildItem -LiteralPath $case.dir -Force).Count -eq 1) "Read-only plan $($row[0])"
        if ($row[0] -in 'glide64','dx8_64','dx11_64') {
            $manage = Join-Path $PSScriptRoot '../../distribution/bridge/Manage.ps1'
            $inspect = & $manage Inspect $case.exe -TestStoreRoot $fixture -Json | ConvertFrom-Json
            $expectedRoute = if ($row[7] -eq 'Standard') { 'NativeX64' } else { 'Bridge' }
            Assert-Route ($inspect.route -eq $expectedRoute -and $inspect.graphicsPlan.startup -eq $row[7] -and
                $inspect.selectedApi -eq $row[5] -and ![IO.Directory]::Exists((Join-Path $fixture 'state'))) "Inspect reports actual x64 route $($row[0])"
        }
    }

    $multi=New-RouteCase 'glide-multi' 32 'glide2x.dll' 'glide3x.dll'
    $plan=Get-CasePlan $multi
    Assert-Route ($plan.original -eq 'glide' -and $plan.members.Count -eq 2 -and
        'glide2x.dll' -in $plan.members.name -and 'glide3x.dll' -in $plan.members.name) 'Multi-Glide exact ABI selection, including delay import'
    Assert-Route ($plan.members.entry -contains '3Dfx/x86/Glide3x.dll') 'Exact original Glide archive member'
    $plan64=Get-CasePlan (New-RouteCase 'dx8-x64-pair' 64 'd3d8.dll')
    Assert-Route ($plan64.members.Count -eq 2 -and $plan64.members.entry -contains 'dxvk-3.2.1/x64/d3d9.dll') 'DXVK requires matching x64 pair'
    $direct=Get-CasePlan (New-RouteCase 'draw-pair' 32 'ddraw.dll')
    Assert-Route ($direct.members.Count -eq 2 -and 'd3dimm.dll' -in $direct.members.name) 'DDraw family includes DDraw and D3DImm'

    $choice=New-RouteCase 'multi-api' 32 'd3d8.dll' 'opengl32.dll'
    Assert-Route ((Get-CasePlan $choice).action -eq 'needs-choice') 'Ambiguous distinct renderers are not inferred'
    $unknown=New-RouteCase 'unknown-launcher' 32 'kernel32.dll'
    Assert-Route ((Get-CasePlan $unknown).action -eq 'needs-choice') 'Unknown launcher needs actual renderer'
    Assert-Route ((Get-CasePlan (New-RouteCase 'unknown-dxgi' 64 'dxgi.dll')).action -eq 'needs-choice') 'DXGI alone does not imply D3D11'
    Assert-Route ((Get-CasePlan (New-RouteCase 'unsupported-ddraw64' 64 'ddraw.dll')).action -eq 'unsupported') 'DDraw x64 unsupported'
    Assert-Route ((Get-BridgeAutomaticPlan $unknown.dir ([pscustomobject]@{bits=16;candidates=@('dx8');imports=@()})).action -eq 'unsupported') 'Unsupported bitness'
    $native64=New-RouteCase 'native-explicit' 64 'd3d11.dll'
    Assert-Plan (Get-BridgeAutomaticPlan $native64.dir $native64.image D3D11) 'direct' 'D3D11' 'native' 'Normal' 'Explicit native x64 Bridge override'
    $eight=New-RouteCase 'alternatives' 32 'd3d8.dll'
    Assert-Plan (Get-CasePlan $eight d3d8to9) 'install' 'D3D9' 'd3d8to9' 'Normal' 'Explicit supported clean alternate'
    Assert-Plan (Get-CasePlan $eight dgvoodoo-dx12) 'install' 'D3D12' 'dgvoodoo-dx12' 'Normal' 'Explicit DX12 converter output'
    Assert-Route ((Get-CasePlan $eight dgvoodoo-glide-dx11).action -eq 'unsupported') 'Route cannot mismatch source API'

    # Synthetic Source module resolution remains independent of converter routes.
    $source=New-RouteCase 'source' 32 'kernel32.dll'
    New-RouteImage (Join-Path $source.dir 'bin/shaderapidx9.dll') 32 'd3d9.dll' -Dll
    $module=Get-BridgeSourceRenderer $source.dir 32 D3D9
    $source.image.candidates=@('D3D9')
    Assert-Route ($module.proxy -eq 'bin/d3d9.dll' -and (Get-CasePlan $source).route -eq 'native') 'Verified nested Source route remains native D3D9 Bridge'
    $wrong=New-RouteCase 'wrong-source-bits' 32 'kernel32.dll'
    New-RouteImage (Join-Path $wrong.dir 'bin/shaderapidx9.dll') 64 'd3d9.dll' -Dll
    Assert-Route ($null -eq (Get-BridgeSourceRenderer $wrong.dir 32 D3D9 -Optional)) 'Wrong-bitness Source renderer not selected'

    $bad=New-RouteCase 'foreign-wrapper' 32 'd3d8.dll'
    New-RouteImage (Join-Path $bad.dir 'd3d8.dll') 32 -Dll
    Assert-Route ((Get-CasePlan $bad).action -eq 'conflict') 'Unknown existing converter is not overwritten'
    $bad64=New-RouteCase 'wrong-bitness-wrapper' 32 'd3d8.dll'
    New-RouteImage (Join-Path $bad64.dir 'd3d8.dll') 64 -Dll
    Assert-Route ((Get-CasePlan $bad64).action -eq 'conflict') 'Wrong-bitness converter is not overwritten'

    # Real, already-verified public release members, linked read-only from the
    # test input cache. No wrapper is ever loaded by this suite.
    if ($WrapperRoot) {
        $rootFull=[IO.Path]::GetFullPath($WrapperRoot)
        $WrapperRoot=$rootFull
        $archivePaths=@{
            dgVoodoo='dg/dgVoodoo2_87_8.zip'; DXVK='vk/dxvk-3.2.1.tar.gz'; d3d8to9='89/d3d8.dll'
        }
        foreach ($adapter in $archivePaths.Keys) {
            $asset=Get-BridgeConverterAsset $adapter
            $archive=Get-Item -LiteralPath (Join-Path $WrapperRoot $archivePaths[$adapter])
            Assert-Route ($archive.Length -eq $asset.bytes -and (Get-NexusHash $archive.FullName) -eq $asset.sha256) "Original official $adapter archive digest and length"
        }
        $reuse=New-RouteCase 'reuse-89' 32 'd3d8.dll'
        Link-Wrapper $reuse '89/d3d8.dll' 'd3d8.dll'
        Assert-Plan (Get-CasePlan $reuse) 'reuse' 'D3D9' 'd3d8to9' 'Normal' 'ExistingRouteWins d3d8to9'
        Assert-Route ((Get-CasePlan $reuse dgvoodoo-dx11).action -eq 'conflict') 'Explicit mismatch cannot replace existing route'

        $dg=New-RouteCase 'reuse-dg' 32 'd3d8.dll'
        Link-Wrapper $dg 'dg/extract/MS/x86/D3D8.dll' 'd3d8.dll'
        Write-DgConfig $dg D3D12
        Assert-Plan (Get-CasePlan $dg) 'reuse' 'D3D12' 'dgvoodoo-dx12' 'Normal' 'Non-default existing DX12 route preserved'
        [IO.File]::WriteAllText((Join-Path $dg.dir 'dgVoodoo.conf'),(Get-BridgeDgConfigText D3D12).Replace('DisableAndPassThru = false','DisableAndPassThru = true'))
        Assert-Route ((Get-CasePlan $dg).action -eq 'conflict') 'Invalid dgVoodoo output config rejected'

        $mixed=New-RouteCase 'conflict-mixed' 32 'd3d8.dll'
        Link-Wrapper $mixed 'dg/extract/MS/x86/D3D8.dll' 'd3d8.dll'
        Link-Wrapper $mixed 'vk/extract/dxvk-3.2.1/x32/d3d9.dll' 'd3d9.dll'
        Write-DgConfig $mixed
        Assert-Route ((Get-CasePlan $mixed).action -eq 'conflict') 'Complete and partial incompatible routes conflict'

        $paired=New-RouteCase 'reuse-vk' 64 'd3d8.dll'
        Link-Wrapper $paired 'vk/extract/dxvk-3.2.1/x64/d3d8.dll' 'd3d8.dll'
        Assert-Route ((Get-CasePlan $paired).action -eq 'conflict') 'Partial DXVK pair rejected'
        Link-Wrapper $paired 'vk/extract/dxvk-3.2.1/x64/d3d9.dll' 'd3d9.dll'
        Assert-Plan (Get-CasePlan $paired) 'reuse' 'Vulkan' 'dxvk-dx8' 'LaunchVulkan' 'Complete paired DXVK reused'

        $vk9=New-RouteCase 'reuse-vk9' 32 'd3d9.dll'
        Link-Wrapper $vk9 'vk/extract/dxvk-3.2.1/x32/d3d9.dll' 'd3d9.dll'
        Assert-Plan (Get-CasePlan $vk9) 'reuse' 'Vulkan' 'dxvk-dx9-existing' 'LaunchVulkan' 'Historical DX9 to DXVK borrowed only'
        Assert-Route ((Get-BridgeLegacyAdapter $vk9.dir 32 dx9 DXVK Vulkan).hashes.Count -eq 1) 'Explicit historical single DX9 DXVK input'

        $draw=New-RouteCase 'reuse-draw' 32 'ddraw.dll'
        Link-Wrapper $draw 'dg/extract/MS/x86/DDraw.dll' 'ddraw.dll'
        Write-DgConfig $draw
        Assert-Route ((Get-CasePlan $draw).action -eq 'conflict') 'Automatic DDraw route rejects incomplete pair'
        # Old explicit DirectDraw-only games are still accepted, including
        # an old ledger with one DLL plus config.
        Assert-Route ((Get-BridgeLegacyAdapter $draw.dir 32 ddraw dgVoodoo D3D11).hashes.Count -eq 2) 'Explicit DDraw-only historical path'
        Assert-Route ((Get-BridgeLegacyAdapter $draw.dir 32 ddraw dgVoodoo D3D11 @('ddraw.dll')).hashes.Count -eq 2) 'One-DLL prior ledger remains valid'
        Link-Wrapper $draw 'dg/extract/MS/x86/D3DImm.dll' 'd3dimm.dll'
        Assert-Plan (Get-CasePlan $draw) 'reuse' 'D3D11' 'dgvoodoo-dx11' 'Normal' 'DDraw complete pair reused'

        Link-Wrapper $multi 'dg/extract/3Dfx/x86/Glide2x.dll' 'glide2x.dll'
        Write-DgConfig $multi
        Assert-Route ((Get-CasePlan $multi).action -eq 'conflict') 'Required second Glide ABI missing'
        Link-Wrapper $multi 'dg/extract/3Dfx/x86/Glide3x.dll' 'glide3x.dll'
        $both=Get-CasePlan $multi
        Assert-Plan $both 'reuse' 'D3D11' 'dgvoodoo-glide-dx11' 'Normal' 'Both required Glide ABIs verified'
        Assert-Route ($both.legacy.hashes.Count -eq 3) 'Both ABI hashes plus config retained in identity'
    }

    [pscustomobject]@{status='Passed';evidence='STATIC+MOCK';checks=$script:checks;realWrapperInputs=[bool]$WrapperRoot
        results=$script:results;gameStarted=$false;source='RHI f74e9233 Nexus route parity'} |
        ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $output 'result.json') -Encoding utf8
    $outcome='Passed'
    "$script:checks route checks passed. $output"
} finally {
    foreach ($file in Get-ChildItem -LiteralPath $fixture -File -Recurse -Force) {
        Register-TestDisposable -Directory $output -Path $file.FullName -Kind 'synthetic-input'
    }
    Complete-TestOutput $output $outcome
}

