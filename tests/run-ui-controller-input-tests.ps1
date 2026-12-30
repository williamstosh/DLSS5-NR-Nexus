[CmdletBinding()]
param(
    [string]$SourceRoot = (Split-Path $PSScriptRoot -Parent),
    [string]$HostRoot = (Join-Path $SourceRoot '.local/renodx'),
    [string]$OutputDirectory,
    [string]$VcVars64,
    [string]$DetoursLibrary,
    [ValidateSet('Auto','Off','On')][string]$DevControlMode = 'Auto',
    [switch]$BuildOnly
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$SourceRoot = [IO.Path]::GetFullPath($SourceRoot)
$HostRoot = [IO.Path]::GetFullPath($HostRoot)
$support = Join-Path $SourceRoot 'tests/test-support.ps1'
. $support
if (!$OutputDirectory) { $OutputDirectory = Join-Path $SourceRoot ('tmp/controller-input/' + [guid]::NewGuid().ToString('N')) }
$OutputDirectory = Initialize-TestOutput $OutputDirectory
$result = [ordered]@{suite='ui-controller-input';build='failed';run='not_run';evidence='NATIVE_WIN32_DETOURS+MOCK_INPUT'}
$outcome = 'Failed'
$previousTemp = @{TEMP=$env:TEMP;TMP=$env:TMP;TMPDIR=$env:TMPDIR}
try {
    $env:TEMP = $env:TMP = $env:TMPDIR = $OutputDirectory
    Initialize-TestBuild $VcVars64
    $compiler = (Get-Command cl.exe -CommandType Application).Path
    $explicit = $DevControlMode -ne 'Auto'
    if ($explicit) {
        if ($env:CL -match 'NR_NEXUS_DEV_CONTROL\b' -or $env:_CL_ -match 'NR_NEXUS_DEV_CONTROL\b') {
            throw 'Explicit controller DEV mode conflicts with CL or _CL_.'
        }
        . (Join-Path $SourceRoot 'tools/check-release-experiment-parity.ps1') -SourceRoot $SourceRoot
        $context = Get-ReleaseParityBuildContext -SourceRoot $SourceRoot -HostRoot $HostRoot
    }
    if (!$DetoursLibrary) { $DetoursLibrary = Join-Path $HostRoot 'external/Detours/lib.X64/detours.lib' }
    $DetoursLibrary = (Resolve-Path -LiteralPath $DetoursLibrary).Path
    $common = @('/nologo','/std:c++20','/EHsc','/W3','/O2','/MT','/utf-8','/DNOMINMAX','/DWIN32_LEAN_AND_MEAN')
    $includes = @("/I$SourceRoot","/I$HostRoot/src","/I$HostRoot/src/addons/dlss5",
        "/I$HostRoot/external/Detours/src","/I$HostRoot/external/reshade","/I$HostRoot/external/reshade/include")
    $definition = Join-Path $PSScriptRoot 'ui_controller_input_mock.def'
    $controller = Join-Path $SourceRoot 'ui/controller.hpp'
    $targets = @(
        @{name='mock';prefix='mock-';source='ui_controller_input_mock.cpp';binary='xinput1_3.dll'
          compile=@('/LD');link=@("/DEF:$definition");extra=@($definition)},
        @{name='adapter';prefix='';source='ui_controller_input_adapter.cpp';binary='addon_probe.dll'
          compile=@('/LD') + $includes;link=@($DetoursLibrary);extra=@($controller,$DetoursLibrary)},
        @{name='caller';prefix='harness-';source='ui_controller_input_tests.cpp';binary='controller_input_tests.exe'
          compile=@();link=@();extra=@()}
    )
    if ($DevControlMode -eq 'Off') { $targets[1].compile += '/UNR_NEXUS_DEV_CONTROL' }
    if ($DevControlMode -eq 'On') { $targets[1].compile += '/DNR_NEXUS_DEV_CONTROL' }
    $knownInputs = @($PSCommandPath,$support,$controller,$definition,$DetoursLibrary) +
        @($targets | ForEach-Object { Join-Path $PSScriptRoot $_.source })
    $initial = @($knownInputs | Sort-Object -Unique | ForEach-Object { @{path=$_;sha256=(Get-FileHash -LiteralPath $_).Hash} })
    Push-Location -LiteralPath $OutputDirectory
    try {
        $allInputs = @()
        foreach ($target in $targets) {
            $source = Join-Path $PSScriptRoot $target.source
            $prefix = $target.prefix
            $path = Join-Path $OutputDirectory $target.binary
            $object = Join-Path $OutputDirectory ([IO.Path]::ChangeExtension($target.binary,'.obj'))
            $dependencies = "$OutputDirectory/${prefix}dependencies.json"
            $argumentsPath = "$OutputDirectory/${prefix}arguments.json"
            $inputsPath = "$OutputDirectory/${prefix}inputs.json"
            $arguments = $common + $target.compile + @($source,"/Fo$object","/Fe$path",
                '/sourceDependencies',$dependencies,'/link','/INCREMENTAL:NO','/OPT:NOICF') + $target.link
            $arguments | ConvertTo-Json | Set-Content -LiteralPath $argumentsPath -Encoding utf8
            Register-TestCompilerOutput $OutputDirectory -ObjectPath $object -ExecutablePath $path
            $log = Join-Path $OutputDirectory "$($target.name).compile.log"
            & $compiler @arguments *> $log
            if ($LASTEXITCODE -ne 0) { Get-Content -LiteralPath $log -Tail 45; throw "Compile failed: $($target.name)" }
            $closure = (Get-Content -LiteralPath $dependencies -Raw | ConvertFrom-Json).Data
            $inputs = @((@($PSCommandPath,$support) + $target.extra + @($closure.Source) + @($closure.Includes)) |
                Sort-Object -Unique | ForEach-Object { [ordered]@{path=$_;sha256=(Get-FileHash -LiteralPath $_).Hash} })
            $inputs | ConvertTo-Json | Set-Content -LiteralPath $inputsPath -Encoding utf8
            $allInputs += $inputs
            $target.identity = [ordered]@{executable=$target.binary;sha256=(Get-FileHash -LiteralPath $path).Hash
                inputsSha256=(Get-FileHash -LiteralPath $inputsPath).Hash; argumentsSha256=(Get-FileHash -LiteralPath $argumentsPath).Hash
                dependenciesSha256=(Get-FileHash -LiteralPath $dependencies).Hash}
        }
        $result.build = 'passed'
        if ($explicit) {
            $adapter = $targets[1].identity
            $result['buildIdentity'] = [ordered]@{mode=$DevControlMode;source=$context;compiler=$compiler
                compilerSha256=(Get-FileHash -LiteralPath $compiler).Hash;compilerEnvironment=@{CL=$env:CL;_CL_=$env:_CL_}
                argumentsSha256=$adapter.argumentsSha256;inputsSha256=$adapter.inputsSha256
                dependenciesSha256=$adapter.dependenciesSha256;executable=$adapter.executable;executableSha256=$adapter.sha256
                softwareOnly=$true;cases=@('test');harness=$targets[2].identity;mock=$targets[0].identity}
        }
        if (!$BuildOnly) {
            $result.run = 'failed'
            Invoke-TestProcess (Join-Path $OutputDirectory $targets[2].binary) $OutputDirectory 'test' -TimeoutMilliseconds 20000 -DeferFailureCleanup
            if ($explicit) {
                $dev = [int]($DevControlMode -eq 'On')
                $receipt = "PASS case=ui-controller-input evidence=NATIVE_WIN32_DETOURS+MOCK_INPUT dev=$dev"
                if (@(Get-Content -LiteralPath (Join-Path $OutputDirectory 'test.stdout.log') | Where-Object { $_ -ceq $receipt }).Count -ne 1) {
                    throw 'Missing compiled controller fixture receipt.'
                }
            }
            $result.run = 'passed'
        }
        foreach ($input in @($initial) + @($allInputs)) {
            if ((Get-FileHash -LiteralPath $input.path).Hash -cne $input.sha256) { throw "Input changed: $($input.path)" }
        }
        $outcome = 'Passed'
    } finally { Pop-Location }
} finally {
    $result | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath (Join-Path $OutputDirectory 'result.json') -Encoding utf8
    Complete-TestOutput $OutputDirectory -Outcome $outcome
    foreach ($name in $previousTemp.Keys) { [Environment]::SetEnvironmentVariable($name,$previousTemp[$name],'Process') }
}
