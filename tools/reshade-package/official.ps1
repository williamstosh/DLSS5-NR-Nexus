# Offline input for tests. No setup execution, downloads, or game deployment.
# ./tools/reshade-package/official.ps1 -SetupPath <local full Add-on installer> -Directory tmp/official-input
[CmdletBinding()]
param([Alias('SetupPath','OfficialSetupPath')][string]$LocalReShadeSetup,
      [Alias('Directory','OfficialInputDirectory')][string]$ExtractReShadeTo)

. (Join-Path $PSScriptRoot '../project-paths.ps1')

function Get-OfficialReShadeLock {
    $path = Join-Path $PSScriptRoot '../../host/reshade-official.lock.json'
    $data = Get-Content -LiteralPath $path -Raw -ErrorAction Stop | ConvertFrom-Json -AsHashtable
    if ($data.schema -cne 'nr-nexus-reshade-official/1' -or $data.edition -cne 'full-addon' -or
        ($data.files.Keys | Sort-Object | Join-String -Separator ',') -cne 'ReShade32.dll,ReShade32.json,ReShade64.dll,ReShade64.json') {
        throw 'Unexpected official ReShade input lock.'
    }
    $data.lockSha256 = (Get-FileHash -LiteralPath $path -ErrorAction Stop).Hash
    return $data
}

function Test-OfficialReShadeLayout([string]$Directory) {
    foreach ($name in 'ReShade32.dll','ReShade64.dll','ReShade32.json','ReShade64.json') {
        if (Test-Path -LiteralPath (Join-Path $Directory $name)) { return $true }
    }
    return $false
}

function Get-OfficialReShadeInput {
    param([Parameter(Mandatory)][string]$Directory)
    $project = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
    $base = Resolve-NexusProjectPath -Root $project -Path $Directory
    if ([IO.Path]::GetRelativePath($project,$base) -notmatch '^(\.local|tmp|artifacts|build)[\\/]') {
        throw 'Use a project test input directory for official ReShade.'
    }
    foreach ($name in 'stage','stage32','SOURCE.json') {
        if (Test-Path -LiteralPath (Join-Path $base $name)) { throw 'Mixed official and source-built ReShade layout.' }
    }
    $lock = Get-OfficialReShadeLock
    $images = [ordered]@{}
    foreach ($bits in 32,64) {
        $dll = "ReShade$bits.dll"
        $manifest = "ReShade$bits.json"
        foreach ($name in $dll,$manifest) {
            $path = Resolve-NexusProjectPath -Root $project -Path (Join-Path $base $name)
            if (![IO.File]::Exists($path) -or [IO.FileInfo]::new($path).Length -ne $lock.files[$name].bytes -or
                (Get-FileHash -LiteralPath $path -ErrorAction Stop).Hash -cne $lock.files[$name].sha256) {
                throw "Missing or modified official ReShade input: $name"
            }
        }
        $path = Join-Path $base $dll
        $version = [Diagnostics.FileVersionInfo]::GetVersionInfo($path)
        $arch = if ($bits -eq 32) { 'x86' } else { 'x64' }
        $machine = if ($bits -eq 32) { 'I386' } else { 'Amd64' }
        $pe = [Reflection.PortableExecutable.PEReader]::new([IO.File]::OpenRead($path))
        try {
            if (!$pe.PEHeaders.IsDll -or $pe.PEHeaders.CoffHeader.Machine.ToString() -cne $machine -or
                $version.FileVersion -cne $lock.files[$dll].fileVersion -or $version.ProductVersion -cne $lock.version) {
                throw "Unexpected official ReShade PE or version: $dll"
            }
        } finally { $pe.Dispose() }
        $layer = (Get-Content -Raw -LiteralPath (Join-Path $base $manifest) | ConvertFrom-Json).layer
        if ($layer.type -cne 'GLOBAL' -or $layer.name -cne 'VK_LAYER_reshade' -or $layer.library_path -cne ".\$dll") {
            throw "Incorrect official ReShade Vulkan layer: $manifest"
        }
        $images[$arch] = [ordered]@{
            schema=$lock.schema; edition=$lock.edition; architecture=$arch; fileVersion=$version.FileVersion
            dll=$dll; dllSha256=$lock.files[$dll].sha256; manifest=$manifest; manifestSha256=$lock.files[$manifest].sha256
            lockSha256=$lock.lockSha256
        }
    }
    return $images
}

