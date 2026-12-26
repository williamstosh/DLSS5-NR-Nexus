# DEV builds contain the workers and shaders. The wheel's five runtime DLLs
# live in the pinned dependency cache until packaging.
function Add-BridgeRuntimeInputs([System.Collections.IDictionary]$Paths) {
    $projectRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
    $lock = Get-Content -LiteralPath (Join-Path $projectRoot 'host/nvidia-vfg-lock.json') -Raw | ConvertFrom-Json
    $depot = Join-Path $projectRoot ".local/temporal/nvidia-vfx-python-$($lock.wheel.version)/nvvfx/libs"
    $prefix = 'NR-Nexus-Carrier/NR-Nexus/nvidia-vfg/nvvfx/libs/'
    $supplied = @($lock.runtime | Where-Object { $Paths.Contains($prefix + $_) })
    if ($supplied.Count -eq $lock.runtime.Count) { return }
    if ($supplied.Count) { throw 'An incomplete VFG runtime cannot be mixed with the dependency cache.' }
    foreach ($name in $lock.runtime) {
        if ([IO.Path]::GetFileName($name) -cne $name) { throw 'Invalid VFG dependency filename.' }
        $file = Join-Path $depot $name
        if (!(Test-Path -LiteralPath $file -PathType Leaf)) { throw "Missing VFG test input: $name" }
        $Paths[$prefix + $name] = $file
    }
}
