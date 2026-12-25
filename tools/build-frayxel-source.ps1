#Requires -Version 7.0
<#
.SYNOPSIS
Rebuilds the locked Frayxel D3D12 source and its device-identity compatibility variant.
.DESCRIPTION
Fetches only locked immutable source files, verifies every input, builds the
unmodified target, then applies the audited device identity patch and, for
the active version, the baked HUD shader fix. Retains separate DLLs and a
source/tool/build manifest (including both actual shader bundle digests).
Does not overwrite official SDK, game files or packaging inputs. Different
compiler versions/build paths need not produce identical PE bytes.
#>
[CmdletBinding()]
param(
    [string]$ToolRoot = '.local/shader-tools',
    [string]$OutputDirectory = "tmp/frayxel-source-$([guid]::NewGuid().ToString('N'))",
    [ValidateRange(1,16)][int]$Parallel = 4,
    [switch]$Historical081,
    [switch]$Historical083
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $PSScriptRoot 'project-paths.ps1')
. (Join-Path $PSScriptRoot 'frayxel-build-identity.ps1')
if ($Historical081 -and $Historical083) { throw 'Choose only one historical source lock.' }
$lockPath = Join-Path $root $(if ($Historical081) { 'host/frayxel-source-0.8.1-lock.json' }
    elseif ($Historical083) { 'host/frayxel-source-0.8.3-lock.json' } else { 'host/frayxel-source-lock.json' })
