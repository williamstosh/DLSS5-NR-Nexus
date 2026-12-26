[CmdletBinding()]
param(
    [string]$OutputDirectory = (Join-Path $PSScriptRoot "../../tmp/cross-api/depth-observer-dx10/$([guid]::NewGuid().ToString('N'))"),
    [string]$RenodxRoot = (Join-Path $PSScriptRoot '../../.local/renodx'),
    [switch]$DevControl
)

$ErrorActionPreference = 'Stop'
$singleMode = $PSBoundParameters.ContainsKey('DevControl')
$modes = if ($singleMode) { [bool]$DevControl } else { $false, $true }
. (Join-Path $PSScriptRoot '../test-support.ps1')
$sdk = (Resolve-Path -LiteralPath (Join-Path $RenodxRoot 'external/reshade/include')).Path
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs -or $LASTEXITCODE) { throw 'Missing x86/x64 C++ toolchain.' }
$saved = @{}
foreach ($name in 'PATH','INCLUDE','LIB','LIBPATH','WindowsSdkDir','WindowsSDKVersion','VCToolsInstallDir','TEMP','TMP','TMPDIR') {
    $saved[$name] = [Environment]::GetEnvironmentVariable($name)
}
$outcome = 'Failed'
$output = Initialize-TestOutput $OutputDirectory
try {
    foreach ($arch in 'x86','x64') {
        foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name,$saved[$name],'Process') }
        $env:TEMP = $env:TMP = $env:TMPDIR = $output
        $vcvars = if ($arch -eq 'x64') { 'vcvars64.bat' } else { 'vcvarsamd64_x86.bat' }
        Initialize-TestBuild (Join-Path $vs "VC/Auxiliary/Build/$vcvars")
        foreach ($dev in $modes) {
            $variant = if ($singleMode -or $dev) { $arch } else { "$arch-release" }
            $exe = Join-Path $output "depth-observer-dx10-$variant.exe"
            $obj = Join-Path $output "depth-observer-dx10-$variant.obj"
            Register-TestCompilerOutput $output $obj $exe
            Register-TestDisposable $output $exe 'fixture'
            Register-TestFixtureExecutable $output $exe
            $flags = @('/nologo','/std:c++20','/EHsc','/permissive-','/W4','/WX','/utf-8','/O2','/MT','/DNDEBUG',
                '/Zc:__cplusplus','/DUNICODE','/D_UNICODE','/DNOMINMAX','/external:W0',"/external:I$sdk",
                '/sourceDependencies',"$output/$variant-dependencies.json")
            if ($dev) { $flags += '/DNR_NEXUS_DEV_CONTROL' }
            & cl.exe @flags (Join-Path $PSScriptRoot 'depth_observer_dx10.cpp') "/Fo$obj" "/Fe$exe" /link /INCREMENTAL:NO
            if ($LASTEXITCODE) { throw "Depth10 observer compilation failed for $variant." }
            $inputs = (Get-Content -LiteralPath "$output/$variant-dependencies.json" -Raw | ConvertFrom-Json).Data.Includes
            if (!($inputs -match '[\\/]depth_source_dx10\.hpp$') -or
                [bool]($inputs -match '[\\/]dev_depth_dx10\.hpp$') -ne $dev) {
                throw "Depth10 observer source or diagnostics mismatch for $variant."
            }
            Invoke-TestProcess $exe $output $variant -TimeoutMilliseconds 5000 -DeferFailureCleanup
        }
    }
    $outcome = 'Passed'
} finally {
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name,$saved[$name],'Process') }
    Complete-TestOutput $output -Outcome $outcome
}
