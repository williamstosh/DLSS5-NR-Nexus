# Call after Initialize-TestOutput so interrupted staging is owned by the fixture.
function Add-TestTrueHdrInput {
    param(
        [Parameter(Mandatory)][string]$Root,
        [Parameter(Mandatory)][string]$Directory,
        [ValidateSet('trueHdr','videoSuperResolution')][string]$Feature = 'trueHdr'
    )
    $versions = Get-Content (Join-Path $Root 'host/nvidia-vfg-lock.json') -Raw | ConvertFrom-Json
    $file = $versions.$Feature
    $path = Join-Path $Root ".local/temporal/nvidia-vfx-python-$($versions.wheel.version)/nvvfx/libs/$($file.dll)"
    $signature = Get-AuthenticodeSignature -LiteralPath $path
    if ($signature.Status -ne 'Valid' -or $signature.SignerCertificate.Subject -notmatch '^CN="?NVIDIA Corporation[ ,"]' -or
        (Get-FileHash -LiteralPath $path).Hash -ne $file.sha256) {
        throw "Unexpected signature or hash for $($file.dll)."
    }
    Add-TestReadOnlyInputLink -Directory $Directory -Source $path -Destination (Join-Path $Directory "NR-Nexus/$($file.dll)")
    return $file
}
