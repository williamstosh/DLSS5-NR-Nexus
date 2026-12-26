# Windowless, native D3D10.1 shader creation. Add -ReproduceStock explicitly
# to exercise the known stack overflow in a separate child of each bitness.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$ReShadeDirectory,
    [ValidateNotNullOrEmpty()][ValidateSet('x86','x64')][string[]]$Architecture = @('x86','x64'),
    [switch]$ReproduceStock,
    [string]$OutputDirectory = (Join-Path $PSScriptRoot "../../tmp/cross-api/dx10-compiler/$([guid]::NewGuid().ToString('N'))")
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot '../test-support.ps1')
. (Join-Path $PSScriptRoot '../../tools/reshade-package/official.ps1')
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
$official = Get-OfficialReShadeInput $ReShadeDirectory
$vswhere = Join-Path ([Environment]::GetEnvironmentVariable('ProgramFiles(x86)')) 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs -or $LASTEXITCODE) { throw 'Missing x86/x64 C++ toolchain.' }
$saved = @{}
foreach ($name in 'PATH','INCLUDE','LIB','LIBPATH','WindowsSdkDir','WindowsSDKVersion','VCToolsInstallDir','TEMP','TMP','TMPDIR') {
    $saved[$name] = [Environment]::GetEnvironmentVariable($name)
}
$source = Join-Path $PSScriptRoot 'dx10_compiler.cpp'
$modes = @('native','d3d10_first','proxy','proxy_overlay')
if ($ReproduceStock) { $modes += 'stock' }
$outcome = 'Failed'
$directory = Initialize-TestOutput $OutputDirectory
$runs = [Collections.Generic.List[object]]::new()
$generated = [Collections.Generic.List[string]]::new()
$proxies = @()
Write-Host $directory
try {
    foreach ($arch in ($Architecture.ToLowerInvariant() | Select-Object -Unique)) {
        $base = Join-Path $directory "bridge/Release/DX10/$arch/dxgi"
        Register-TestCompilerOutput $directory "$base.obj" "$base.dll"
        Register-TestDisposable $directory "$base.res"
        $generated.Add((Join-Path $directory "Release/bridge/DX10/$arch/nexus-dx10.dll"))
    }
    $proxies = @(& (Join-Path $root 'tools/build-bridge-dx10.ps1') -BuildDirectory $directory -Architecture $Architecture)
    foreach ($arch in ($Architecture.ToLowerInvariant() | Select-Object -Unique)) {
        foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
        $env:TEMP = $env:TMP = $env:TMPDIR = $directory
        $vcvars = if ($arch -eq 'x64') { 'vcvars64.bat' } else { 'vcvarsamd64_x86.bat' }
        Initialize-TestBuild (Join-Path $vs "VC/Auxiliary/Build/$vcvars")
        $exe = Join-Path $directory "compiler-$arch.exe"
        $obj = Join-Path $directory "compiler-$arch.obj"
        Register-TestCompilerOutput $directory $obj $exe
        $generated.Add($exe)
        & cl.exe /nologo /std:c++20 /W4 /WX /EHsc /MT /O2 /utf-8 /DNOMINMAX "/Fo$obj" "/Fe$exe" $source /link /incremental:no
        if ($LASTEXITCODE) { throw "Compile failed for $arch." }
        $hostDll = [IO.Path]::GetFullPath((Join-Path $ReShadeDirectory $official[$arch].dll), $root)
        $hash = (Get-FileHash -LiteralPath $exe).Hash
        foreach ($mode in $modes) {
            $work = Join-Path $directory "$arch-$mode"
            [void][IO.Directory]::CreateDirectory($work)
            $fixture = Join-Path $work 'compiler.exe'
            Add-TestReadOnlyInputLink $directory $exe $fixture
            if ($mode -ne 'native') {
                Add-TestReadOnlyInputLink $directory $hostDll (Join-Path $work 'dxgi.dll')
                $ini = @('[GENERAL]','NoReloadOnInit=1')
                if ($mode -like 'proxy*') {
                    $dll = Join-Path $directory "Release/bridge/DX10/$arch/nexus-dx10.dll"
                    Add-TestReadOnlyInputLink $directory $dll (Join-Path $work 'nexus-dx10.dll')
                    $ini += @('[PROXY]','EnableProxyLibrary=1','ProxyLibrary=nexus-dx10.dll')
                }
                $ini | Set-Content -LiteralPath (Join-Path $work 'ReShade.ini') -Encoding ascii
            }
            $result = [ordered]@{architecture=$arch;mode=$mode;exeSha256=$hash;status='Failed';exitCode=$null}
            $runs.Add($result)
            try {
                # ReShade 6.9.1 switches from DLL notifications to LoadLibrary
                # callbacks on a non-empty overlay id. Only the child sees it.
                $environment = @{SteamOverlayGameId = if ($mode -eq 'proxy_overlay') { '0' } else { $null }}
                Invoke-TestProcess $fixture $work $mode @($mode) -TimeoutMilliseconds 18000 -Environment $environment -DeferFailureCleanup | Write-Host
                $result.exitCode = 0
                if ($mode -like 'proxy*') {
                    $log = Get-Content -LiteralPath (Join-Path $work 'ReShade.log') -Raw
                    $first = $log.IndexOf("Installing delayed hooks for 'd3d10.dll'")
                    $second = $log.IndexOf("Installing delayed hooks for 'd3d10_1.dll'")
                    if ($first -lt 0 -or $second -le $first -or !$log.Contains('Redirecting D3D10CreateDevice1(')) {
                        throw "ReShade did not intercept both runtimes in order for $arch-$mode."
                    }
                }
                $result.status = 'Passed'
            } catch {
                $stdout = Join-Path $work "$mode.stdout.log"
                if ($mode -ne 'stock' -or $_.Exception.Message -cne 'Test failed: stock exit=-1073741571' -or
                    !(Test-Path -LiteralPath $stdout) -or (Get-Content -LiteralPath $stdout -Tail 1) -cne 'compiling=ps_4_0') { throw }
                $result.exitCode = -1073741571
                $result.status = 'StackOverflowReproduced'
            }
        }
    }
    $outcome = 'Passed'
} finally {
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
    try {
        # The test inputs are hard links. Retire them before their source files.
        foreach ($path in $generated) { Register-TestDisposable $directory $path }
        $inputs = @($source,$PSCommandPath) + @('bridge/dx10_host/dxgi.cpp','bridge/dx10_host/dxgi.def',
            'bridge/dx10_host/version.rc','tools/build-bridge-dx10.ps1' | ForEach-Object { Join-Path $root $_ })
        [ordered]@{inputs=(Get-FileHash -LiteralPath $inputs | Select-Object Path,Hash)
            official=$official;proxies=$proxies;runs=$runs} | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $directory 'results.json')
    } finally { Complete-TestOutput $directory -Outcome $outcome }
}