function Assert-TestReShadeHost {
    param([Parameter(Mandatory)]$Receipt, [switch]$RequireBridge)
    if ($Receipt.schema -cne 'nr-nexus-reshade-official/1') {
        Assert-BridgeReShadeRules -Receipt $Receipt -RequireBridge:$RequireBridge
        return
    }
    $directoryPath = [IO.Path]::GetDirectoryName($Receipt.path)
    $images = Get-OfficialReShadeInput $directoryPath
    $expected = $images[$Receipt.architecture]
    if (!$expected -or (Join-Path $directoryPath $expected.dll) -ine $Receipt.path) {
        throw 'Incorrect official ReShade test host path or architecture.'
    }
    foreach ($field in $expected.Keys) {
        if ($expected[$field] -ine $Receipt.$field) { throw "Incorrect official ReShade host field: $field" }
    }
}

function Assert-OfficialReShadeLoad {
    param([Parameter(Mandatory)]$Receipt, [Parameter(Mandatory)][string]$Log,
          [Parameter(Mandatory)][string]$DllPath, [Parameter(Mandatory)][string]$ExecutablePath)
    $bits = if ($Receipt.architecture -ceq 'x86') { 32 } else { 64 }
    $image = [IO.Path]::GetFullPath($DllPath)
    $expected = "ReShade version '$($Receipt.fileVersion)' ($bits-bit) loaded from '$image' into '$ExecutablePath'"
    if (!$Log.Contains($expected,[StringComparison]::OrdinalIgnoreCase) -or
        (Get-FileHash -LiteralPath $image -ErrorAction Stop).Hash -ine $Receipt.dllSha256) {
        throw "Official ReShade load mismatch for $ExecutablePath."
    }
}

function Expand-OfficialReShadeTestInput {
    param([Parameter(Mandatory)][string]$SetupPath, [Parameter(Mandatory)][string]$Directory)
    $lock = Get-OfficialReShadeLock
    $project = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
    $target = Resolve-NexusProjectPath -Root $project -Path $Directory
    if ([IO.Path]::GetRelativePath($project,$target) -notmatch '^tmp[\\/]' -or (Test-Path -LiteralPath $target)) {
        throw 'Select an unused test input directory under tmp/.'
    }
    $file = Get-Item -LiteralPath $SetupPath -ErrorAction Stop
    if ($file.Length -ne $lock.setup.bytes) { throw 'Unexpected full Add-on setup length.' }
    $bytes = [IO.File]::ReadAllBytes($file.FullName)
    if ([Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($bytes)) -cne $lock.setup.sha256) {
        throw 'Official full Add-on setup hash mismatch.'
    }
    # The installer contains other signatures before the real ZIP. Use the
    # authenticated offset for this exact installer, never scan for a PK header.
    $offset = $lock.setup.zipOffset
    $stream = [IO.MemoryStream]::new($bytes,$offset,($bytes.Length - $offset),$false)
    $zip = [IO.Compression.ZipArchive]::new($stream,[IO.Compression.ZipArchiveMode]::Read)
    try {
        foreach ($name in $lock.files.Keys) {
            $entry = $zip.GetEntry($name)
            if (!$entry -or $entry.Length -ne $lock.files[$name].bytes) { throw "Wrong embedded member: $name" }
            $reader = $entry.Open()
            try { $hash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($reader)) }
            finally { $reader.Dispose() }
            if ($hash -cne $lock.files[$name].sha256) { throw "Modified embedded member: $name" }
        }
        [void][IO.Directory]::CreateDirectory($target)
        foreach ($name in $lock.files.Keys) {
            [IO.Compression.ZipFileExtensions]::ExtractToFile($zip.GetEntry($name),(Join-Path $target $name),$false)
        }
    } finally { $zip.Dispose() }
    return Get-OfficialReShadeInput -Directory $target
}

if ($MyInvocation.InvocationName -ne '.') {
    $ErrorActionPreference = 'Stop'
    if (!$LocalReShadeSetup -or !$ExtractReShadeTo) { throw 'Supply -SetupPath and -Directory.' }
    Expand-OfficialReShadeTestInput -SetupPath $LocalReShadeSetup -Directory $ExtractReShadeTo
}
