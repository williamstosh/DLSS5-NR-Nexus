#Requires -Version 7.0
# Default: prepare fixed inputs and build the FidelityFX static libraries.
# -SourceCache reuses verified downloads without changing the cache source.
# -PrepareOnly skips SDK compilation; -VerifyOnly does not write or build.
# -IncludeDa2ResearchInputs prepares the retained standalone DA2 research tests.
[CmdletBinding()]
param(
    [string]$DependencyRoot = (Join-Path $PSScriptRoot '../.local/temporal'),
    [string]$CacheDirectory = (Join-Path $PSScriptRoot '../.local/temporal/cache'),
    [string]$SourceCache,
    [string]$PythonPath,
    [string]$CMakePath,
    [switch]$Offline,
    [switch]$PrepareOnly,
    [switch]$VerifyOnly,
    [switch]$IncludeDa2ResearchInputs
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $PSScriptRoot 'project-paths.ps1')
$dependencies = Resolve-NexusProjectPath -Root $root -Path $DependencyRoot
$cache = Resolve-NexusProjectPath -Root $root -Path $CacheDirectory
$work = Resolve-NexusProjectPath -Root $root -Path 'tmp/temporal-dependencies'
$processTemp = Resolve-NexusProjectPath -Root $root -Path (Join-Path $work 'process')
foreach ($path in @($root, $dependencies, $cache, $work, $processTemp)) {
    if ([IO.Path]::GetPathRoot($path) -ine 'D:\') { throw "Temporal preparation requires D-drive project paths: $path" }
}
if ($SourceCache) { $SourceCache = (Resolve-Path -LiteralPath $SourceCache).Path }
$lockPath = Join-Path $root 'host/temporal-lock.json'
$lock = Get-Content -LiteralPath $lockPath -Raw | ConvertFrom-Json
if ($lock.schema -ne 1) { throw 'Unknown temporal dependency-lock schema.' }
$lockHash = (Get-FileHash -LiteralPath $lockPath -Algorithm SHA256).Hash

# The SDK headers are already prepared from host/lock.json; the link libraries
# must use that same SDK. They are build inputs only, not package runtimes.
$hostLock = Get-Content -LiteralPath (Join-Path $root 'host/lock.json') -Raw | ConvertFrom-Json
$ngxHeaders = @($hostLock.dependencies | Where-Object { $_.path -ceq 'external/DLSS' })
if ($ngxHeaders.Count -ne 1 -or $ngxHeaders[0].commit -cne $lock.nvidia_ngx.commit -or
    $ngxHeaders[0].repository -cne $lock.nvidia_ngx.repository) {
    throw 'The NVIDIA NGX link libraries and host SDK headers must use the same pinned source.'
}
$sdks = @($lock.fidelityfx, $lock.intel_xess, $lock.nvidia_ngx, $lock.dlss_sr)
# VFG Performance uses the same pinned DirectML/ORT pair as the research
# inputs. Only the DA2 model remains opt-in; keep one copy of each runtime.
$runtimeInputs = @($lock.redistributables) + @($lock.depth.runtime_files | Where-Object package -clike '*.dll')
$researchPackages = @($lock.depth.packages)
if ($IncludeDa2ResearchInputs) {
    $runtimeInputs += @($lock.depth.runtime_files | Where-Object package -clike '*.onnx')
}

function Test-InputHash {
    param([string]$Path, [string]$SHA256)
    return (Test-Path -LiteralPath $Path -PathType Leaf) -and
        (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash -ieq $SHA256
}

function Get-VerifiedArtifact {
    param([string]$URL, [string]$SHA256, [string[]]$Existing = @())
    $target = Resolve-NexusProjectPath -Root $root -Path (Join-Path $cache $SHA256.ToLowerInvariant())
    foreach ($candidate in @($target) + $Existing) {
        if ($candidate -and (Test-InputHash -Path $candidate -SHA256 $SHA256)) { return $candidate }
    }
    if ($Offline) { throw "Missing pinned offline dependency: $URL" }
    Invoke-WebRequest -Uri $URL -OutFile ($target + '.partial')
    if (-not (Test-InputHash -Path ($target + '.partial') -SHA256 $SHA256)) {
        throw "Official dependency hash mismatch: $URL"
    }
    Move-Item -LiteralPath ($target + '.partial') -Destination $target -Force
    return $target
}

function Get-DepthPython {
    $modelEnvironment = Resolve-NexusProjectPath -Root $root -Path (Join-Path $dependencies 'model-env')
    $python = Join-Path $modelEnvironment 'Scripts/python.exe'
    if (Test-Path -LiteralPath $python -PathType Leaf) { return $python }
    $basePython = $PythonPath
    if (-not $basePython) {
        $pythonRoot = Resolve-NexusProjectPath -Root $root -Path (Join-Path $dependencies 'python-build')
        $basePython = Join-Path $pythonRoot 'python/python.exe'
        if (-not (Test-Path -LiteralPath $basePython -PathType Leaf)) {
            $pythonLock = (Get-Content -LiteralPath (Join-Path $root 'host/tools.lock.json') -Raw | ConvertFrom-Json).python
            $archive = Get-VerifiedArtifact -URL $pythonLock.url -SHA256 $pythonLock.sha256
            [void][IO.Directory]::CreateDirectory($pythonRoot)
            & tar.exe -xzf $archive -C $pythonRoot | Out-Host
            if ($LASTEXITCODE -ne 0) { throw 'Pinned Python extraction failed.' }
        }
    }
    & $basePython -m venv $modelEnvironment | Out-Host
    if ($LASTEXITCODE -ne 0) { throw 'Depth-export environment creation failed.' }
    return $python
}

function Export-DepthGraph {
    param([string]$Python, [string]$Output)
    $sourceCandidates = @()
    $weightCandidates = @()
    if ($SourceCache) {
        $sourceCandidates += Join-Path $SourceCache $lock.depth.source.archive
        $weightCandidates += Join-Path $SourceCache $lock.depth.weights.archive
    }
    $sourceArchive = Get-VerifiedArtifact -URL $lock.depth.source.url -SHA256 $lock.depth.source.sha256 -Existing $sourceCandidates
    $weights = Get-VerifiedArtifact -URL $lock.depth.weights.url -SHA256 $lock.depth.weights.sha256 -Existing $weightCandidates
    $modelSources = Resolve-NexusProjectPath -Root $root -Path (Join-Path $work 'depth-source')
    $modelSource = Join-Path $modelSources $lock.depth.source_directory
    if (-not (Test-Path -LiteralPath (Join-Path $modelSource 'depth_anything_v2/dpt.py'))) {
        [IO.Compression.ZipFile]::ExtractToDirectory($sourceArchive, $modelSources, $true)
    }
    if ($Offline) {
        & $Python -m pip install --no-index --find-links (Join-Path $cache 'wheels') @($lock.depth.export_packages) "torch==$($lock.depth.torch)" "torchvision==$($lock.depth.torchvision)"
    } else {
        & $Python -m pip install --index-url https://pypi.org/simple @($lock.depth.export_packages)
        if ($LASTEXITCODE -ne 0) { throw 'Pinned depth-export dependencies failed.' }
        & $Python -m pip install --index-url https://download.pytorch.org/whl/cpu "torch==$($lock.depth.torch)" "torchvision==$($lock.depth.torchvision)"
    }
    if ($LASTEXITCODE -ne 0) { throw 'Pinned PyTorch exporter setup failed.' }
    & $Python (Join-Path $PSScriptRoot 'export-temporal-depth.py') --source $modelSource --weights $weights --output $Output --height $lock.depth.graph.shape[2] --width $lock.depth.graph.shape[3]
    if ($LASTEXITCODE -ne 0 -or -not (Test-InputHash -Path $Output -SHA256 $lock.depth.graph.sha256)) {
        throw 'Depth graph differs from the approved export recipe. Keep the actual output for diagnosis; do not ship it as the locked model.'
    }
}

function Initialize-PackedDepthGraph {
    $packed = Resolve-NexusProjectPath -Root $root -Path (Join-Path $dependencies $lock.depth.packed_graph.file)
    $packedHash = $lock.depth.packed_graph.sha256
    if (Test-InputHash -Path $packed -SHA256 $packedHash) { return }

    $legacyPacked = Resolve-NexusProjectPath -Root $root -Path (Join-Path $dependencies $lock.depth.packed_graph.legacy_file)
    if (Test-InputHash -Path $legacyPacked -SHA256 $packedHash) {
        Move-Item -LiteralPath $legacyPacked -Destination $packed -Force
        return
    }

    $candidate = Join-Path $processTemp ('packed-depth-' + [guid]::NewGuid().ToString('N') + '.onnx')
    try {
        $cachedPacked = if ($SourceCache) {
            foreach ($name in @($lock.depth.packed_graph.file, $lock.depth.packed_graph.legacy_file)) {
                $cached = Join-Path $SourceCache $name
                if (Test-InputHash -Path $cached -SHA256 $packedHash) { $cached; break }
            }
        }
        if ($cachedPacked) {
            Copy-Item -LiteralPath $cachedPacked -Destination $candidate
        } else {
            $export = Resolve-NexusProjectPath -Root $root -Path (Join-Path $cache $lock.depth.graph.cache_file)
            $graphCandidates = @($export, (Join-Path $dependencies $lock.depth.graph.file))
            if ($SourceCache) { $graphCandidates += Join-Path $SourceCache $lock.depth.graph.cache_file }
            $graph = $graphCandidates | Where-Object { Test-InputHash -Path $_ -SHA256 $lock.depth.graph.sha256 } | Select-Object -First 1
            $python = Get-DepthPython
            if ($graph) {
                # An existing export only needs the pinned ONNX toolchain.
                $fusionPackages = @($lock.depth.export_packages | Where-Object { $_ -match '^(ml_dtypes|numpy|onnx|protobuf|typing_extensions)==' })
                if ($Offline) {
                    & $python -m pip install --no-index --find-links (Join-Path $cache 'wheels') @fusionPackages
                } else {
                    & $python -m pip install --index-url https://pypi.org/simple @fusionPackages
                }
                if ($LASTEXITCODE -ne 0) { throw 'Pinned attention-fusion dependencies failed.' }
            } else {
                $graph = $export
                Export-DepthGraph -Python $python -Output $graph
            }
            & $python (Join-Path $PSScriptRoot 'fuse-temporal-depth.py') --source $graph --output $candidate
            if ($LASTEXITCODE -ne 0) { throw 'Packed depth graph generation failed.' }
        }
        if (-not (Test-InputHash -Path $candidate -SHA256 $packedHash)) {
            throw 'Packed depth graph differs from the locked attention rewrite.'
        }
        Move-Item -LiteralPath $candidate -Destination $packed -Force
    } finally {
        if (Test-Path -LiteralPath $candidate -PathType Leaf) { Remove-Item -LiteralPath $candidate }
    }
}

function Assert-PreparedInputs {
    foreach ($sdk in $sdks) {
        foreach ($dependencyInput in $sdk.files) {
            $file = Join-Path $dependencies ($sdk.directory + '/' + $dependencyInput.path)
            if (-not (Test-InputHash -Path $file -SHA256 $dependencyInput.sha256)) {
                throw "Unprepared fixed SDK input: $($sdk.directory)/$($dependencyInput.path)"
            }
        }
    }
    foreach ($dependencyInput in $runtimeInputs) {
        if (-not (Test-InputHash -Path (Join-Path $dependencies $dependencyInput.source) -SHA256 $dependencyInput.sha256)) {
            throw "Unprepared runtime/model: $($dependencyInput.source)"
        }
    }
    foreach ($package in $researchPackages) {
        if (-not (Test-Path -LiteralPath (Join-Path $dependencies ($package.directory + '/' + $package.probe)) -PathType Leaf)) {
            throw "Unprepared SDK header: $($package.id)"
        }
    }
    foreach ($license in $lock.licenses) {
        if (-not (Test-InputHash -Path (Join-Path $root $license.source) -SHA256 $license.sha256)) {
            throw "Missing or changed temporal license: $($license.source)"
        }
    }
    if (-not $PrepareOnly) {
        foreach ($library in @('ffx_backend_dx12_x64.lib', 'ffx_opticalflow_x64.lib', 'ffx_frameinterpolation_x64.lib')) {
            if (-not (Test-Path -LiteralPath (Join-Path $dependencies ($lock.fidelityfx.directory + '/sdk/bin/ffx_sdk/' + $library)) -PathType Leaf)) {
                throw "Build the pinned FidelityFX dependency: $library"
            }
        }
    }
}

if ($VerifyOnly) {
    Assert-PreparedInputs
    [pscustomobject]@{ DependencyRoot = $dependencies; LockSHA256 = $lockHash; InputsVerified = $true; SdkBuildRun = $false }
    return
}

$environmentNames = @('TEMP', 'TMP', 'TMPDIR', 'PYTHONDONTWRITEBYTECODE', 'PYTHONNOUSERSITE',
    'PIP_CACHE_DIR', 'PIP_DISABLE_PIP_VERSION_CHECK', 'TORCH_HOME', 'HF_HOME', 'XDG_CACHE_HOME')
$previousEnvironment = @{}
foreach ($name in $environmentNames) { $previousEnvironment[$name] = [Environment]::GetEnvironmentVariable($name, 'Process') }
Push-Location -LiteralPath $root
try {
    foreach ($path in @($dependencies, $cache, $work, $processTemp)) {
        [void][IO.Directory]::CreateDirectory($path)
    }
    $env:TEMP = $env:TMP = $env:TMPDIR = $processTemp
    $env:PYTHONDONTWRITEBYTECODE = '1'
    $env:PYTHONNOUSERSITE = '1'
    $env:PIP_DISABLE_PIP_VERSION_CHECK = '1'
    $env:PIP_CACHE_DIR = Join-Path $cache 'pip'
    $env:TORCH_HOME = Join-Path $cache 'torch'
    $env:HF_HOME = Join-Path $cache 'huggingface'
    $env:XDG_CACHE_HOME = Join-Path $cache 'xdg'
    foreach ($path in @($env:PIP_CACHE_DIR, $env:TORCH_HOME, $env:HF_HOME, $env:XDG_CACHE_HOME)) {
        [void](Resolve-NexusProjectPath -Root $root -Path $path)
        [void][IO.Directory]::CreateDirectory($path)
    }
    foreach ($sdk in $sdks) {
        Write-Host "Preparing $($sdk.directory) (valid existing files are reused)."
        foreach ($dependencyInput in $sdk.files) {
            $relative = $sdk.directory + '/' + $dependencyInput.path
            $target = Resolve-NexusProjectPath -Root $root -Path (Join-Path $dependencies $relative)
            if (Test-InputHash -Path $target -SHA256 $dependencyInput.sha256) { continue }
            $existing = @()
            if ($SourceCache) { $existing += Join-Path $SourceCache $relative }
            $source = Get-VerifiedArtifact -URL ($sdk.raw_url + '/' + $sdk.commit + '/' + $dependencyInput.path) -SHA256 $dependencyInput.sha256 -Existing $existing
            [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($target))
            Copy-Item -LiteralPath $source -Destination $target
        }
    }
    foreach ($package in $researchPackages) {
        $destination = Resolve-NexusProjectPath -Root $root -Path (Join-Path $dependencies $package.directory)
        $probe = Join-Path $destination $package.probe
        $runtime = @($runtimeInputs | Where-Object { $_.source.StartsWith($package.directory + '/') })[0]
        if ((Test-Path -LiteralPath $probe -PathType Leaf) -and
            (Test-InputHash -Path (Join-Path $dependencies $runtime.source) -SHA256 $runtime.sha256)) { continue }
        $existing = @()
        if ($SourceCache) { $existing += Join-Path $SourceCache $package.archive }
        $archive = Get-VerifiedArtifact -URL $package.url -SHA256 $package.sha256 -Existing $existing
        [IO.Compression.ZipFile]::ExtractToDirectory($archive, $destination, $true)
    }
    foreach ($dependencyInput in $lock.msvc.files) {
        $target = Resolve-NexusProjectPath -Root $root -Path (Join-Path $dependencies ('msvc-crt-x64/' + $dependencyInput.name))
        if (Test-InputHash -Path $target -SHA256 $dependencyInput.sha256) { continue }
        $candidates = @()
        if ($SourceCache) { $candidates += Join-Path $SourceCache ('msvc-crt-x64/' + $dependencyInput.name) }
        $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
        $visualStudio = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($visualStudio) {
            $candidates += Join-Path $visualStudio ('VC/Redist/MSVC/' + $lock.msvc.redist_directory + '/x64/Microsoft.VC143.CRT/' + $dependencyInput.name)
        }
        $source = @($candidates | Where-Object { Test-InputHash -Path $_ -SHA256 $dependencyInput.sha256 } | Select-Object -First 1)
        if ($source.Count -eq 0) { throw "The licensed, pinned Visual Studio app-local runtime is missing: $($dependencyInput.name) $($lock.msvc.version)" }
        [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($target))
        Copy-Item -LiteralPath $source[0] -Destination $target
    }
    if ($IncludeDa2ResearchInputs) { Initialize-PackedDepthGraph }
    $sdkBuildRun = $false
    if (-not $PrepareOnly) {
        if (-not $CMakePath) {
            $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
            $visualStudio = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
            $CMakePath = Join-Path $visualStudio 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe'
        }
        $build = Resolve-NexusProjectPath -Root $root -Path (Join-Path $work 'ffx-build-dx12')
        & $CMakePath -S (Join-Path $dependencies ($lock.fidelityfx.directory + '/sdk')) -B $build -G 'Visual Studio 17 2022' -A x64 '-DFFX_API_BACKEND=DX12_X64' '-DFFX_OF=ON' '-DFFX_FI=ON' '-DFFX_FSR3=OFF' '-DFFX_ALL=OFF' '-DCMAKE_SYSTEM_VERSION=10.0.26100.0'
        if ($LASTEXITCODE -ne 0) { throw 'FidelityFX dependency configure failed.' }
        & $CMakePath --build $build --config Release --target ffx_backend_dx12_x64 ffx_opticalflow_x64 ffx_frameinterpolation_x64 --parallel 2
        if ($LASTEXITCODE -ne 0) { throw 'FidelityFX dependency build failed.' }
        $sdkBuildRun = $true
    }
    Assert-PreparedInputs
    $receipt = [ordered]@{ DependencyRoot = $dependencies; LockSHA256 = $lockHash; InputsVerified = $true; SdkBuildRun = $sdkBuildRun; PrepareOnly = [bool]$PrepareOnly }
    $receipt | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $dependencies 'setup-receipt.json') -Encoding utf8
    [pscustomobject]$receipt
} finally {
    Pop-Location
    foreach ($name in $environmentNames) { [Environment]::SetEnvironmentVariable($name, $previousEnvironment[$name], 'Process') }
}