$patchPath = Join-Path $root 'host/frayxel-device-identity.patch'
$hudPatchPath = Join-Path $root 'host/frayxel-hud-protection.patch'
$lock = Get-Content -Raw -LiteralPath $lockPath | ConvertFrom-Json
if ($lock.schema -ne 1 -or $lock.sourceCommit -notmatch '^[a-f0-9]{40}$' -or
    $lock.repository -cne 'https://github.com/shiquc/Frayxel-Frame-Generation') {
    throw 'Unsupported Frayxel source lock.'
}
function Assert-Hash([string]$Path, [string]$Expected) {
    if ((Get-FileHash -LiteralPath $Path).Hash -ine $Expected) { throw "Source/tool hash mismatch: $Path" }
}
Assert-Hash $patchPath $lock.patchSha256
$applyHud = !$Historical081 -and !$Historical083
if ($applyHud) { Assert-Hash $hudPatchPath $lock.hudPatchSha256 }
$toolDirectory = Resolve-NexusProjectPath -Root $root -Path $ToolRoot
foreach ($tool in $lock.compiler.tools) { Assert-Hash (Join-Path $toolDirectory $tool.file) $tool.sha256 }
$dxc = Join-Path $toolDirectory 'dxc.exe'
$out = Resolve-NexusProjectPath -Root $root -Path $OutputDirectory
if (Test-Path -LiteralPath $out) { throw 'Use an unused output directory for an isolated source build.' }
[void][IO.Directory]::CreateDirectory($out)
$src = Join-Path $out 'source'
$build = Join-Path $out 'build'
$work = Join-Path $out 'temp'
foreach ($p in $src,$build,$work) { [void][IO.Directory]::CreateDirectory($p) }
$previous = @($env:TEMP,$env:TMP,$env:TMPDIR)
$vswhere = Join-Path ([Environment]::GetEnvironmentVariable('ProgramFiles(x86)')) 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -version '[17.0,18.0)' -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if ($LASTEXITCODE -ne 0 -or !$vs) { throw 'Visual Studio 2022 C++ build tools required.' }
$cmake = Join-Path $vs 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe'
$msbuild = Join-Path $vs 'MSBuild/Current/Bin/MSBuild.exe'
$vcToolsVersion = (Get-Content -Raw -LiteralPath (Join-Path $vs 'VC/Auxiliary/Build/Microsoft.VCToolsVersion.default.txt')).Trim()
$cl = Join-Path $vs "VC/Tools/MSVC/$vcToolsVersion/bin/Hostx64/x64/cl.exe"
function Identity([string]$Path) {
    return [ordered]@{path=(Resolve-Path -LiteralPath $Path).Path;sha256=(Get-FileHash -LiteralPath $Path).Hash.ToLowerInvariant()}
}
function Invoke-CMake([string[]]$Arguments,[string]$LogName) {
    $log = Join-Path $out $LogName
    & $cmake @Arguments *> $log
    if ($LASTEXITCODE -ne 0) {
        Get-Content -LiteralPath $log -Tail 50 | Out-Host
        throw "Frayxel CMake failed: $LogName"
    }
}
Push-Location -LiteralPath $out
try {
    $env:TEMP=$env:TMP=$env:TMPDIR=$work
    if ((Get-Location).Path -ne $out -or $env:TEMP -ne $work -or $env:TMP -ne $work -or $env:TMPDIR -ne $work) {
        throw 'Unexpected source build paths.'
    }
    $origin = "https://raw.githubusercontent.com/shiquc/Frayxel-Frame-Generation/$($lock.sourceCommit)/"
    foreach ($file in $lock.files) {
        if ($file.path -notmatch '^[a-zA-Z0-9_./-]+$' -or $file.path.Split('/') -contains '..') {
            throw "Invalid locked source path: $($file.path)"
        }
        $path = Resolve-NexusProjectPath -Root $root -Path (Join-Path $src $file.path)
        if (!$path.StartsWith($src + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
            throw 'Source path escaped isolated tree.'
        }
        [void][IO.Directory]::CreateDirectory((Split-Path -Parent $path))
        Invoke-WebRequest -Uri ($origin + $file.path) -OutFile $path
        Assert-Hash $path $file.sha256
    }
    $configure = @('-S',$src,'-B',$build,'-G',$lock.compiler.generator,'-A','x64',
        "-DCMAKE_GENERATOR_INSTANCE=$vs","-DCMAKE_SYSTEM_VERSION=$($lock.compiler.windowsSdk)",
        '-DFRAYXEL_D3D12=ON','-DBUILD_TESTING=OFF',"-DFX_DXC=$dxc")
    $compile = @('--build',$build,'--config','Release','--target','frayxel_d3d12','--parallel',"$Parallel")
    Invoke-CMake $configure 'configure.log'
    Invoke-CMake $compile 'original.log'
    $dll = Join-Path $build 'Release/frayxel_d3d12.dll'
    $originalDir = Join-Path $out 'original'
    [void][IO.Directory]::CreateDirectory($originalDir)
    $original = Join-Path $originalDir 'frayxel_d3d12.dll'
    Copy-Item -LiteralPath $dll -Destination $original
    $bundle = Join-Path $build 'experiments/native_sdr/dxil.h'
    $bundleIdentity = Save-FrayxelShaderBundle $bundle (Join-Path $originalDir 'dxil.h')

    # The source file itself already passed the immutable file hash.
    # Refuse a changed or ambiguous preimage for each exact, known-path hunk.
    function Apply-LockedPatch([string]$Patch,[string[]]$Paths) {
        $allLines = Get-Content -LiteralPath $Patch
        $headers = @(for ($i=0; $i -lt $allLines.Count; $i++) { if ($allLines[$i] -match '^--- a/') { $i } })
        if (!$Paths.Count -or $headers.Count -ne $Paths.Count -or $headers[0] -ne 0 -or
            @($Paths | Select-Object -Unique).Count -ne $Paths.Count) {
            throw 'Unexpected locked source patch sections.'
        }
        $identities = @(
            for ($file=0; $file -lt $Paths.Count; $file++) {
                $relative = $Paths[$file]
                if ($relative -cnotin @($lock.files.path)) { throw "Unlocked source patch path: $relative" }
                $last = if ($file+1 -lt $headers.Count) { $headers[$file+1]-1 } else { $allLines.Count-1 }
                $lines = @($allLines[$headers[$file]..$last])
                if ($lines.Count -lt 3 -or $lines[0] -cne "--- a/$relative" -or $lines[1] -cne "+++ b/$relative") {
                    throw "Unexpected source patch path: $relative"
                }
                $starts = @(for ($i=2; $i -lt $lines.Count; $i++) { if ($lines[$i] -match '^@@ ') { $i } })
                if (!$starts.Count -or $starts[0] -ne 2) { throw 'Unexpected source patch shape.' }
                $path = Join-Path $src $relative
                $text = [IO.File]::ReadAllText($path)
                for ($i=0; $i -lt $starts.Count; $i++) {
                    $end = if ($i+1 -lt $starts.Count) { $starts[$i+1] } else { $lines.Count }
                    $hunk = @($lines[($starts[$i]+1)..($end-1)])
                    if (@($hunk | Where-Object { $_ -notmatch '^[ +\-]' }).Count) { throw 'Unexpected patch line.' }
                    $old = (@($hunk | Where-Object { $_.StartsWith(' ') -or $_.StartsWith('-') } |
                        ForEach-Object { $_.Substring(1) }) -join [char]10) + [char]10
                    $new = (@($hunk | Where-Object { $_.StartsWith(' ') -or $_.StartsWith('+') } |
                        ForEach-Object { $_.Substring(1) }) -join [char]10) + [char]10
                    if (!$text.Contains($old) -or $text.IndexOf($old) -ne $text.LastIndexOf($old)) {
                        throw "Locked hunk no longer matches exactly: $relative"
                    }
                    $text = $text.Replace($old,$new)
                }
                [IO.File]::WriteAllText($path,$text,[Text.UTF8Encoding]::new($false))
                Identity $path
            }
        )
        return $identities
    }
    $patched = Apply-LockedPatch $patchPath @('native/d3d12.cpp')
    if ($applyHud) {
        # The extra protection toggle uses the original, verified upstream
        # fusion kernels when disabled; snapshot that source before patching.
        $stockShader = Join-Path $src 'frayxel/midpoint_base.hlsl'
        Copy-Item -LiteralPath (Join-Path $src 'frayxel/midpoint.hlsl') -Destination $stockShader
        $stockExpected = @($lock.files | Where-Object path -ceq 'frayxel/midpoint.hlsl')
        if ($stockExpected.Count -ne 1) { throw 'Missing upstream Frayxel shader identity.' }
        Assert-Hash $stockShader $stockExpected[0].sha256
        $patchedHud = @(Apply-LockedPatch $hudPatchPath @($lock.hudPatchFiles))
        # The active HUD patch adds kernels to the native SDK graph and its
        # CMake bundle. Reconfigure explicitly before generating their DXIL.
        Invoke-CMake $configure 'compat-configure.log'
    }
    Invoke-CMake $compile 'compat.log'
    $variantDir = Join-Path $out 'compat'
    [void][IO.Directory]::CreateDirectory($variantDir)
    $variantBundle = Save-FrayxelShaderBundle $bundle (Join-Path $variantDir 'dxil.h')
    if (($applyHud -and $variantBundle.sha256 -eq $bundleIdentity.sha256) -or
        (!$applyHud -and $variantBundle.sha256 -ne $bundleIdentity.sha256)) {
        throw 'Unexpected shader bundle result after the locked source changes.'
    }
    $variant = Join-Path $variantDir 'frayxel_d3d12.dll'
    Copy-Item -LiteralPath $dll -Destination $variant
    $originId=Identity $original
    $variantId=Identity $variant
    if ($originId.sha256 -eq $variantId.sha256) { throw 'Compatibility compile did not update the output.' }
    $manifest = [ordered]@{
        schema='nexus-frayxel-source-variant/1'
        sdkVersion=$lock.sdkVersion
        sourceCommit=$lock.sourceCommit
        variant=$lock.variant
        sourceLock=(Identity $lockPath)
        patch=(Identity $patchPath)
        sourceDll=$originId
        variantDll=$variantId
        shaderBundle=$variantBundle
        originalShaderBundle=$bundleIdentity
        patchedSource=$patched
        buildEvidence=@((Identity (Join-Path $out 'configure.log')),(Identity (Join-Path $out 'original.log')),
            (Identity (Join-Path $out 'compat.log')))
        compiler=[ordered]@{
            cmake=(Identity $cmake)
            msbuild=(Identity $msbuild)
            cl=(Identity $cl)
            dxc=@($lock.compiler.tools | ForEach-Object { Identity (Join-Path $toolDirectory $_.file) })
            configure=$configure
            compile=$compile
        }
    }
    if ($applyHud) {
        $manifest.hudPatch = Identity $hudPatchPath
        $manifest.patchedHud = $patchedHud
        $manifest.stockShaderSource = Identity $stockShader
        $manifest.buildEvidence += Identity (Join-Path $out 'compat-configure.log')
    }
    Assert-FrayxelShaderBundleReceipts $root $manifest
    $manifest | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath (Join-Path $out 'manifest.json') -Encoding UTF8
    Write-Output (Join-Path $out 'manifest.json')
} finally {
    Pop-Location
    $env:TEMP,$env:TMP,$env:TMPDIR=$previous
}
