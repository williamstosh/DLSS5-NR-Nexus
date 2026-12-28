# Native, hidden-window source probes. These do not install ReShade or launch a game.
[CmdletBinding()]
param(
    [ValidateNotNullOrEmpty()][ValidateSet('x86','x86-laa','x64')][string[]]$Architecture = @('x86'),
    [ValidateNotNullOrEmpty()][ValidateSet('dx9','dx10','gl','vk')][string[]]$Api = @('dx9','dx10','gl','vk'),
    [ValidateSet('nvidia','amd')][string]$VulkanVendor = 'nvidia',
    [switch]$Transfer,
    [switch]$Scene,
    [ValidateNotNullOrEmpty()][ValidateSet('9','9ex','9on12')][string[]]$Route = @('9','9ex','9on12'),
    [ValidateRange(64,16384)][int]$TransferWidth = 640,
    [ValidateRange(4,65510)][int]$TransferFrames = 16,
    [ValidateRange(1,1000)][int]$TransferHz = 120,
    [switch]$HoldPresent,
    [switch]$Dx9Baseline,
    [switch]$Dx9ABBA,
    [ValidateRange(0,1000)][int]$BeforePresentUs = 0,
    [switch]$Measure,
    [ValidateRange(1,1000)][int]$Repeat = 1,
    [string]$VulkanIncludeDirectory,
    [string]$OutputDirectory = (Join-Path $PSScriptRoot "../../tmp/cross-api/sources/$([guid]::NewGuid().ToString('N'))")
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot '../test-support.ps1')
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
if (!$PSBoundParameters.ContainsKey('Api')) {
    if ($Transfer) { $Api = @('dx9') }
    elseif ($Measure) { $Api = @('dx10') }
    elseif ($PSBoundParameters.ContainsKey('VulkanVendor')) { $Api = @('vk') }
}
$Architecture = @($Architecture.ToLowerInvariant() | Select-Object -Unique)
$Api = @($Api.ToLowerInvariant() | Select-Object -Unique)
$Route = @($Route.ToLowerInvariant() | Select-Object -Unique)
if ($Dx9Baseline -and $Dx9ABBA) { throw 'Use either -Dx9Baseline or -Dx9ABBA.' }
if (($Dx9Baseline -or $Dx9ABBA -or $BeforePresentUs) -and
    (!$Transfer -or $Route.Count -ne 1 -or $Route[0] -ne '9ex')) {
    throw 'DX9 query timing options require -Transfer -Route 9ex.'
}
if (!$Transfer -and ($PSBoundParameters.Keys -match '^(Route|TransferWidth|TransferFrames|TransferHz|HoldPresent)$')) {
    throw 'DX9 transfer options require -Transfer.'
}
if ($Scene -and (!$Transfer -or $Route.Count -ne 1 -or $Route[0] -ne '9on12')) {
    throw 'Use -Scene with -Transfer -Route 9on12.'
}
if ($Transfer -and 'dx9' -notin $Api) { throw '-Transfer requires dx9.' }
if ($Measure -and !$Transfer -and 'dx10' -notin $Api) { throw 'Use -Measure with dx10 or -Transfer.' }
if ($PSBoundParameters.ContainsKey('VulkanVendor') -and 'vk' -notin $Api) { throw '-VulkanVendor requires vk.' }
if ($Transfer -and $Measure) {
    if (!$PSBoundParameters.ContainsKey('TransferWidth')) { $TransferWidth = 1920 }
    if (!$PSBoundParameters.ContainsKey('TransferFrames')) { $TransferFrames = 180 }
    if (!$PSBoundParameters.ContainsKey('TransferHz')) { $TransferHz = 60 }
}
# Each transfer includes 25 warm-up frames. Leave 30 seconds for device startup
# and teardown within Invoke-TestProcess's 180-second per-process limit.
if ($Transfer -and ($TransferFrames + 25) -gt 150 * $TransferHz) {
    throw 'A transfer run exceeds the test process timeout. Use fewer frames per run and -Repeat.'
}
$vswhere = Join-Path ([Environment]::GetEnvironmentVariable('ProgramFiles(x86)')) 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs -or $LASTEXITCODE) { throw 'Missing x86/x64 C++ toolchain.' }
if ('vk' -in $Api -and !$VulkanIncludeDirectory) {
    $VulkanIncludeDirectory = & (Join-Path $root 'tools/setup-vulkan-headers.ps1')
}
$tools = @{
    dx9 = @('d3d9.lib','d3d11.lib')
    dx10 = @('d3d10.lib','d3d10_1.lib','d3d11.lib','d3d12.lib')
    gl = @('opengl32.lib','gdi32.lib','d3d11.lib','d3d12.lib')
    vulkan = @('d3d12.lib')
    dx9_transfer = @('d3d9.lib','d3d11.lib','d3d12.lib')
    dx9_receiver = @('d3d12.lib','/SUBSYSTEM:WINDOWS')
}
$saved = @{}
foreach ($name in 'PATH','INCLUDE','LIB','LIBPATH','WindowsSdkDir','WindowsSDKVersion','VCToolsInstallDir','TEMP','TMP','TMPDIR') {
    $saved[$name] = [Environment]::GetEnvironmentVariable($name)
}
$outcome = 'Failed'
$runnerHash = (Get-FileHash -LiteralPath $PSCommandPath).Hash
$directory = Initialize-TestOutput $OutputDirectory
$compiled = [Collections.Generic.List[object]]::new()
$runs = [Collections.Generic.List[object]]::new()
try {
    $shaderInputs = [ordered]@{}
    if ('vk' -in $Api -or $Transfer) {
        $env:TEMP = $env:TMP = $env:TMPDIR = $directory
        . (Join-Path $PSScriptRoot 'depth-shaders.ps1')
        New-CrossApiDepthShaders $directory (Join-Path $root '.local/renodx/src') (Join-Path $root '.local/shader-tools') `
            (Join-Path $root 'build/Release/embed_file.exe') $shaderInputs -BuildMissingTool -Vulkan:('vk' -in $Api) -Sm5:$Transfer
    }
    $targets = $Architecture
    if ($Transfer) {
        $targets = @('x64') + @($targets | Where-Object { $_ -ne 'x64' })
        [void][IO.Directory]::CreateDirectory((Join-Path $directory 'NR-Nexus-Carrier'))
    }
    foreach ($target in $targets) {
        foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
        $env:TEMP = $env:TMP = $env:TMPDIR = $directory
        $vcvars = if ($target -eq 'x64') { 'vcvars64.bat' } else { 'vcvarsamd64_x86.bat' }
        Initialize-TestBuild (Join-Path $vs "VC/Auxiliary/Build/$vcvars")
        $laa = if ($target -eq 'x86') { '/LARGEADDRESSAWARE:NO' } else { '/LARGEADDRESSAWARE' }
        $probes = @()
        if ($Transfer -and $target -eq 'x64') { $probes += 'dx9_receiver' }
        if ($target -in $Architecture) {
            $probes += @($Api | ForEach-Object { if ($_ -eq 'vk') { 'vulkan' } else { $_ } })
            if ($Transfer) { $probes += 'dx9_transfer' }
        }
        foreach ($probe in $probes) {
            $id = "$($probe.Replace('_','-'))-$target"
            $binary = if ($probe -eq 'dx9_receiver') { 'NR-Nexus-Carrier/nexus-carrier.exe' } else { "$id.exe" }
            $exe = Join-Path $directory $binary
            $obj = Join-Path $directory "$id.obj"
            $deps = Join-Path $directory "$id.deps.json"
            $buildLog = Join-Path $directory "$id.build.log"
            Register-TestCompilerOutput $directory $obj $exe
            Register-TestDisposable $directory $deps 'compiler-intermediate'
            Register-TestDisposable $directory $exe 'fixture'
            $options = @('/nologo','/std:c++20','/EHsc','/O2','/MT','/utf-8','/permissive-','/WX',
                '/DUNICODE','/D_UNICODE','/DNOMINMAX','/DWIN32_LEAN_AND_MEAN',"/I$root",'/sourceDependencies',$deps)
            if ($probe -eq 'vulkan') {
                $options += @('/W3',"/I$directory","/I$VulkanIncludeDirectory","/I$root/.local/renodx/external/reshade/include")
            } else { $options += '/W4' }
            if ($probe -eq 'dx9_transfer') { $options += "/I$directory" }
            $source = Join-Path $PSScriptRoot "$probe.cpp"
            $options += @($source,"/Fo$obj","/Fe$exe",'/link','/INCREMENTAL:NO',$laa,
                'dxgi.lib','user32.lib','psapi.lib') + $tools[$probe]
            $buildStart = [DateTime]::UtcNow
            & cl.exe @options *> $buildLog
            if ($LASTEXITCODE) { throw "Compile failed for $id. See $buildLog" }
            $pe = [IO.File]::ReadAllBytes($exe)
            $header = [BitConverter]::ToInt32($pe,60)
            if ([BitConverter]::ToUInt16($pe,$header+4) -ne $(if ($target -eq 'x64') {0x8664} else {0x14c}) -or
                (($pe[$header+22] -band 32) -ne 0) -ne ($target -ne 'x86')) { throw "Wrong machine type or LAA: $id" }
            $inputs = [ordered]@{}
            $includes = (Get-Content -LiteralPath $deps -Raw | ConvertFrom-Json).Data.Includes
            foreach ($item in @($source) + $includes) {
                if ($item.StartsWith($root + '\',[StringComparison]::OrdinalIgnoreCase)) {
                    $inputs[[IO.Path]::GetRelativePath($root,$item)] = (Get-FileHash -LiteralPath $item).Hash
                    if ([IO.File]::GetLastWriteTimeUtc($item) -gt $buildStart) { throw "Input changed while compiling ${id}: $item" }
                }
            }
            $compiled.Add([ordered]@{name=$id; binary=$binary; sha256=(Get-FileHash -LiteralPath $exe).Hash; inputs=$inputs})
            if ($probe -eq 'dx9_receiver') { continue }
            $routes = if ($probe -eq 'dx9_transfer') { $Route } else { 'native' }
            foreach ($routeName in $routes) {
                $arguments = @()
                $required = @('^NATIVE_GPU ')
                $timeout = 45000
                switch ($probe) {
                    'dx9' { $required += @(' route=9 ', ' route=9Ex ', ' route=9On12 ') }
                    'dx10' {
                        $required += '^PASS NATIVE_GPU '
                        if ($Measure) {
                            $arguments = @('--measure')
                            $required += 'hot_issue_us_p95='
                            $timeout = 180000
                        }
                    }
                    'gl' { $required += 'pixels=exact orientation=top-left state=preserved reset=pass' }
                    'vulkan' {
                        $arguments = @('--vendor',$VulkanVendor.ToLowerInvariant())
                        foreach ($layout in 'attachment','read-only') {
                            $required += "^(NATIVE_GPU VulkanDepthMS layout=$layout D24S8 samples=4->1 .* repeat=2 verified_pixels=[1-9]|SKIP VulkanDepthMS layout=$layout reason=)"
                        }
                        $required += @('^NATIVE_GPU VulkanDepth sync=external target=R16 ', '^NATIVE_GPU VulkanDepth sync=local target=R32 ')
                        $required += @(' sync=external ',' sync=local ',$(if ($VulkanVendor -eq 'amd') {' vendor=1002 '} else {' vendor=10de '}))
                    }
                    'dx9_transfer' {
                        $arguments = @($routeName,$TransferWidth,$TransferFrames,$TransferHz)
                        if ($HoldPresent) { $arguments += '--hold-present' }
                        if ($BeforePresentUs) { $arguments += @('--before-present-us',$BeforePresentUs) }
                        $required = @("route=$routeName ", "held=$([int]$HoldPresent.IsPresent) ", 'verified=[1-9][0-9]* ', 'app=[1-9][0-9]* helper=[1-9][0-9]*')
                        $required += @("before_present_us=$BeforePresentUs ", 'next_ready=\d+ ', 'recovery_flushes=\d+ ')
                        if ($Scene) {
                            $arguments += '--scene'
                            $required += 'scene_pixels=[1-9][0-9]*'
                        }
                        $timeout = 180000
                    }
                }
                # Both arms use the same binary. Repeat counts complete ABBA blocks.
                $compare = $Dx9ABBA -and $probe -eq 'dx9_transfer'
                $iterations = if ($compare) { 4 * $Repeat } else { $Repeat }
                for ($trial = 1; $trial -le $iterations; $trial++) {
                    $label = "$id-$routeName-$trial"
                    $trialArguments = $arguments
                    $trialRequired = $required
                    if ($probe -eq 'dx9_transfer') {
                        $baseline = $Dx9Baseline -or ($compare -and ($trial % 4) -in 0,1)
                        if ($baseline) { $trialArguments += '--baseline' }
                        $trialRequired += "baseline=$([int]$baseline) "
                    }
                    $run = [ordered]@{name=$label; arguments=$trialArguments; status='Failed'; log="$label.stdout.log"; skipped=@()}
                    $runs.Add($run)
                    $lines = @(Invoke-TestProcess -Executable $exe -Directory $directory -Name $label -Arguments $trialArguments -TimeoutMilliseconds $timeout)
                    foreach ($pattern in $trialRequired) {
                        if (!($lines -match $pattern)) { throw "Missing evidence '$pattern' in $label." }
                    }
                    $run.skipped = @($lines -match '^SKIP ')
                    $run.status = if ($run.skipped.Count) { 'PassedWithSkips' } else { 'Passed' }
                    Write-Host "$label $($run.status)"
                }
            }
        }
    }
    $outcome = 'Passed'
} finally {
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
    try {
        $summary = if ($outcome -eq 'Passed' -and 'PassedWithSkips' -in $runs.status) { 'PassedWithSkips' } else { $outcome }
        [ordered]@{evidence='NATIVE_GPU'; outcome=$summary; runnerSha256=$runnerHash
            compiled=$compiled; runs=$runs; shaders=$shaderInputs} |
            ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $directory 'result.json') -Encoding utf8NoBOM
    } finally {
        Complete-TestOutput $directory -Outcome $outcome
        Write-Host "Native source evidence: $directory"
    }
}
