#Requires -Version 7.0
[CmdletBinding()]
param([string]$VcVars64)
$ErrorActionPreference = 'Stop'
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
if ([IO.Path]::GetPathRoot($root) -ine 'D:\') { throw 'Build native frame sampler from D:.' }
. (Join-Path $root 'tools/project-paths.ps1')
. (Join-Path $root 'tests/test-support.ps1')
$target = Resolve-NexusProjectPath -Root $root -Path '.local/game-test/native-frame-sequence.exe'
$work = Initialize-TestOutput (Join-Path $root ('tmp/native-frame-sequence-build-' + [guid]::NewGuid().ToString('N')))
$environment = @{}
foreach ($name in @('TEMP','TMP','TMPDIR','PATH','INCLUDE','LIB','LIBPATH','WindowsSdkDir','WindowsSDKVersion','VCToolsInstallDir')) {
    $environment[$name] = [Environment]::GetEnvironmentVariable($name,'Process')
}
$outcome = 'Failed'
Push-Location -LiteralPath $work
try {
    $env:TEMP = $env:TMP = $env:TMPDIR = $work
    Initialize-TestBuild -VcVars64 $VcVars64
    $source = Join-Path $PSScriptRoot 'native-frame-sequence.cpp'
    $obj = Join-Path $work 'native-frame-sequence.obj'
    $exe = Join-Path $work 'native-frame-sequence.exe'
    Register-TestCompilerOutput -Directory $work -ObjectPath $obj -ExecutablePath $exe
    Register-TestDisposable -Directory $work -Path $exe -Kind 'compiler-intermediate'
    & cl.exe /nologo /std:c++20 /EHsc /W4 /O2 /MT /utf-8 $source "/Fo$obj" "/Fe$exe" /link /INCREMENTAL:NO d3d11.lib dxgi.lib dxguid.lib user32.lib *> (Join-Path $work 'build.log')
    if ($LASTEXITCODE) { Get-Content (Join-Path $work 'build.log'); throw 'Native sampler compilation failed' }
    & $exe --cpu-check *> (Join-Path $work 'cpu-check.log')
    if ($LASTEXITCODE) { Get-Content (Join-Path $work 'cpu-check.log'); throw 'Native sampler CPU check failed' }
    $receipt = [ordered]@{ schema='nexus-native-sampler-build/1'; source_sha256=(Get-FileHash $source).Hash.ToLowerInvariant()
        exe_sha256=(Get-FileHash $exe).Hash.ToLowerInvariant(); cpu_check='passed'; width=3840; height=2160; max_frames=37 }
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($target))
    [IO.File]::Move($exe,$target,$true)
    $receipt | ConvertTo-Json | Set-Content -LiteralPath ([IO.Path]::ChangeExtension($target,'.json')) -Encoding utf8
    $outcome='Passed'
    $receipt | ConvertTo-Json
} finally {
    Pop-Location
    foreach ($name in $environment.Keys) { [Environment]::SetEnvironmentVariable($name,$environment[$name],'Process') }
    Complete-TestOutput -Directory $work -Outcome $outcome
}
