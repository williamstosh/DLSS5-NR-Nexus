#Requires -Version 7.0
[CmdletBinding()]
param(
    [string]$ToolRoot = '.local/shader-tools',
    [string]$OutputDirectory = "tmp/vfg-portable-$([guid]::NewGuid().ToString('N'))",
    [string]$SourceDirectory,
    [string]$OrtRoot = '.local/temporal/onnxruntime-directml-1.24.4',
    [string]$DmlRoot = '.local/temporal/directml-1.15.4'
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
. (Join-Path $root 'tools/project-paths.ps1')
$out = Resolve-NexusProjectPath -Root $root -Path $OutputDirectory
$tool = Resolve-NexusProjectPath -Root $root -Path $ToolRoot
$ort = Resolve-NexusProjectPath -Root $root -Path $OrtRoot
$dml = Resolve-NexusProjectPath -Root $root -Path $DmlRoot
if ($SourceDirectory) { $SourceDirectory = Resolve-NexusProjectPath -Root $root -Path $SourceDirectory }
$lock = Get-Content -Raw -LiteralPath (Join-Path $PSScriptRoot 'source-lock.json') | ConvertFrom-Json
if ($lock.repository -cne 'https://github.com/Likely7/Veyra-NRVideo' -or $lock.revision -notmatch '^[a-f0-9]{40}$') {
    throw 'Invalid Veyra pin.'
}
$dxc = Join-Path $tool 'dxc.exe'
foreach ($f in @($dxc, (Join-Path $ort 'build/native/include/onnxruntime_c_api.h'), (Join-Path $dml 'include/DirectML.h'))) {
    if (!(Test-Path -LiteralPath $f -PathType Leaf)) { throw "Missing build dependency: $f" }
}
$vswhere = Join-Path ([Environment]::GetEnvironmentVariable('ProgramFiles(x86)')) 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -version '[17.0,18.0)' -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if ($LASTEXITCODE -ne 0 -or !$vs) { throw 'Visual Studio 2022 C++ build tools required.' }
$cmake = Join-Path $vs 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe'
$work = Join-Path $out 'build'
$src = Join-Path $out 'source/veyra'
$deliver = Join-Path $out 'payload'
$temp = Join-Path $out 'temp'
$shaders = Join-Path $deliver 'shaders'
foreach ($p in @($work,$src,$deliver,$temp,$shaders)) { [void][IO.Directory]::CreateDirectory($p) }
$previous = @($env:TEMP,$env:TMP,$env:TMPDIR)
Push-Location -LiteralPath $out
try {
    $env:TEMP = $env:TMP = $env:TMPDIR = $temp
    if ((Get-Location).Path -ne $out -or $env:TEMP -ne $temp -or $env:TMP -ne $temp -or $env:TMPDIR -ne $temp) {
        throw 'Unexpected build and temporary paths.'
    }
    foreach ($file in $lock.files) {
        if ($file.path -notmatch '^[a-zA-Z0-9_./-]+$' -or $file.path.Split('/') -contains '..') { throw 'Invalid source path.' }
        $dest = Join-Path $src $file.path
        [void][IO.Directory]::CreateDirectory((Split-Path -Parent $dest))
        if ($SourceDirectory) {
            Copy-Item -LiteralPath (Join-Path $SourceDirectory $file.path) -Destination $dest -Force
        } elseif (!(Test-Path -LiteralPath $dest -PathType Leaf)) {
            Invoke-WebRequest -Uri "https://raw.githubusercontent.com/Likely7/Veyra-NRVideo/$($lock.revision)/$($file.path)" -OutFile $dest
        }
        if ((Get-FileHash -LiteralPath $dest).Hash -ine $file.sha256) { throw "Source hash mismatch: $($file.path)" }
        $gitBlob = & git hash-object --no-filters $dest
        if ($LASTEXITCODE -ne 0 -or $gitBlob -cne $file.gitBlob) { throw "Source blob mismatch: $($file.path)" }
    }
    # Apply the small, GPL source-level adapter admission change only to a
    # generated build input. The exact pinned source stays unchanged in source/.
    $patchPath = Join-Path $PSScriptRoot 'intel-admission.patch'
    $patchInput = Join-Path $temp 'intel-admission'
    $backendRelative = 'src/pipeline/VfgAmdDmlBackend.cpp'
    $patchTarget = Join-Path $patchInput $backendRelative
    [void][IO.Directory]::CreateDirectory((Split-Path -Parent $patchTarget))
    Copy-Item -LiteralPath (Join-Path $src $backendRelative) -Destination $patchTarget -Force
    $patchDirectory = [IO.Path]::GetRelativePath($root, $patchInput).Replace('\','/')
    & git -C $root apply --no-index "--directory=$patchDirectory" $patchPath
    if ($LASTEXITCODE -ne 0) { throw 'VFG Intel adapter source patch failed.' }
    $patchedBackend = Join-Path $work 'veyra-patched/VfgAmdDmlBackend.cpp'
    [void][IO.Directory]::CreateDirectory((Split-Path -Parent $patchedBackend))
    if (!(Test-Path -LiteralPath $patchedBackend -PathType Leaf) -or
        (Get-FileHash -LiteralPath $patchedBackend).Hash -cne (Get-FileHash -LiteralPath $patchTarget).Hash) {
        Copy-Item -LiteralPath $patchTarget -Destination $patchedBackend -Force
    }
    # Preserve the exact upstream source and adapter patch/build scripts under GPLv3.
    $adapter = Join-Path $out 'source/tools/vfg-portable'
    $protocol = Join-Path $out 'source/temporal'
    [void][IO.Directory]::CreateDirectory($adapter)
    [void][IO.Directory]::CreateDirectory($protocol)
    foreach ($name in @('worker.cpp','swizzle.hlsl','source-lock.json','CMakeLists.txt','build.ps1','NOTICE.md','intel-admission.patch','shim')) {
        Copy-Item -LiteralPath (Join-Path $PSScriptRoot $name) -Destination $adapter -Recurse -Force
    }
    Copy-Item -LiteralPath (Join-Path $root 'temporal/vfg_portable_protocol.hpp') -Destination $protocol -Force
    Copy-Item -LiteralPath (Join-Path $root 'tools/project-paths.ps1') -Destination (Join-Path $out 'source/tools') -Force
    Copy-Item -LiteralPath (Join-Path $root 'LICENSE') -Destination (Join-Path $out 'source/LICENSE') -Force
    $configure = @('-S',$adapter,'-B',$work,'-G','Visual Studio 17 2022','-A','x64',
                   "-DCMAKE_GENERATOR_INSTANCE=$vs","-DVEYRA_SOURCE:PATH=$($src.Replace('\','/'))",
                   "-DVEYRA_PATCHED_BACKEND:FILEPATH=$($patchedBackend.Replace('\','/'))",
                   "-DORT_INCLUDE:PATH=$((Join-Path $ort 'build/native/include').Replace('\','/'))","-DDML_INCLUDE:PATH=$((Join-Path $dml 'include').Replace('\','/'))")
    & $cmake @configure *> (Join-Path $out 'configure.log')
    if ($LASTEXITCODE -ne 0) { Get-Content (Join-Path $out 'configure.log') -Tail 80 | Out-Host; throw 'VFG configure failed.' }
    & $cmake --build $work --config Release --target nexus-vfg-worker --parallel *> (Join-Path $out 'build.log')
    if ($LASTEXITCODE -ne 0) { Get-Content (Join-Path $out 'build.log') -Tail 80 | Out-Host; throw 'VFG build failed.' }
    Copy-Item -LiteralPath (Join-Path $work 'Release/nexus-vfg-worker.exe') -Destination $deliver -Force
    foreach ($shader in Get-ChildItem (Join-Path $src 'shaders') -Filter '*.hlsl' -File) {
        $name = $shader.BaseName
        $native = $name -in @('VfgAmdHighDwGelu','VfgAmdWindowCrossAttnCompact','VfgAmdFinalMergeDirect','VfgAmdFlowMidWarpSlot','VfgAmdMedWindowAttnSm66')
        $args = @('-T',$(if ($native) {'cs_6_6'} else {'cs_6_0'}),'-E','main','-O3','-Fo',(Join-Path $shaders "$name.dxil"),$shader.FullName)
        if ($native) { $args += '-enable-16bit-types' }
        & $dxc @args
        if ($LASTEXITCODE -ne 0) { throw "Shader build failed: $name" }
    }
    & $dxc -T cs_6_0 -E main -O3 -Fo (Join-Path $shaders 'NexusVfgSwizzle.dxil') (Join-Path $adapter 'swizzle.hlsl')
    if ($LASTEXITCODE -ne 0) { throw 'BGRA swizzle shader build failed.' }
    Copy-Item -LiteralPath (Join-Path $src 'LICENSE') -Destination (Join-Path $deliver 'LICENSE-GPL-3.0.txt') -Force
    Copy-Item -LiteralPath (Join-Path $adapter 'NOTICE.md') -Destination $deliver -Force
    $archive = Join-Path $deliver 'vfg-portable-source.zip'
    Compress-Archive -Path (Join-Path $out 'source/*') -DestinationPath $archive -Force
    $receipt = [ordered]@{
        revision = $lock.revision
        sourceLockSha256 = (Get-FileHash (Join-Path $PSScriptRoot 'source-lock.json')).Hash.ToLowerInvariant()
        intelPatchSha256 = (Get-FileHash -LiteralPath $patchPath).Hash.ToLowerInvariant()
        files = @(Get-ChildItem -LiteralPath $deliver -Recurse -File | Where-Object Name -ne 'vfg-worker-build.json' | Sort-Object FullName | ForEach-Object {
            [ordered]@{ path = [IO.Path]::GetRelativePath($deliver, $_.FullName).Replace('\','/'); sha256 = (Get-FileHash -LiteralPath $_.FullName).Hash.ToLowerInvariant() }
        })
    }
    $receipt | ConvertTo-Json -Depth 5 | Set-Content -Encoding utf8 (Join-Path $deliver 'vfg-worker-build.json')
    Write-Host "Portable VFG payload: $deliver"
} finally {
    Pop-Location
    $env:TEMP,$env:TMP,$env:TMPDIR = $previous
}



