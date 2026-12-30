<#
.SYNOPSIS
Local release checks. Software is the default; native modes require a separately
coordinated device window and never start a game.
.DESCRIPTION
Before freezing a release candidate, compare the current stable version on reshade.me and its upstream tag
with host/reshade-build.lock.json. If newer, update the pinned sources, dependencies and notices, rebuild the
full add-on host, and verify the resulting root dxgi.dll in the package before running preflight.
Software runs Suite all, existing independent stage/resolution/FG cases,
the core ordinary/DEV parity, and the CI evidence and Publishing tool tests.
Core reuses exact ordinary suite receipts and independent runs when available.
ReuseAllOutputDirectory may reuse a completed all run only when its source and
recorded inputs still match. ResumeFrom uses a prior Software output, reuses
its verified all output and matching successful independent cases, and runs
failed or unreached cases in a new OutputDirectory.
NativeGpu runs real D3D12 with model stand-ins. NativeNgx requires the FG case's
native inline handoff report and the paired full/on-demand adaptive preparation
cost reports. NativeNgx requires an explicit SR runtime.
CandidateAcceptance checks receipts for one specified candidate and run. It
launches no workload and reports missing host evidence as PendingHost.
#>
[CmdletBinding()]
param(
    [ValidateSet('Software','NativeGpu','NativeNgx','CandidateAcceptance')][string]$Mode = 'Software',
    [string]$OutputDirectory = (Join-Path (Split-Path $PSScriptRoot -Parent) ('tmp/release-preflight/' + [guid]::NewGuid().ToString('N'))),
    [string]$ReuseAllOutputDirectory,
    [string[]]$ResumeFrom,
    [string]$FinalizationSuiteDirectory,
    [string]$BuildProject = (Join-Path (Split-Path $PSScriptRoot -Parent) 'build/dlss5.vcxproj'),
    [string]$ShaderIncludeDirectory = (Join-Path (Split-Path $PSScriptRoot -Parent) 'build/dlss5.include'),
    [switch]$RefreshChangedAll,
    [switch]$RefreshFg,
    [switch]$RefreshUi,
    [string]$PythonExecutable,
    [string]$VulkanIncludeDirectory,
    [string]$NativeNgxProjectIdPath,
    [string]$NativeNgxSdkLibraryDirectory,
    [string]$NativeNgxRuntimePath,
    [string]$NativeNgxSrRuntimePath,
    [string]$CandidateReceipt,
    [string]$CandidateDll,
    [string]$CandidateRunId,
    [string]$CandidateOfflineCase,
    [string[]]$CandidateOfflineStages,
    [string]$CandidateHostCase,
    [string[]]$CandidateHostStages
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$repo = Split-Path $PSScriptRoot -Parent
. (Join-Path $repo 'tests/test-support.ps1')
. (Join-Path $PSScriptRoot 'release-ui-cache.ps1')
. (Join-Path $PSScriptRoot 'release-all-resume.ps1')

function Archive-NativeExecutable([string]$Directory) {
    $Directory = [IO.Path]::GetFullPath($Directory)
    $result = Get-Content -LiteralPath (Join-Path $Directory 'result.json') -Raw | ConvertFrom-Json -AsHashtable
    $identity = $result['buildIdentity']
    if ($result['build'] -cne 'passed' -or $result['run'] -cne 'passed' -or
        $identity['mode'] -cne 'Off' -or $identity['executable'] -cne 'fg_native_tests.exe') {
        throw 'Native NGX run has no completed ordinary EXE identity.'
    }
    $executable = Join-Path $Directory $identity.executable
    if ((Get-FileHash -LiteralPath $executable).Hash -ine $identity.executableSha256) {
        throw 'Native NGX EXE SHA-256 differs from its run result.'
    }
    $inputPath = Join-Path $Directory 'inputs.json'
    if ((Get-FileHash -LiteralPath $inputPath).Hash -ine $identity['inputsSha256']) {
        throw 'Native NGX input manifest SHA-256 differs from its build identity.'
    }
    $inputs = Get-Content -LiteralPath $inputPath -Raw | ConvertFrom-Json -AsHashtable -NoEnumerate
    $detours = @($inputs | Where-Object { $_['path'] -is [string] -and $_.path -match '[\\/]Detours[\\/]lib\.X64[\\/]detours\.lib$' })
    if ($detours.Count -ne 1 -or -not [IO.Path]::IsPathFullyQualified($detours[0].path) -or
        $detours[0]['sha256'] -isnot [string] -or $detours[0].sha256 -notmatch '\A[0-9a-f]{64}\z') {
        throw 'Native NGX inputs must identify one actual Detours link library.'
    }
    $linkInput = $detours[0]
    if ((Get-FileHash -LiteralPath $linkInput.path).Hash -ine $linkInput.sha256) {
        throw 'Native NGX Detours SHA-256 differs from its actual build input.'
    }
    $archive = Join-Path $Directory 'inputs/fg_native_tests.exe'
    $frozenLibrary = Join-Path $Directory 'inputs/detours.lib'
    $manifestPath = Join-Path $Directory 'inputs/detours-manifest.json'
    Assert-TestArtifactPath $archive
    [void][IO.Directory]::CreateDirectory((Split-Path $archive -Parent))
    [IO.File]::Copy($linkInput.path, $frozenLibrary)
    $frozenHash = (Get-FileHash -LiteralPath $frozenLibrary).Hash
    if ($frozenHash -ine $linkInput.sha256) { throw 'Archived native Detours SHA-256 differs from its actual build input.' }
    [IO.File]::Move($executable, $archive)
    @{path=$linkInput.path; sha256=$linkInput.sha256; frozenPath=$frozenLibrary; frozenSha256=$frozenHash} |
        ConvertTo-Json | Set-Content -LiteralPath $manifestPath -Encoding utf8
    return @{
        executable=@{path=$archive; sha256=$identity.executableSha256}
        frozenInputsManifest=@{path=$manifestPath; sha256=(Get-FileHash -LiteralPath $manifestPath).Hash}
    }
}

function Read-IndependentCheckpoint([string]$Directory, [string]$Fingerprint) {
    if (!$Directory) { return }
    Assert-TestArtifactPath $Directory
    $receiptPath = Join-Path $Directory 'checkpoint.json'
    if (!(Test-Path -LiteralPath $receiptPath -PathType Leaf)) { return }
    try {
        $receipt = Get-Content -LiteralPath $receiptPath -Raw | ConvertFrom-Json -AsHashtable
        $state = Get-Content -LiteralPath (Join-Path $Directory 'artifact-lifecycle.json') -Raw | ConvertFrom-Json -AsHashtable
        if ($state.status -cne 'Passed' -or $receipt.schema -cne 'nr-nexus-preflight-case/1' -or
            $receipt.identity -cne $Fingerprint) { return }
        foreach ($name in @('test.stdout.log','test.stderr.log')) {
            if ((Get-FileHash -LiteralPath (Join-Path $Directory $name)).Hash -cne $receipt.logs[$name]) { return }
        }
        return $receipt
    } catch {
        Write-Warning "Ignoring unusable checkpoint: $Directory ($($_.Exception.Message))"
    }
}

function Write-IndependentCheckpoint([string]$Directory, [string]$Fingerprint, [string]$SourceCommit) {
    $receipt = @{schema='nr-nexus-preflight-case/1';identity=$Fingerprint;sourceCommit=$SourceCommit;logs=@{}}
    foreach ($name in @('test.stdout.log','test.stderr.log')) {
        $receipt.logs[$name] = (Get-FileHash -LiteralPath (Join-Path $Directory $name)).Hash
    }
    $path = Join-Path $Directory 'checkpoint.json'
    [IO.File]::WriteAllText("$path.tmp", ($receipt | ConvertTo-Json -Depth 4))
    [IO.File]::Move("$path.tmp", $path)
}

$resumeFg = $null
$resumeCandidates = @($ResumeFrom | Where-Object { $_ } | ForEach-Object { [IO.Path]::GetFullPath($_) } | Select-Object -Unique)
$ResumeFrom = if ($resumeCandidates.Count) { $resumeCandidates[0] }
if ($RefreshChangedAll -and (!$ResumeFrom -or $Mode -cne 'Software' -or $ReuseAllOutputDirectory)) {
    throw '-RefreshChangedAll requires a prior Software checkpoint and a new All output.'
}
if ($ResumeFrom) {
    if ($Mode -ne 'Software') { throw '-ResumeFrom requires Software mode.' }
    $ResumeFrom = [IO.Path]::GetFullPath($ResumeFrom)
    Assert-TestArtifactPath $ResumeFrom
    $prior = Get-Content -LiteralPath (Join-Path $ResumeFrom 'artifact-lifecycle.json') -Raw | ConvertFrom-Json -AsHashtable
    if ([IO.Path]::GetFileName($prior.entry) -cne 'run-release-preflight.ps1') {
        throw 'ResumeFrom must identify a prior release preflight.'
    }
    $originPath = Join-Path $ResumeFrom 'all-origin.json'
    $priorResult = Join-Path $ResumeFrom 'result.json'
    $origin = if (Test-Path -LiteralPath $originPath -PathType Leaf) {
        Get-Content -LiteralPath $originPath -Raw | ConvertFrom-Json -AsHashtable
    } elseif (Test-Path -LiteralPath $priorResult -PathType Leaf) {
        (Get-Content -LiteralPath $priorResult -Raw | ConvertFrom-Json -AsHashtable)['allEvidence']
    }
    $resumeAll = if ($origin -and $origin['directory']) { $origin.directory } else { Join-Path $ResumeFrom 'all' }
    $resumeFg = if ($origin) { $origin['fgDirectory'] }
    $sameSetup = $true
    if ($origin -and $origin['setup']) {
        foreach ($key in @('BuildProject','ShaderIncludeDirectory','PythonExecutable','VulkanIncludeDirectory')) {
            $value = Get-Variable -Name $key -ValueOnly
            if ($PSBoundParameters.ContainsKey($key) -and $value -ne $origin.setup[$key]) { $sameSetup = $false }
            if (!$PSBoundParameters.ContainsKey($key)) { Set-Variable -Name $key -Value $origin.setup[$key] }
        }
    }
    if (!$sameSetup) { $resumeFg = $null }
    if (!$ReuseAllOutputDirectory -and !$RefreshUi -and ($resumeCandidates.Count -gt 1 -or $prior.sourceCommit -cne (& git --no-optional-locks -C $repo rev-parse HEAD).Trim())) { $RefreshChangedAll = $true }
    if ($RefreshUi) {
        if (!$origin -or !$origin['directory'] -or ($ReuseAllOutputDirectory -and
                [IO.Path]::GetFullPath($ReuseAllOutputDirectory) -ine [IO.Path]::GetFullPath($origin.directory))) {
            throw 'UI refresh requires the original All directory recorded by the resume checkpoint.'
        }
        Assert-ReleaseUiCompileSetup $origin['setup'] @{
            BuildProject=$BuildProject;ShaderIncludeDirectory=$ShaderIncludeDirectory
            PythonExecutable=$PythonExecutable;VulkanIncludeDirectory=$VulkanIncludeDirectory
        } @('BuildProject','ShaderIncludeDirectory','PythonExecutable','VulkanIncludeDirectory')
    }
    if ($sameSetup -and !$RefreshChangedAll -and !$ReuseAllOutputDirectory -and $resumeAll) {
        Assert-TestArtifactPath $resumeAll
        $marker = Join-Path $resumeAll 'artifact-lifecycle.json'
        if ((Test-Path -LiteralPath $marker -PathType Leaf) -and
            (Get-Content -LiteralPath $marker -Raw | ConvertFrom-Json -AsHashtable).status -ceq 'Passed') {
            $ReuseAllOutputDirectory = $resumeAll
        }
    }
    $OutputDirectory = [IO.Path]::GetFullPath($OutputDirectory)
    if ($OutputDirectory -eq $ResumeFrom -or $OutputDirectory.StartsWith(
        $ResumeFrom + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
        throw 'Resume needs a new output directory outside the previous output.'
    }
}
$OutputDirectory = Initialize-TestOutput $OutputDirectory
$source = (& git --no-optional-locks -C $repo rev-parse HEAD).Trim()
$previousCl = $env:CL
$outcome = 'Failed'
$checks = [Collections.Generic.List[object]]::new()
$nativeCases = @('stage-chain','stage-resolution','same-stage-resolution','render-stage-resolution',
    'present-stage-resolution','native-prefg-resolution','source-lifecycle','feature-switch',
    'native-required-menu','native-owner-idle','native-options-resume','native-options-delayed','native-reflex-shared-sleep',
    'native-guide-contract','native-present-decision','present-chain',
    'nr-edit-reuse-contracts','nr-edit-reuse-xefg-contracts')
$bridgeCases = @('stage-resolution','same-stage-resolution','render-stage-resolution','present-stage-resolution')
$corePlan = if ($Mode -ceq 'Software') { & (Join-Path $PSScriptRoot 'ci-core.ps1') -PlanOnly }
$summary = [ordered]@{
    schema='nr-nexus-local-preflight/1'; mode=$Mode; sourceCommit=$source
    workingTreeFiles=@(& git --no-optional-locks -C $repo diff --name-only)
    startedUtc=[DateTimeOffset]::UtcNow.ToString('o'); status='Running'
    entrySha256=(Get-FileHash $PSCommandPath).Hash; checks=$checks
    candidateAcceptance=@{status='NotEvaluated'; candidateComplete=$false}
    limits=@('No game or dynamic visual acceptance.',
        'Software uses NR/FG model stand-ins; native modes are separate.',
        'Bridge and native-present-decision fixtures do not assert all InfoQueue messages.',
        'Adaptive inline retains its existing initial phase; no new phase matrix.')
}
try {
    if ($Mode -eq 'CandidateAcceptance') {
        $summary.limits = @('Receipt verification for the selected candidate and cases.', 'Subjective VISUAL is outside this check.')
        . (Join-Path $PSScriptRoot 'check-candidate-acceptance.ps1')
        $candidate = Test-CandidateAcceptance -ReceiptPath $CandidateReceipt -DllPath $CandidateDll -RunId $CandidateRunId `
            -OfflineCase $CandidateOfflineCase -OfflineStages $CandidateOfflineStages `
            -HostCase $CandidateHostCase -HostStages $CandidateHostStages
        $summary.candidateAcceptance = $candidate
        if (-not $candidate.candidateComplete) {
            $outcome = $candidate.status
            throw "Candidate acceptance $($candidate.status): $($candidate.reason)"
        }
    } elseif ($Mode -eq 'Software') {
        if ("$previousCl" -notmatch '(?i)(?:^|\s)[/-]D\s*NR_NEXUS_TEST_WARP_ONLY(?:\s|$)') {
            $env:CL = ($previousCl + ' /DNR_NEXUS_TEST_WARP_ONLY').Trim()
        }
        $compileInputs = @{BuildProject=$BuildProject; ShaderIncludeDirectory=$ShaderIncludeDirectory}
        $all = if ($ReuseAllOutputDirectory) { [IO.Path]::GetFullPath($ReuseAllOutputDirectory) } else { Join-Path $OutputDirectory 'all' }
        Assert-TestArtifactPath $all
        $originPath = Join-Path $OutputDirectory 'all-origin.json'
        $setup = $compileInputs + @{PythonExecutable=$PythonExecutable;VulkanIncludeDirectory=$VulkanIncludeDirectory}
        @{directory=$all;setup=$setup} | ConvertTo-Json | Set-Content -LiteralPath $originPath -Encoding utf8
        if (-not $ReuseAllOutputDirectory) {
            $arguments = @{Suite=@('all');SoftwareOnly=$true;UiPreview='None';OutputDirectory=$all
                RetentionMode='Standard';DevControlMode='Off';OrdinaryAllOnly=$true}
            if ($PythonExecutable) { $arguments.PythonExecutable = $PythonExecutable }
            if ($VulkanIncludeDirectory) { $arguments.VulkanIncludeDirectory = $VulkanIncludeDirectory }
            if ($ResumeFrom -and $sameSetup -and $resumeAll -eq (Join-Path $ResumeFrom 'all')) {
                $oldMarker = Join-Path $resumeAll 'artifact-lifecycle.json'
                if (Test-Path -LiteralPath $oldMarker -PathType Leaf) {
                    $oldAllStatus = (Get-Content -LiteralPath $oldMarker -Raw | ConvertFrom-Json -AsHashtable).status
                    if ($oldAllStatus -ceq 'Failed' -or ($RefreshChangedAll -and $oldAllStatus -ceq 'Passed')) {
                        $arguments.ResumeSoftwareAll = $resumeCandidates
                    }
                }
            }
            if ($resumeCandidates.Count -gt 1 -and !$arguments.ContainsKey('ResumeSoftwareAll')) { $arguments.ResumeSoftwareAll = $resumeCandidates }
            & (Join-Path $PSScriptRoot 'run-tests.ps1') @arguments @compileInputs
        }
        $allState = Get-Content (Join-Path $all 'artifact-lifecycle.json') -Raw | ConvertFrom-Json -AsHashtable
        if ($allState.status -ne 'Passed') { throw 'Suite all has no successful terminal record.' }
        # The recorded compiler inputs below bind each retained result to its
        # actual code and dependencies, including uncommitted fixture fixes.
        & git --no-optional-locks -C $repo diff --quiet $allState.sourceCommit $source -- tools/run-tests.ps1 tests/test-support.ps1
        if ($LASTEXITCODE -ne 0) { throw 'Suite all runner changed; run a fresh all precheck.' }
        $partialAllSuites = @{}
        $partialAllProofs = @{}
        $partialAllCheckpoint = $null
        $partialAllOrigin = $null
        $partialAllRecord = Join-Path $all 'resumed-suites.json'
        if (Test-Path -LiteralPath $partialAllRecord -PathType Leaf) {
            $partial = Get-Content -LiteralPath $partialAllRecord -Raw | ConvertFrom-Json -AsHashtable
            $partialAllSuites = $partial.suites
            $partialAllProofs = $partial['proofs']
            $partialAllCheckpoint = if ($partial['checkpoints']) { @($partial.checkpoints) } else { @($partial.checkpoint) }
            $partialAllOrigin = Get-ReleaseAllResumeOrigin $partialAllCheckpoint $repo $setup
        }
        $uiOrigin = $null
        $originalUi = if ($partialAllSuites['ui']) { $partialAllSuites['ui'] } else { Join-Path $all 'ui' }
        $uiDirectory = $originalUi
        $originalFg = if ($partialAllSuites['fg-native']) { $partialAllSuites['fg-native'] } else { Join-Path $all 'fg-native' }
        $bridgeDirectory = if ($partialAllSuites['bridge-motion']) { $partialAllSuites['bridge-motion'] } else { Join-Path $all 'bridge-motion' }
        $fgDirectory = $originalFg
        if (!$RefreshFg -and $resumeFg -and $all -eq $resumeAll) {
            Assert-TestArtifactPath $resumeFg
            $fgDirectory = $resumeFg
        }
        if ($RefreshFg) {
            $fgRoot = Join-Path $OutputDirectory 'refreshed-fg'
            # No NativeCase: preserve the default groups before additions.
            & (Join-Path $PSScriptRoot 'run-tests.ps1') -Suite fg-native -DevControlMode Off -SoftwareOnly -UiPreview None -OutputDirectory $fgRoot @compileInputs
            $fgDirectory = Join-Path $fgRoot 'fg-native'
        }
        if ($RefreshUi) {
            if (!$ReuseAllOutputDirectory -or !$ResumeFrom) { throw '-RefreshUi requires a completed All checkpoint via -ResumeFrom.' }
            $uiOrigin = Get-ReleaseUiRefreshOrigin $repo $allState.sourceCommit $source
            $compiler = Get-ReleaseUiCompilerIdentity
            foreach ($directory in @($fgDirectory, (Join-Path $all 'bridge-motion'))) {
                $build = Get-Content -LiteralPath (Join-Path $directory 'result.json') -Raw | ConvertFrom-Json -AsHashtable
                Assert-ReleaseUiCompilerIdentity $build.buildIdentity $compiler
            }
            $uiOrigin['compiler'] = $compiler
            $uiOrigin['setup'] = $setup
            $uiRoot = Join-Path $OutputDirectory 'refreshed-ui'
            $selectors = @('NR_NEXUS_UI_SNAPSHOTS','NR_NEXUS_DOC_CAPTURES','NR_NEXUS_ADAPTIVE_UI_ONLY',
                'NR_NEXUS_DEV_CONTROL_ONLY','NR_NEXUS_MONITOR_SESSION_ONLY','NR_NEXUS_STAGE_REENTRY_UI_ONLY',
                'NR_NEXUS_STAGE_SWITCH_UI_ONLY','NR_NEXUS_MONITOR_PERFORMANCE','NR_NEXUS_PROFILE_MENU_COST','NR_NEXUS_UX_REPRO')
            $oldSelectors = @{}
            try {
                foreach ($key in $selectors) {
                    $oldSelectors[$key] = [Environment]::GetEnvironmentVariable($key,'Process')
                    Remove-Item -LiteralPath "Env:$key" -ErrorAction SilentlyContinue
                    if (Test-Path -LiteralPath "Env:$key") { throw "UI selector remained set: $key." }
                }
                & (Join-Path $PSScriptRoot 'run-tests.ps1') -Suite ui -SoftwareOnly -UiPreview None -OutputDirectory $uiRoot @compileInputs
            } finally {
                foreach ($key in $oldSelectors.Keys) {
                    if ($null -eq $oldSelectors[$key]) { Remove-Item -LiteralPath "Env:$key" -ErrorAction SilentlyContinue }
                    else { Set-Item -LiteralPath "Env:$key" -Value $oldSelectors[$key] }
                }
            }
            $uiDirectory = Join-Path $uiRoot 'ui'
            Assert-ReleaseUiSuiteReceipts $uiDirectory
        }
        @{directory=$all;fgDirectory=$fgDirectory;setup=$setup} | ConvertTo-Json | Set-Content -LiteralPath $originPath -Encoding utf8
        $differentFg = $fgDirectory -ne $originalFg
        $differentUi = $uiDirectory -ne $originalUi
        # A refreshed suite replaces the old origin, including when All
        # itself had reused it. Verify and report only the selected suite.
        if ($differentFg) { [void]$partialAllSuites.Remove('fg-native') }
        if ($differentUi) { [void]$partialAllSuites.Remove('ui') }
        $verified = @{}
        $checkoutEquivalent = @{}
        $cleanedFixtureOutputs = @{}
        $pairReaderPath = Join-Path $PSScriptRoot 'check-release-experiment-parity.ps1'
        $pairReaderHashes = if ($ReuseAllOutputDirectory) { @(Get-ReleasePairReaderHashes $repo $allState.sourceCommit) } else { @() }
        $partialManifestPaths = @{}
        $inputFiles = @(Get-ChildItem -LiteralPath $all -Filter '*inputs.json' -File -Recurse | Where-Object {
            (!$differentFg -or $_.DirectoryName -ne $originalFg) -and
                (!$differentUi -or ($_.DirectoryName -ne $originalUi -and
                    !$_.DirectoryName.StartsWith($originalUi + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)))
        })
        foreach ($suite in $partialAllSuites.Keys) {
            $dir = $partialAllSuites[$suite]
            Assert-TestArtifactPath $dir
            if ($suite -cnotmatch '^[a-z][a-z0-9-]*$' -or $suite -cne (Split-Path $dir -Leaf)) {
                throw "Resumed All suite key differs from its original directory: $suite"
            }
            $suiteOrigin = @($partialAllOrigin | Where-Object { (Join-Path $_.path $suite) -ieq $dir } | Select-Object -First 1)
            if (!$suiteOrigin) { throw "Unusable resumed All suite origin: $dir" }
            $suiteOrigin = $suiteOrigin[0].Clone(); $suiteOrigin['allowRunnerExecution'] = [bool]$partialAllProofs[$suite].arguments
            if (!$partialAllProofs -or !$partialAllProofs[$suite] -or $dir -ine (Read-ReleaseAllPassedSuite -Origin $partialAllOrigin -Suite $suite -Verified $verified -Proof $partialAllProofs[$suite] -SelectedPath $dir)) { throw "Resumed All proof differs: $suite" }
            foreach ($manifest in Get-ChildItem -LiteralPath $dir -Filter '*inputs.json' -File -Recurse) {
                $partialManifestPaths[$manifest.FullName] = $suiteOrigin
                $inputFiles += $manifest
            }
        }
        if ($differentFg) { $inputFiles += Get-Item (Join-Path $fgDirectory 'inputs.json') }
        if ($differentUi) { $inputFiles += @(Get-ChildItem -LiteralPath $uiDirectory -Filter '*inputs.json' -File -Recurse) }
        foreach ($file in $inputFiles) {
            $data = Get-Content -LiteralPath $file.FullName -Raw | ConvertFrom-Json -AsHashtable
            $inputs = if ($data -is [Collections.IDictionary]) { $data['inputs'] } else { $data }
            if ($partialManifestPaths[$file.FullName]) {
                if (!(Test-ReleaseAllManifestInputs @($inputs) $verified $partialManifestPaths[$file.FullName] $file.FullName)) { throw "Resumed All inputs changed: $($file.FullName)" }
                continue
            }
            foreach ($inputRecord in $inputs) {
                if (-not $inputRecord.path -or -not $inputRecord.sha256) { throw "Unsupported input record: $($file.Name)" }
                if (!(Test-Path -LiteralPath $inputRecord.path -PathType Leaf)) {
                    $manifestOrigin = $partialManifestPaths[$file.FullName]
                    $inputCommit = if ($manifestOrigin) { $manifestOrigin.commit } else { $allState.sourceCommit }
                    $cleaned = Get-ReleaseAllCleanedFixtureOutput $file.FullName $inputRecord $inputCommit
                    if (!$cleaned) { throw "Suite all input missing: $($inputRecord.path)" }
                    $cleanedFixtureOutputs[$inputRecord.path] = $cleaned
                    continue
                }
                if (-not $verified.ContainsKey($inputRecord.path)) {
                    $verified[$inputRecord.path] = (Get-FileHash -LiteralPath $inputRecord.path).Hash
                }
                if ($verified[$inputRecord.path] -ne $inputRecord.sha256) {
                    if ($inputRecord.path -ieq $pairReaderPath -and $inputRecord.sha256 -in $pairReaderHashes) { continue }
                    $manifestOrigin = $partialManifestPaths[$file.FullName]
                    if ($manifestOrigin -and $inputRecord.path -ieq $manifestOrigin.runnerPath -and
                        $inputRecord.sha256 -in $manifestOrigin.runnerHashes) { continue }
                    # A branch checkout can turn the same committed LF input
                    # into CRLF. Accept only these exact blob-derived bytes;
                    # external dependencies and other changes still fail.
                    if (-not $checkoutEquivalent.ContainsKey($inputRecord.path)) {
                        $relative = [IO.Path]::GetRelativePath($repo, $inputRecord.path).Replace('\','/')
                        if ($relative.StartsWith('../') -or [IO.Path]::IsPathRooted($relative)) {
                            throw "Suite all input changed: $($inputRecord.path)"
                        }
                        $gitBlob = [Diagnostics.Process]::new()
                        $gitBlob.StartInfo = [Diagnostics.ProcessStartInfo]::new('git')
                        $gitBlob.StartInfo.WorkingDirectory = $repo
                        $gitBlob.StartInfo.UseShellExecute = $false
                        $gitBlob.StartInfo.CreateNoWindow = $true
                        $gitBlob.StartInfo.RedirectStandardOutput = $true
                        $gitBlob.StartInfo.RedirectStandardError = $true
                        foreach ($argument in @('cat-file','blob',"$($allState.sourceCommit):$relative")) { $gitBlob.StartInfo.ArgumentList.Add($argument) }
                        $bytes = [IO.MemoryStream]::new()
                        try {
                            [void]$gitBlob.Start()
                            $gitBlob.StandardOutput.BaseStream.CopyTo($bytes)
                            $gitError = $gitBlob.StandardError.ReadToEnd()
                            $gitBlob.WaitForExit()
                            if ($gitBlob.ExitCode -ne 0) { throw "Cannot verify source input: $relative ($gitError)" }
                            $blob = $bytes.ToArray()
                        } finally { $bytes.Dispose(); $gitBlob.Dispose() }
                        $utf8 = [Text.UTF8Encoding]::new($false, $true)
                        $blobText = $utf8.GetString($blob)
                        if ($blobText.Contains("`r") -or $blobText.Contains([char]0)) { throw "Input is not a committed LF text file: $relative" }
                        $hashes = @([Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($blob)),
                            [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($utf8.GetBytes($blobText.Replace("`n","`r`n")))))
                        if ($verified[$inputRecord.path] -notin $hashes) { throw "Suite all input changed: $($inputRecord.path)" }
                        $checkoutEquivalent[$inputRecord.path] = $hashes
                    }
                    if ($inputRecord.sha256 -notin $checkoutEquivalent[$inputRecord.path]) { throw "Suite all recorded input differs from source: $($inputRecord.path)" }
                }
            }
        }
        $summary['allEvidence'] = @{directory=$all;sourceCommit=$allState.sourceCommit;reused=[bool]$ReuseAllOutputDirectory;verifiedInputs=$verified.Count;cleanedFixtureOutputs=@($cleanedFixtureOutputs.Values);checkoutLineEndingsOnly=@($checkoutEquivalent.Keys);fgDirectory=$fgDirectory;refreshedFg=[bool]$RefreshFg;uiDirectory=$uiDirectory;refreshedUi=[bool]$RefreshUi;uiRefreshOrigin=$uiOrigin;resumedSuites=$partialAllSuites}
        $required = @('report','ui','presets','unicode-input','branding','native','sdr-policy','lastgasp',
            'hdr-policy','scope','config','constants','control-mask','control-mask-execution','vulkan-control-mask',
            'fg-xefg','fg-native','lifecycle','bridge-motion','stage-plan','edit-reuse-policy',
            'present-frame-policy','capability-policy','adaptive-resolution','copy-slots')
        $reusableSuites = @{}
        foreach ($suite in $required) {
            $directory = if ($suite -eq 'fg-native') { $fgDirectory } elseif ($suite -eq 'ui') { $uiDirectory }
                elseif ($partialAllSuites[$suite]) { $partialAllSuites[$suite] } else { Join-Path $all $suite }
            $state = Get-Content (Join-Path $directory 'artifact-lifecycle.json') -Raw | ConvertFrom-Json -AsHashtable
            if ($state.status -ne 'Passed' -or ($suite -ceq 'ui' -and $differentUi -and $state.sourceCommit -cne $source)) {
                throw "Suite did not complete at the expected source: $suite"
            }
            $checks.Add(@{name="all/$suite";status='Passed';sourceCommit=$state.sourceCommit;evidence=$directory})
            if ($state.sourceCommit -ceq $source -or ($uiOrigin -and $state.sourceCommit -ceq $uiOrigin.commit)) {
                $reusableSuites[$suite] = $directory
            }
        }
        foreach ($suite in @($corePlan.suites + 'update' + 'update-lifecycle' | Select-Object -Unique)) {
            if (!$reusableSuites[$suite]) { $reusableSuites[$suite] = Join-Path $all $suite }
        }
        foreach ($suite in $partialAllSuites.Keys) { $reusableSuites[$suite] = $partialAllSuites[$suite] }
        $vulkan = $checks | Where-Object name -EQ 'all/vulkan-control-mask'
        $vulkan.status = 'NotRun'
        $vulkan['reason'] = 'Build passed; execution requires native Vulkan GPU/loader.'
        foreach ($case in @('test','f5-mixed','control-mask','adaptive-fg-service','adaptive-inline','present-guide-models')) {
            if (-not (Test-Path (Join-Path $fgDirectory "$case.stdout.log"))) { throw "Default FG group is missing: $case" }
        }
        $defaultLog = Get-Content (Join-Path $fgDirectory 'test.stdout.log') -Raw
        if ($defaultLog -notmatch 'D3D12 debug layer: enabled' -or $defaultLog -notmatch 'errors=0') {
            throw 'Required default FG Debug Layer/InfoQueue validation is absent; not a passed graphics-state check.'
        }
        $extra = Initialize-TestOutput (Join-Path $OutputDirectory 'independent')
        $plan = @(@($nativeCases + $corePlan.fgCases | Select-Object -Unique) | ForEach-Object { @{name="fg/$_";log="fg-$_";exe=(Join-Path $fgDirectory 'fg_native_tests.exe');arguments=@("--$_");evidence=$(if ($_ -in @('source-lifecycle','native-reflex-shared-sleep')) {'CPU'} else {'WARP+MOCK'})} })
        $plan += @($bridgeCases | ForEach-Object { @{name="bridge/$_";log="bridge-$_";exe=(Join-Path $bridgeDirectory 'd3d11_bridge_motion_tests.exe');arguments=@('--warp',"--$_");evidence='WARP+MOCK'} })
        foreach ($case in $plan) { $checks.Add(@{name=$case.name;status='NotRun';reason='not reached';evidence=$case.evidence}) }
        $reusableCases = @{}
        $runnerHashes = @((Get-FileHash -LiteralPath $PSCommandPath).Hash,
            (Get-FileHash -LiteralPath (Join-Path $repo 'tests/test-support.ps1')).Hash)
        # The case fingerprint binds exact executable/manifest bytes, argv and
        # environment. Recover each predecessor's actual runner hash, rather
        # than invalidating a completed case because orchestration changed.
        $priorRunners = @(foreach ($checkpointRoot in $resumeCandidates) {
            try {
                $resultFile = Join-Path $checkpointRoot 'result.json'
                $record = if (Test-Path -LiteralPath $resultFile -PathType Leaf) {
                    Get-Content -LiteralPath $resultFile -Raw | ConvertFrom-Json -AsHashtable
                } else {
                    # An interrupted aggregate can still contain completed
                    # individual checkpoints with exact fingerprint/log hashes.
                    $state = Get-Content -LiteralPath (Join-Path $checkpointRoot 'artifact-lifecycle.json') -Raw | ConvertFrom-Json -AsHashtable
                    if ([IO.Path]::GetFileName($state.entry) -cne 'run-release-preflight.ps1' -or
                        !(Test-Path -LiteralPath (Join-Path $checkpointRoot 'all-origin.json') -PathType Leaf)) { continue }
                    @{sourceCommit=$state.sourceCommit;mode='Software';checks=@();entrySha256=$null}
                }
                if ($record.sourceCommit -cnotmatch '^[0-9a-f]{40}$' -or $record.mode -cne 'Software') { continue }
                & git --no-optional-locks -C $repo merge-base --is-ancestor $record.sourceCommit $source
                if ($LASTEXITCODE -ne 0) { continue }
                $body = Get-ReleaseAllCommitBlob $repo $record.sourceCommit 'tools/run-release-preflight.ps1'
                $text = [Text.Encoding]::UTF8.GetString($body).Replace("`r`n","`n")
                $hashes = @($text,$text.Replace("`n","`r`n") | ForEach-Object { [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($_))) })
                foreach ($hash in @($hashes | Select-Object -Unique)) {
                    if (!$record.entrySha256 -or $hash -ceq $record.entrySha256) { @{root=$checkpointRoot;hash=$hash;checks=$record.checks} }
                }
            } catch { Write-Host "Ignoring incomplete independent checkpoint: $checkpointRoot" }
        })
        $runtimeIdentity = [ordered]@{
            os=[Environment]::OSVersion.VersionString
            architecture=[Runtime.InteropServices.RuntimeInformation]::OSArchitecture.ToString()
            flags=@(Get-ChildItem Env:NR_NEXUS_TEST_* | Where-Object Name -NotIn @('NR_NEXUS_TEST_RETENTION','NR_NEXUS_TEST_KEEP_RAW') |
                Sort-Object Name | ForEach-Object { "$($_.Name)=$($_.Value)" })
        }
        $caseInputs = @{}
        foreach ($case in $plan) {
            $record = $checks | Where-Object name -EQ $case.name
            $caseOutput = Initialize-TestOutput (Join-Path $extra $case.log)
            $record['logs'] = $caseOutput
            try {
                if (!$caseInputs.ContainsKey($case.exe)) {
                    $manifest = Join-Path (Split-Path -Parent $case.exe) 'inputs.json'
                    $caseInputs[$case.exe] = @((Get-FileHash -LiteralPath $case.exe).Hash,
                        (Get-FileHash -LiteralPath $manifest).Hash)
                    $built = (Get-Content -LiteralPath (Join-Path (Split-Path -Parent $case.exe) 'result.json') -Raw |
                        ConvertFrom-Json -AsHashtable).buildIdentity
                    if (!$built -or $built.executableSha256 -cne $caseInputs[$case.exe][0] -or
                        $built.inputsSha256 -cne $caseInputs[$case.exe][1]) {
                        throw "Independent case inputs differ from build receipt: $($case.exe)"
                    }
                }
                $identityJson = ConvertTo-Json -InputObject @($case.name, $case.arguments, $runnerHashes,
                    $runtimeIdentity, $caseInputs[$case.exe]) -Compress -Depth 5
                $fingerprint = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData(
                    [Text.Encoding]::UTF8.GetBytes($identityJson)))
                $record['executableSha256'] = $caseInputs[$case.exe][0]
                $record['inputsSha256'] = $caseInputs[$case.exe][1]
                $record['arguments'] = $case.arguments
                $caseName = $case.name.Substring($case.name.IndexOf('/')+1)
                $suiteDir = Split-Path -Parent $case.exe
                $suiteIdentity = (Get-Content -LiteralPath (Join-Path $suiteDir 'result.json') -Raw | ConvertFrom-Json -AsHashtable).buildIdentity
                $existingLog = Join-Path $suiteDir $(if ($case.name.StartsWith('bridge/')) { "warp-$caseName.stdout.log" } else { "$caseName.stdout.log" })
                if ($suiteIdentity.cases -ccontains $caseName -and $suiteIdentity.mode -ceq 'Off' -and $suiteIdentity.softwareOnly -and (Test-Path -LiteralPath $existingLog -PathType Leaf)) {
                    $record.logs = $suiteDir; $record['stdout'] = $existingLog; $record['stdoutSha256'] = (Get-FileHash -LiteralPath $existingLog).Hash; $record['directSuiteLog'] = $true
                    $record['sourceCommit'] = $suiteIdentity.source.commit; $record['reusedFrom'] = $suiteDir
                    Complete-TestOutput $caseOutput
                    $record.status = 'Passed'; [void]$record.Remove('reason')
                    if ($case.name.StartsWith('fg/')) { $reusableCases[$caseName] = $record }
                    continue
                }
                $checkpoint = $null
                foreach ($priorRunner in $priorRunners) {
                    $oldCase = Join-Path $priorRunner.root "independent/$($case.log)"
                    $priorCase = @($priorRunner.checks | Where-Object { $_.name -ceq $case.name -and $_.status -ceq 'Passed' })
                    if ($priorCase.Count -eq 1 -and $priorCase[0]['checkpointIdentity'] -and $priorCase[0].executableSha256 -ceq $caseInputs[$case.exe][0] -and $priorCase[0].inputsSha256 -ceq $caseInputs[$case.exe][1] -and (ConvertTo-Json -InputObject @($priorCase[0].arguments) -Compress) -ceq (ConvertTo-Json -InputObject @($case.arguments) -Compress)) {
                        $linkedCase = $priorCase[0].logs
                        $linkedRoot = Split-Path -Parent (Split-Path -Parent $linkedCase)
                        $linkedRunner = @($priorRunners | Where-Object root -IEQ $linkedRoot | Select-Object -First 1)
                        if ($linkedRunner) { $oldCase = $linkedCase; $priorRunner = $linkedRunner[0] }
                    }
                    $oldIdentity = ConvertTo-Json -InputObject @($case.name,$case.arguments,
                        @($priorRunner.hash,$runnerHashes[1]),$runtimeIdentity,$caseInputs[$case.exe]) -Compress -Depth 5
                    $oldFingerprint = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($oldIdentity)))
                    $checkpoint = Read-IndependentCheckpoint $oldCase $oldFingerprint
                    if ($checkpoint) { break }
                }
                if ($checkpoint) {
                    $record.logs = $oldCase
                    $record['reusedFrom'] = $oldCase
                    $record['sourceCommit'] = $checkpoint.sourceCommit
                    $record['checkpointIdentity'] = $checkpoint.identity
                } else {
                    Invoke-TestProcess $case.exe $caseOutput 'test' $case.arguments -TimeoutMilliseconds 180000
                    Write-IndependentCheckpoint $caseOutput $fingerprint $source
                    $record['sourceCommit'] = $source
                    $record['checkpointIdentity'] = $fingerprint
                }
                Complete-TestOutput $caseOutput
                $record.status = 'Passed'; [void]$record.Remove('reason')
                if ($case.name.StartsWith('fg/')) { $reusableCases[$case.name.Substring(3)] = $record }
            } catch {
                $record.status = 'Failed'; $record.reason = $_.Exception.Message
                Complete-TestOutput $caseOutput -Outcome Failed
            }
        }
        $extraOutcome = if (@($checks | Where-Object status -EQ 'Failed').Count) {'Failed'} else {'Passed'}
        Complete-TestOutput $extra -Outcome $extraOutcome
        foreach ($name in @('NATIVE_GPU','NATIVE_NGX','same-stage-model-pair','same-stage-mixed-pair')) {
            $checks.Add(@{name=$name;status='NotRun';reason='Requires a separately coordinated native window.'})
        }
        foreach ($name in @('IN_GAME','VISUAL','DEV-only diagnostics/control','HDR format variants')) {
            $checks.Add(@{name=$name;status='NotRun';reason='Outside the selected release preflight scope; no result inferred from other cases.'})
        }
        if ($extraOutcome -eq 'Failed') { throw 'Independent preflight cases failed; see individual results.' }

        function Get-LocalCiFixtureInputs([string]$Entry) {
            $pending = [Collections.Generic.Queue[string]]::new()
            $seen = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
            $pending.Enqueue($Entry)
            while ($pending.Count) {
                $file = [IO.Path]::GetFullPath($pending.Dequeue())
                if (!$file.StartsWith($repo + [IO.Path]::DirectorySeparatorChar,[StringComparison]::OrdinalIgnoreCase) -or
                    !(Test-Path -LiteralPath $file -PathType Leaf)) { return }
                if (!$seen.Add($file)) { continue }
                $text = [IO.File]::ReadAllText($file)
                foreach ($line in @($text -split "\r?\n" | Where-Object { $_ -match '^\s*\.\s+' })) {
                    # Literal dot-source closure of these actual test scripts.
                    if ($line -notmatch '^\s*\.\s+\(Join-Path\s+\$(PSScriptRoot|root|repo)\s+''([^'']+)''\)') { return }
                    $base = if ($Matches[1] -ieq 'PSScriptRoot') { Split-Path -Parent $file } else { $repo }
                    $pending.Enqueue((Join-Path $base $Matches[2]))
                }
            }
            @($seen | ForEach-Object { [IO.Path]::GetRelativePath($repo,$_) })
        }
        foreach ($test in @('evidence','publishing')) {
            $directory = Join-Path $OutputDirectory "ci-$test"
            $entry = Join-Path $repo "tests/run-ci-$test-tests.ps1"
            $fixtureInputs = @(Get-LocalCiFixtureInputs $entry)
            $candidate = $null
            $candidateSource = $source
            if ($fixtureInputs.Count) {
                foreach ($checkpointRoot in $resumeCandidates) {
                    $old = Join-Path $checkpointRoot "ci-$test"
                    try {
                        Assert-TestArtifactPath $old
                        $state = Get-Content -LiteralPath (Join-Path $old 'artifact-lifecycle.json') -Raw | ConvertFrom-Json -AsHashtable
                        $result = Get-Content -LiteralPath (Join-Path $old 'result.json') -Raw | ConvertFrom-Json -AsHashtable
                        if ($state.status -cne 'Passed' -or $state.entry -ine $entry -or $result.status -cne 'Passed' -or !$result.checks.Count) { continue }
                        & git --no-optional-locks -C $repo merge-base --is-ancestor $state.sourceCommit $source
                        if ($LASTEXITCODE -ne 0) { continue }
                        & git --no-optional-locks -C $repo diff --quiet $state.sourceCommit $source -- @fixtureInputs
                        if ($LASTEXITCODE -eq 0) { $candidate=$old; $candidateSource=$state.sourceCommit;break }
                    } catch { continue }
                }
            }
            if (!$candidate) {
                & $entry -OutputDirectory $directory
                $candidate = $directory
            }
            $resultPath = Join-Path $candidate 'result.json'
            $result = Get-Content -LiteralPath $resultPath -Raw | ConvertFrom-Json -AsHashtable
            if ($result.status -cne 'Passed') { throw "Local CI $test tests did not pass." }
            $checks.Add(@{name="ci/$test";status='Passed';sourceCommit=$candidateSource;evidence=$resultPath
                evidenceSha256=(Get-FileHash -LiteralPath $resultPath).Hash;fixtureInputs=$fixtureInputs})
        }
        $core = Join-Path $OutputDirectory 'ci-core'
        # The just-verified complete All may itself be an older orchestration
        # source. Carry its actual origin as well as every reused child origin.
        $coreAllCheckpoints = @($partialAllCheckpoint)
        $currentAllCheckpoint = Split-Path -Parent $all
        $currentAllOriginFile = Join-Path $currentAllCheckpoint 'all-origin.json'
        if ((Test-Path -LiteralPath $currentAllOriginFile -PathType Leaf) -and
            (Get-Content -LiteralPath $currentAllOriginFile -Raw | ConvertFrom-Json).directory -ieq $all) {
            $coreAllCheckpoints = @(@($currentAllCheckpoint) + $coreAllCheckpoints | Where-Object { $_ } | Select-Object -Unique)
        }
        & (Join-Path $PSScriptRoot 'ci-core.ps1') -OutputDirectory $core -ReusableSuites $reusableSuites `
            -ReusableIndependentCases $reusableCases -UiRefreshOriginCommit $(if ($uiOrigin) { $uiOrigin.commit }) `
            -PartialAllCheckpoint $coreAllCheckpoints -VerifiedAllDirectory $all -VerifiedAllCommit $allState.sourceCommit -PartialAllSetup $setup -PartialAllProofs $partialAllProofs `
            -RefreshChangedInputs:$RefreshChangedAll -FinalizationSuiteDirectory $FinalizationSuiteDirectory -ResumeFrom @($resumeCandidates | ForEach-Object { Join-Path $_ "ci-core" }) -PythonExecutable $PythonExecutable -VulkanIncludeDirectory $VulkanIncludeDirectory @compileInputs
        $corePath = Join-Path $core 'result.json'
        $coreResult = Get-Content -LiteralPath $corePath -Raw | ConvertFrom-Json -AsHashtable
        $tree = (& git --no-optional-locks -C $repo rev-parse 'HEAD^{tree}').Trim()
        if ($coreResult.status -cne 'Passed' -or $coreResult.releaseParity.status -cne 'Passed' -or
            $coreResult.sourceCommit -cne $source -or $coreResult.sourceTree -cne $tree) {
            throw 'Local CI core lacks exact-source Passed parity evidence.'
        }
        $checks.Add(@{name='ci/core';status='Passed';sourceCommit=$source;sourceTree=$tree;evidence=$corePath
            evidenceSha256=(Get-FileHash -LiteralPath $corePath).Hash})
    } else {
        if ($ReuseAllOutputDirectory -or $RefreshUi) { throw 'Native mode does not rerun or consume Suite all.' }
        if ($previousCl -match 'NR_NEXUS_TEST_WARP_ONLY') { throw 'Native mode conflicts with the inherited WARP-only build guard.' }
        $summary['softwareDefaultGroups'] = 'NotRun in this native branch; use the separate Software result.'
        $arguments = @{Suite=@('fg-native');OutputDirectory=(Join-Path $OutputDirectory 'native');RetentionMode='Standard'}
        if ($Mode -eq 'NativeGpu') {
            # Compile once, then keep separate receipts for the existing core,
            # pre-FG and copy-chain cases affected by the release fixes.
            $arguments.BuildOnly = $true
            $hardwareCases = @('native-full-hardware','native-prefg-resolution-hardware','present-chain-hardware')
            foreach ($case in $hardwareCases) {
                $checks.Add(@{name=$case;status='NotRun';evidence='NATIVE_GPU+MOCK';reason='not started'})
            }
            $hardwareOutcome = 'Failed'
            try {
                & (Join-Path $PSScriptRoot 'run-tests.ps1') @arguments
                $executable = Join-Path $arguments.OutputDirectory 'fg-native/fg_native_tests.exe'
                foreach ($record in $checks) {
                    $caseOutput = Initialize-TestOutput (Join-Path $OutputDirectory $record.name)
                    $record['logs'] = $caseOutput
                    $record['executableSha256'] = (Get-FileHash $executable).Hash
                    try {
                        Invoke-TestProcess $executable $caseOutput 'test' @("--$($record.name)") -TimeoutMilliseconds 180000
                        Complete-TestOutput $caseOutput
                        $record.status='Passed'; [void]$record.Remove('reason')
                    } catch {
                        $record.status='Failed'; $record.reason=$_.Exception.Message
                        Complete-TestOutput $caseOutput -Outcome Failed
                        throw
                    }
                }
                $hardwareOutcome = 'Passed'
            } finally {
                # BuildOnly deliberately retains its registration until its
                # caller has finished consuming the compiled executable.
                foreach ($directory in @((Join-Path $arguments.OutputDirectory 'fg-native'), $arguments.OutputDirectory)) {
                    if (Test-Path (Join-Path $directory 'artifact-lifecycle.json')) {
                        Complete-TestOutput $directory -Outcome $hardwareOutcome
                    }
                }
            }
        } else {
            $fgCase = 'control-mask-native-ngx-fg'
            $resizeCase = 'control-mask-native-ngx-resize'
            $checks.Add(@{name=$fgCase;case=$fgCase;status='NotRun';evidence='NATIVE_GPU+NATIVE_NGX+MOCK_XeFG';
                output=$arguments.OutputDirectory;reason='not reached';
                report=(Join-Path $arguments.OutputDirectory 'fg-native/xefg-inline-handoff-native.json')})
            foreach ($condition in @('full','on-demand')) {
                $name = "adaptive-preparation-cost-$condition"
                $output = Join-Path $OutputDirectory $name
                $directory = Join-Path $output 'fg-native'
                $checks.Add(@{name=$name;case=$resizeCase;condition=$condition;status='NotRun';
                    evidence='NATIVE_GPU+NATIVE_NGX';output=$output;reason='not reached';
                    stdout=(Join-Path $directory "$resizeCase.stdout.log");
                    report=(Join-Path $directory 'adaptive-preparation-cost.json')})
            }
            foreach ($pair in @(@('NativeNgxProjectIdPath',$NativeNgxProjectIdPath),@('NativeNgxSdkLibraryDirectory',$NativeNgxSdkLibraryDirectory),@('NativeNgxRuntimePath',$NativeNgxRuntimePath))) {
                if (-not $pair[1] -or -not (Test-Path -LiteralPath $pair[1])) {
                    $reason = "Native NGX dependency missing: $($pair[0])"
                    foreach ($record in $checks) { $record.reason = $reason }
                    throw $reason
                }
                $arguments[$pair[0]] = $pair[1]
            }
            if (-not $NativeNgxSrRuntimePath -or -not (Test-Path -LiteralPath $NativeNgxSrRuntimePath -PathType Leaf)) {
                $reason = 'Native NGX dependency missing: -NativeNgxSrRuntimePath must point to an existing SR DLL.'
                foreach ($record in $checks) { $record.reason = $reason }
                throw $reason
            }
            $arguments.NativeNgxSrRuntimePath = $NativeNgxSrRuntimePath
            $arguments.DevControlMode = 'Off'
            $previousCost = $env:NR_NEXUS_TEST_RESIZE_PREPARATION_COST
            $fullInput = $null
            foreach ($record in $checks) {
                $arguments.NativeCase = @($record.case)
                $arguments.OutputDirectory = $record.output
                $condition = $record['condition']
                try {
                    if ($condition) { $env:NR_NEXUS_TEST_RESIZE_PREPARATION_COST = $condition }
                    & (Join-Path $PSScriptRoot 'run-tests.ps1') @arguments
                    if ($condition) {
                        $expected = "PASS adaptive-preparation-cost evidence=NATIVE_GPU+NATIVE_NGX condition=$condition levels=3 passes=1 steady_per_tier=24 readbacks=2"
                        if (@(Get-Content -LiteralPath $record.stdout | Where-Object { $_ -ceq $expected }).Count -ne 1) {
                            throw "Expected exactly one '$expected' in $($record.stdout)."
                        }
                        $cost = Get-Content -LiteralPath $record.report -Raw | ConvertFrom-Json -AsHashtable
                        if ($cost['schema'] -cne 'nr-nexus-adaptive-preparation-cost/1' -or $cost['status'] -cne 'Passed' -or
                            $cost['evidence'] -cne 'NATIVE_GPU+NATIVE_NGX' -or $cost['condition'] -cne $condition -or
                            $cost['host_sr'] -cne 'NATIVE_NGX' -or $cost['requested_model'] -cne 'B' -or
                            $cost['passes'] -ne 1 -or $cost['plan']['levels'] -ne 3 -or -not $cost['input']) {
                            throw "Invalid adaptive preparation cost receipt for $condition."
                        }
                        $inputIdentity = ConvertTo-Json -InputObject $cost.input -Depth 8 -Compress
                        if ($condition -eq 'full') { $fullInput = $inputIdentity }
                        elseif ($inputIdentity -cne $fullInput) { throw 'Full and on-demand cost receipts have different inputs.' }
                    } else {
                        $handoff = Get-Content -LiteralPath $record.report -Raw | ConvertFrom-Json -AsHashtable
                        $expectedStages = @('Present', 'Render', 'Present', 'Upscaled', 'Present')
                        if ($handoff -isnot [Collections.IDictionary] -or
                            $handoff['schema'] -cne 'nr-nexus-xefg-inline-handoff/1' -or
                            $handoff['status'] -cne 'Passed' -or $handoff['evidence'] -cne $record.evidence -or
                            $handoff['case'] -cne 'xefg-held-inline-handoff' -or
                            $handoff['phases'] -isnot [array] -or $handoff.phases.Count -ne $expectedStages.Count) {
                            throw 'Native FG requires a Passed xefg-held-inline-handoff report with all five phases.'
                        }
                        if ($handoff['sr_evidence'] -cne 'NATIVE_NGX' -or
                            $handoff['sdk_fg']['on_samples'] -lt 10 -or $handoff['sdk_fg']['off_samples'] -ne 0) {
                            throw 'Native handoff requires real SR and FG held on across all delivered frames.'
                        }
                        $previousSequence = 0L
                        for ($phaseIndex = 0; $phaseIndex -lt $expectedStages.Count; $phaseIndex++) {
                            $phase = $handoff.phases[$phaseIndex]
                            if ($phase -isnot [Collections.IDictionary] -or $phase['stage'] -isnot [string] -or
                                $phase.stage -cne $expectedStages[$phaseIndex] -or $phase['frames'] -isnot [array] -or
                                $phase.frames.Count -ne 2) {
                                throw "Native FG handoff phase $($phaseIndex + 1) must be $($expectedStages[$phaseIndex])."
                            }
                            foreach ($frame in $phase.frames) {
                                if ($frame['accepted_evaluate_sequence'] -le $previousSequence -or
                                    $frame['delivery_complete'] -ne $true -or $frame['readback_complete'] -ne $true -or
                                    $frame['readback_pixels'] -le 0 -or $frame['gpu_fence_healthy'] -ne $true -or
                                    $frame['readback_fence_value'] -le 0 -or
                                    $frame['readback_fence_completed'] -lt $frame.readback_fence_value -or
                                    $frame['sdk_fg_enabled'] -ne $true) {
                                    throw 'Native FG handoff lacks a fresh accepted Evaluate, complete delivery or healthy readback.'
                                }
                                $previousSequence = $frame.accepted_evaluate_sequence
                            }
                        }
                        $nestedDeliveries = $handoff['nested_sr_deliveries']
                        if ($nestedDeliveries -isnot [array] -or $nestedDeliveries.Count -ne 2) {
                            throw 'Native nested SR requires two actual delivered frames.'
                        }
                        $nestedAccepted = 0L
                        $nestedCompleted = 0L
                        foreach ($frame in $nestedDeliveries) {
                            if ($frame -isnot [Collections.IDictionary] -or $frame['delivery'] -cne 'DELIVERED' -or
                                $frame['accepted_evaluate_sequence'] -isnot [long] -or $frame.accepted_evaluate_sequence -le $nestedAccepted -or
                                $frame['completed_group_sequence'] -isnot [long] -or $frame.completed_group_sequence -le $nestedCompleted -or
                                $frame['readback_pixels'] -isnot [long] -or $frame.readback_pixels -le 0 -or
                                $frame['readback_fence_value'] -isnot [long] -or $frame.readback_fence_value -le 0 -or
                                $frame['readback_fence_completed'] -isnot [long] -or $frame.readback_fence_completed -lt $frame.readback_fence_value -or
                                $frame['gpu_fence_healthy'] -isnot [bool] -or -not $frame.gpu_fence_healthy -or
                                $frame['sdk_fg_enabled'] -isnot [bool] -or -not $frame.sdk_fg_enabled -or
                                $frame['outer_enhanced_output_matches'] -isnot [bool] -or -not $frame.outer_enhanced_output_matches) {
                                throw 'Native nested SR requires distinct accepted and completed sequences with healthy delivered readback and matching outer output.'
                            }
                            $nestedAccepted = $frame.accepted_evaluate_sequence
                            $nestedCompleted = $frame.completed_group_sequence
                        }
                        $nestedFailure = $handoff['nested_sr_failure']
                        if ($nestedFailure -isnot [Collections.IDictionary] -or
                            $nestedFailure['evidence'] -cne 'NATIVE_GPU+MOCK_SR_FAILURE' -or
                            $nestedFailure['nr_evaluate_count'] -isnot [long] -or $nestedFailure.nr_evaluate_count -ne 0 -or
                            $nestedFailure['new_completed_groups'] -isnot [long] -or $nestedFailure.new_completed_groups -ne 0 -or
                            $nestedFailure['output_unchanged'] -isnot [bool] -or -not $nestedFailure.output_unchanged) {
                            throw 'Native nested SR failure must preserve output with zero NR Evaluate and zero new completed groups.'
                        }
                        $nestedSourceOutput = $handoff['nested_source_output']
                        if ($nestedSourceOutput -isnot [Collections.IDictionary] -or $nestedSourceOutput['status'] -cne 'NotRun' -or
                            $nestedSourceOutput['reason'] -isnot [string] -or [string]::IsNullOrWhiteSpace($nestedSourceOutput.reason)) {
                            throw 'Native nested SourceOutput must remain NotRun with its reported format limitation.'
                        }
                        $record.stages = @($handoff.phases | ForEach-Object stage)
                        $record.nestedSrDeliveries = $nestedDeliveries
                        $record.nestedSrFailure = $nestedFailure
                        $record.nestedSourceOutput = $nestedSourceOutput
                    }
                    $record.reportSha256 = (Get-FileHash -LiteralPath $record.report).Hash
                    $caseDirectory = Join-Path $record.output 'fg-native'
                    $archive = Archive-NativeExecutable $caseDirectory
                    $record.executable = $archive.executable
                    $record.frozenInputsManifest = $archive.frozenInputsManifest
                    $record.status = 'Passed'
                    [void]$record.Remove('reason')
                } catch {
                    $record.status = 'Failed'
                    $record.reason = $_.Exception.Message
                    throw
                } finally {
                    $env:NR_NEXUS_TEST_RESIZE_PREPARATION_COST = $previousCost
                }
            }
        }
    }
    if ((& git --no-optional-locks -C $repo rev-parse HEAD).Trim() -ne $source) { throw 'Source commit changed during preflight.' }
    $outcome = 'Passed'
} catch {
    $summary['error'] = $_.Exception.Message
    throw
} finally {
    $env:CL = $previousCl
    $summary.status = $outcome
    $summary['finishedUtc'] = [DateTimeOffset]::UtcNow.ToString('o')
    $summary | ConvertTo-Json -Depth 8 | Set-Content (Join-Path $OutputDirectory 'result.json') -Encoding utf8
    Complete-TestOutput $OutputDirectory -Outcome $(if ($outcome -eq 'Passed') { 'Passed' } else { 'Failed' })
}
