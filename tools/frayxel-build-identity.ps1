# Frayxel is built from locked MIT sources, not from one machine's PE digest.
# Keep the receipt beside the build candidate, outside the deployed game files.
function Get-FrayxelBuildInputs([string]$Root) {
    $lockPath = Join-Path $Root 'host/frayxel-source-lock.json'
    $lock = Get-Content -LiteralPath $lockPath -Raw | ConvertFrom-Json
    $patchHash = (Get-FileHash -LiteralPath (Join-Path $Root 'host/frayxel-device-identity.patch')).Hash
    if ($patchHash -ine $lock.patchSha256) { throw 'Frayxel source patch differs from the lock.' }
    $hudPatchHash = (Get-FileHash -LiteralPath (Join-Path $Root 'host/frayxel-hud-protection.patch')).Hash
    if ($hudPatchHash -ine $lock.hudPatchSha256) { throw 'Frayxel HUD patch differs from the lock.' }
    [ordered]@{
        schema = 'nexus-frayxel-build/1'
        version = $lock.sdkVersion
        revision = $lock.sourceCommit
        variant = $lock.variant
        sourceLockSha256 = (Get-FileHash -LiteralPath $lockPath).Hash
        patchSha256 = $patchHash
        hudPatchSha256 = $hudPatchHash
        buildRecipeSha256 = (Get-FileHash -LiteralPath (Join-Path $Root 'tools/build-frayxel-source.ps1')).Hash
    }
}

function Read-FrayxelBuildIdentity([string]$Root, [string]$Dll, [string]$Receipt) {
    if (!(Test-Path -LiteralPath $Receipt -PathType Leaf)) { throw 'Missing Frayxel source-build receipt.' }
    $identity = Get-Content -LiteralPath $Receipt -Raw | ConvertFrom-Json
    $verified = Get-FrayxelBuildInputs $Root
    foreach ($item in $verified.GetEnumerator()) {
        if ($identity.($item.Key) -cne $item.Value) { throw "Frayxel build receipt differs from the locked source: $($item.Key)." }
    }
    if (!(Test-Path -LiteralPath $Dll -PathType Leaf) -or $identity.sha256 -cnotmatch '^[A-F0-9]{64}$' -or
        (Get-FileHash -LiteralPath $Dll).Hash -cne $identity.sha256) {
        throw 'Frayxel distribution input differs from its verified source build.'
    }
    foreach ($field in @('shaderBundleSha256')) {
        if ($identity.$field -cnotmatch '^[A-F0-9]{64}$') { throw "Missing Frayxel source build identity: $field." }
        $verified[$field] = $identity.$field
    }
    $verified.sha256 = $identity.sha256
    return [pscustomobject]$verified
}
