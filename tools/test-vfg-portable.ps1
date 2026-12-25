#Requires -Version 7.0
<#
.SYNOPSIS
Runs the real VFG Performance worker transport on a selected physical GPU without launching a game.
.DESCRIPTION
Requires Visual Studio 2022 C++ Build Tools and a built or extracted Nexus Full package
under this D-drive checkout. The actual test exercises seven frame groups (including
multiplier changes, reset and skipped phase), shared D3D12 fences, and pixel readback.
The input runtimes are shared read-only with the owned test directory. A passing smoke
confirms transport and sampled color channels, not game FPS, visual quality or pacing.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateSet('NVIDIA','AMD','Intel')][string]$Vendor,
    [ValidateSet(1,2)][int[]]$Model = @(1,2),
    [ValidateSet('RGBA8','BGRA8','RGB10A2')][string[]]$Format = @('RGBA8','BGRA8','RGB10A2'),
    [ValidateRange(128,3840)][int]$Width = 1280,
    [ValidateSet(0,384,416,448,480,540,720,864,1080)][int]$FlowShortSide = 0,
    [string]$RuntimeDirectory = 'build/Release/NR-Nexus',
    [string]$OutputDirectory = "tmp/vfg-portable-smoke-$([guid]::NewGuid().ToString('N'))"
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $PSScriptRoot 'project-paths.ps1')
. (Join-Path $root 'tests/test-support.ps1')
. (Join-Path $PSScriptRoot 'vfg-portable-package.ps1')
$runtime = Resolve-NexusProjectPath -Root $root -Path $RuntimeDirectory
$output = Resolve-NexusProjectPath -Root $root -Path $OutputDirectory
if ([IO.Path]::GetPathRoot($runtime) -ine 'D:\' -or [IO.Path]::GetPathRoot($output) -ine 'D:\') { throw 'VFG portable test requires D-drive project paths.' }
# Match the protocol's model-specific targets. An explicit unsupported target
# must not be silently replaced with 540 in a volunteer's report.
$flowTargets = @{ 1=@(540,720,864,1080); 2=@(384,416,448,480,540) }
if ($FlowShortSide) {
    foreach ($m in $Model) {
        if ($FlowShortSide -notin $flowTargets[$m]) {
            throw "FlowShortSide $FlowShortSide is not supported by model $m. Model 1 (Medium): 540/720/864/1080; model 2 (High): 384/416/448/480/540. Specify a compatible -Model or omit -FlowShortSide (default 540)."
        }
    }
}
$effectiveFlow = if ($FlowShortSide) { $FlowShortSide } else { 540 }
$directory = Initialize-TestOutput -Path $output
$environment = @{}
$outcome = 'Failed'
$vendorId = @{ NVIDIA='10de'; AMD='1002'; Intel='8086' }[$Vendor]
$formatId = @{ RGBA8=28; BGRA8=87; RGB10A2=24 }
try {
    $processTemp = Join-Path $directory 'temp'
    [void][IO.Directory]::CreateDirectory($processTemp)
    foreach ($variable in 'TEMP','TMP','TMPDIR') {
        $environment[$variable] = [Environment]::GetEnvironmentVariable($variable, 'Process')
        [Environment]::SetEnvironmentVariable($variable, $processTemp, 'Process')
    }
    Push-Location -LiteralPath $directory
    try {
        $lock = Get-Content -LiteralPath (Join-Path $root 'host/temporal-lock.json') -Raw | ConvertFrom-Json
        $vfg = Get-Content -LiteralPath (Join-Path $root 'host/nvidia-vfg-lock.json') -Raw | ConvertFrom-Json
        $fixture = Join-Path $directory 'runtime'
        $rows = @($lock.depth.runtime_files | Where-Object package -clike '*.dll')
        $inputs = foreach ($row in $rows) {
            $relative = $row.package.Substring('NR-Nexus/'.Length)
            $source = Join-Path $runtime $relative
            if ((Get-FileHash -LiteralPath $source).Hash -ine $row.sha256) { throw "Unpinned VFG runtime: $relative" }
            Add-TestReadOnlyInputLink -Directory $directory -Source $source -Destination (Join-Path $fixture $relative)
            [ordered]@{ path=$relative; sha256=$row.sha256 }
        }
        $relativeFiles = @('vfg-portable/nexus-vfg-worker.exe') + @(Get-VfgPortableAssetPaths $root | Where-Object { $_ -clike 'shaders/*' } | ForEach-Object { "vfg-portable/$_" })
        $relativeFiles += @($vfg.runtime | ForEach-Object { "nvidia-vfg/nvvfx/libs/$_" })
        $inputs += @(foreach ($relative in $relativeFiles) {
            $source = Join-Path $runtime $relative
            Add-TestReadOnlyInputLink -Directory $directory -Source $source -Destination (Join-Path $fixture $relative)
            [ordered]@{ path=$relative; sha256=(Get-FileHash -LiteralPath $source).Hash }
        })
        $inputs | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $directory 'inputs.json') -Encoding utf8
        Initialize-TestBuild
        $source = Join-Path $root 'tests/vfg_portable_transport_tests.cpp'
        $exe = Join-Path $directory 'vfg-portable-transport.exe'
        $obj = Join-Path $directory 'vfg-portable-transport.obj'
        Register-TestCompilerOutput -Directory $directory -ObjectPath $obj -ExecutablePath $exe
        Register-TestDisposable -Directory $directory -Path $exe -Kind fixture-executable
        & cl.exe /nologo /std:c++20 /EHsc /utf-8 /O2 /MT /DNOMINMAX /DWIN32_LEAN_AND_MEAN /bigobj "/Fe$exe" "/Fo$obj" $source /link d3d12.lib dxgi.lib dxguid.lib version.lib 2>&1 |
            Tee-Object -FilePath (Join-Path $directory 'build.log')
        if ($LASTEXITCODE -ne 0) { throw 'Native VFG worker transport smoke build failed.' }
        $worker = Join-Path $fixture 'vfg-portable/nexus-vfg-worker.exe'
        $shaders = Join-Path $fixture 'vfg-portable/shaders'
        $models = Join-Path $fixture 'nvidia-vfg/nvvfx/libs'
        $results = foreach ($m in ($Model | Select-Object -Unique)) {
            foreach ($f in ($Format | Select-Object -Unique)) {
                $name = "$Vendor-model$m-$f"
                $arguments = @(('"'+$worker+'"'),('"'+$shaders+'"'),('"'+$fixture+'"'),('"'+$models+'"'),$formatId[$f],$m,$vendorId,$Width,$FlowShortSide)
                $timer = [Diagnostics.Stopwatch]::StartNew()
                Invoke-TestProcess -Executable $exe -Directory $directory -Name $name -Arguments $arguments -TimeoutMilliseconds 180000 -DeferFailureCleanup | Out-Host
                $timer.Stop()
                [ordered]@{ vendor=$Vendor; vendorId=$vendorId; model=$m; format=$f; width=$Width; height=720; flowShortSideRequested=$FlowShortSide; flowShortSide=$effectiveFlow; status='Passed'; elapsedSeconds=$timer.Elapsed.TotalSeconds; stdout="$name.stdout.log"; stderr="$name.stderr.log" }
            }
        }
        $results | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $directory 'result.json') -Encoding utf8
        $outcome = 'Passed'
    } finally { Pop-Location }
} finally {
    foreach ($variable in $environment.Keys) { [Environment]::SetEnvironmentVariable($variable, $environment[$variable], 'Process') }
    Complete-TestOutput -Directory $directory -Outcome $outcome
    Write-Host "VFG portable worker smoke: $directory"
}
