[CmdletBinding(DefaultParameterSetName = 'Driver')]
param(
    [string]$SourceRoot = (Split-Path $PSScriptRoot -Parent),
    [string]$OutputDirectory = (Join-Path (Split-Path $PSScriptRoot -Parent) ('tmp/tests/driver-game-settings-' + [guid]::NewGuid().ToString('N'))),
    [string]$VcVars64,
    [Parameter(ParameterSetName = 'Driver')][switch]$NativeWrite,
    [Parameter(ParameterSetName = 'Endpoints')][switch]$EndpointsOnly
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'test-support.ps1')

function Invoke-DriverSettingsCase {
    param([string]$Name, [string]$Source, [string]$ExeName, [string]$ObjectName, [string]$LogName,
          [string[]]$Arguments = @())
    $exe = Join-Path $OutputDirectory $ExeName
    $obj = Join-Path $OutputDirectory $ObjectName
    $log = Join-Path $OutputDirectory $LogName
    Register-TestCompilerOutput -Directory $OutputDirectory -ObjectPath $obj -ExecutablePath $exe
    & cl.exe /nologo /std:c++20 /EHsc /W4 /O2 /MT /utf-8 /DNOMINMAX /DWIN32_LEAN_AND_MEAN (Join-Path $SourceRoot $Source) "/Fo$obj" "/Fe$exe" *> $log
    if ($LASTEXITCODE) { throw "$Name test build failed: $log" }
    Invoke-TestProcess $exe $OutputDirectory $Name $Arguments
}

$OutputDirectory = Initialize-TestOutput $OutputDirectory
$outcome = 'Failed'
try {
    Initialize-TestBuild $VcVars64
    Invoke-DriverSettingsCase 'driver-endpoints' 'tests/cross_api/driver_endpoints.cpp' 'driver-endpoints.exe' 'endpoints.obj' 'endpoints-compile.log'
    if (!$EndpointsOnly) {
        # The native write fixture must never reuse an existing application association.
        $image = "driver-game-settings-" + [guid]::NewGuid().ToString("N") + ".exe"
        $arguments = @()
        if ($NativeWrite) { $arguments += 'native-write' }
        Invoke-DriverSettingsCase 'driver-settings' 'tests/driver_game_settings_tests.cpp' $image 'tests.obj' 'compile.log' $arguments
        Invoke-DriverSettingsCase 'streamline-driver-takeover' 'tests/streamline_driver_takeover_tests.cpp' 'streamline-driver-takeover-tests.exe' 'takeover-tests.obj' 'takeover-compile.log'
    }
    $outcome = 'Passed'
} finally {
    Complete-TestOutput $OutputDirectory -Outcome $outcome
}
