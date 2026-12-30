[CmdletBinding()]
param(
    [string]$OutputDirectory = (Join-Path (Split-Path $PSScriptRoot -Parent) 'tmp/ci-tests/core'),
    [string]$BuildProject = (Join-Path (Split-Path $PSScriptRoot -Parent) 'build/dlss5.vcxproj'),
    [string]$ShaderIncludeDirectory = (Join-Path (Split-Path $PSScriptRoot -Parent) 'build/dlss5.include'),
    [string]$PythonExecutable,
    [string]$VulkanIncludeDirectory,
    [hashtable]$ReusableSuites = @{},
    [hashtable]$ReusableIndependentCases = @{},
    [switch]$PlanOnly,
    [string[]]$ResumeFrom,
    [switch]$RefreshChangedInputs,
    [string]$FinalizationSuiteDirectory,
    [string]$UiRefreshOriginCommit,
    [string[]]$PartialAllCheckpoint,
    [string]$VerifiedAllDirectory,
    [string]$VerifiedAllCommit,
    [hashtable]$PartialAllSetup = @{},
    [hashtable]$PartialAllProofs = @{},
    [string]$ReShadeArchivePath,
    [string]$ReShadeV3Directory,
    [string]$ReShadeV4Directory,
    [string]$ReShadeV5Directory,
    [string]$ReShadeV6Directory,
    [string]$ReShadeUnmodifiedDirectory
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$repo = Split-Path $PSScriptRoot -Parent
. (Join-Path $repo 'tests/test-support.ps1')
. (Join-Path $PSScriptRoot 'check-release-experiment-parity.ps1')
. (Join-Path $PSScriptRoot 'release-ui-cache.ps1')
. (Join-Path $PSScriptRoot 'release-all-resume.ps1')
$resumeCandidates = @($ResumeFrom | Where-Object { $_ -and (Test-Path -LiteralPath $_ -PathType Container) } | Select-Object -Unique)
$ResumeFrom = if ($resumeCandidates.Count) { $resumeCandidates[0] }
$previousCl = $env:CL
$outcome = 'Failed'
$policySuites = @('edit-reuse-policy','present-frame-policy','capability-policy','adaptive-resolution')
$sceneSuites = @(Get-SceneFeedParitySuites)
$srSuites = @('sr-policy','sr-driver','sr-provider-resolution','sr-ffx-dx12','sr-ffx-vk','sr-fsr2-dx12','sr-fsr2-dx11','sr-fsr2-vk','sr-fsr3-dx11','sr-xess-dx12','sr-xess-vk')
$crossApiSuites = @(Get-CrossApiParitySuites)
$layerViewSuites = @('layer-view','layer-view-native','layer-view-consumed','layer-view-fg-observation')
$suites = @('ui-controller-input') + $layerViewSuites + $crossApiSuites + $sceneSuites + @('scene-upstream','native','sdr-policy','hdr-policy','scope','config','constants','stage-plan') +
    $policySuites + $srSuites + @('driver-limiter-policy','copy-slots','temporal-guides','temporal-submission','standalone-camera','standalone-xefg','standalone-vfg','host-gui-dx12','temporal-media','temporal-opti-ffx','temporal-ffx-vulkan','lifecycle','fg-native','look-motion-ring','update','update-lifecycle')
$explicitOffSuites = @('ui-controller-input') + $layerViewSuites + $crossApiSuites + $sceneSuites + $srSuites + @('fg-native','look-motion-ring','adaptive-resolution','update','update-lifecycle','temporal-guides','temporal-submission','standalone-camera','standalone-xefg','standalone-vfg','temporal-media','temporal-opti-ffx','temporal-ffx-vulkan')
$independentCases = [ordered]@{
    'native-prefg-resolution'='^PASS native-prefg-resolution hardware=0 steady_pairs_observed='
    'present-chain'='^PASS B1 WARP format=DXGI_FORMAT_R8G8B8A8_UNORM source_input='
    'sdr-hdr'='^PASS case=sdr-hdr evidence=WARP\+MOCK$'
    'adaptive-status'='^PASS case=adaptive-status evidence=MOCK$'
    'output-framerate-registration'='^PASS case=output-framerate-registration evidence=WARP\+MOCK dev=0$'
    'output-framerate-sdk'='^PASS output SDK callback ownership and count provenance evidence=MOCK$'
    'native-options-delayed'='^PASS case=native-options-delayed evidence=WARP\+MOCK dev=0$'
    'nr-edit-reuse-contracts-public'='^PASS case=nr-edit-reuse-contracts-public evidence=WARP\+MOCK dev=0$'
    'nr-edit-reuse-render-contracts'='^PASS case=nr-edit-reuse-render-contracts evidence=WARP\+MOCK dev=0$'
    'look-chain-exit'='^PASS case=look-chain-exit evidence=WARP\+MOCK dev=0$'
    'nr-edit-reuse-present-contracts'='^PASS case=nr-edit-reuse-present-contracts evidence=WARP\+MOCK dev=0$'
    'nr-edit-reuse-xefg-contracts'='^PASS case=nr-edit-reuse-xefg-contracts evidence=WARP\+MOCK dev=0$'
}
$adaptiveContractReceipts = @{
    'nr-edit-reuse-render-contracts'='^ADAPTIVE_DELIVERY_RENDER evidence=WARP\+MOCK rejected_sr_color_restored=1 recovered_reset=1$'
    'nr-edit-reuse-present-contracts'=@(
        '^ADAPTIVE_DELIVERY_PRESENT evidence=WARP\+MOCK failed_signal_writes=1 recovered_reset=1 failed_claims=0 application_claims=2 sr_claims=0$'
        '^ADAPTIVE_DELIVERY_PRESENT_NATIVE evidence=WARP\+MOCK failed_signal_writes=1 recovered_reset=1 failed_claims=0 application_claims=2 sr_claims=0$'
        '^ADAPTIVE_PRESENT_HOT_TURN evidence=WARP\+MOCK sdk=1 transient_retained=1 warm_upper=1 deliveries=\d+$'
        '^ADAPTIVE_PRESENT_HOT_TURN evidence=WARP\+MOCK sdk=0 transient_retained=1 warm_upper=1 deliveries=\d+$'
        '^ADAPTIVE_OUTPUT_SOURCE evidence=WARP\+MOCK framed_tags=1 legacy_tags=1 actual_sr=1 release_revoked=1$'
        '^ADAPTIVE_OUTPUT_NGX evidence=WARP\+MOCK stages=Render,Upscaled intermediate=1 full_copy=1 rejected_partial_recording_unsubmitted=1$'
    )
    'nr-edit-reuse-xefg-contracts'='^ADAPTIVE_DELIVERY_XEFG evidence=WARP\+MOCK rejected_proxy=1 restored_anchor=1 late_receipt=ignored$'
}
if ($PlanOnly) {
    $registration = Get-ReleaseParityRegistration -SourceRoot $repo -AllowPending
    $parityCases = @($registration.rows | ForEach-Object { $_.cases })
    $fg = @($parityCases | Where-Object { $_.suite -ceq 'fg-native' -and $_.log -cne 'adaptive-inline' } | ForEach-Object name)
    $bridge = @($parityCases | Where-Object suite -CEQ 'bridge-motion' | ForEach-Object name | Select-Object -Unique)
    return @{suites=@($suites + 'profiles' + 'bridge-motion' | Select-Object -Unique);fgCases=@(@($independentCases.Keys) + $fg | Select-Object -Unique);bridgeCases=$bridge}
}
$OutputDirectory = Initialize-TestOutput $OutputDirectory
$summary = [ordered]@{ schema='nr-nexus-ci-core/1'; status='Running'
    sourceCommit=(& git --no-optional-locks -C $repo rev-parse HEAD)
    sourceTree=(& git --no-optional-locks -C $repo rev-parse 'HEAD^{tree}')
    evidence='STATIC / CPU / MOCK / WARP+MOCK'; suites=$suites; independent=@() }

function Get-CoreCaseReceipt([string]$Case, [string]$Stdout, [string]$Pattern) {
    # A mistyped flag can return zero after running the default FG group.
    $receipts = @(Get-Content -LiteralPath $Stdout | Where-Object { $_ -cmatch $Pattern })
    if ($receipts.Count -ne 1) { throw "Missing or ambiguous receipt for $Case`: $Stdout" }
    return $receipts[0]
}

function Test-CoreSceneDatabase([string]$Directory) {
    # These fixtures own their child processes, local HTTP server or embedded shaders.
    # The editor and binding fixtures use the regular suite compiler below.
    $catalog = Join-Path $repo 'database/scene-feed.json'
    $motion = Join-Path $Directory 'motion'
    & (Join-Path $repo 'tests/scene_motion_rule_tests.ps1') -OutputDirectory $motion | Out-Host
    $pairs = [ordered]@{}
    foreach ($mode in 'ordinary','dev') {
        $dev = $mode -ceq 'dev'
        $store = Join-Path $Directory "store-$mode"
        $update = Join-Path $Directory "update-$mode"
        & (Join-Path $repo 'tests/scene_database_tests.ps1') -OutputDirectory $store -DevControl:$dev | Out-Host
        & (Join-Path $repo 'tests/scene_database_update_tests.ps1') -OutputDirectory $update -DevControl:$dev -CatalogPath $catalog | Out-Host
        $motionLog = Join-Path $motion "$mode.stdout.log"
        $loopback = Join-Path $update 'loopback.stdout.log'
        $pairs[$mode] = [ordered]@{
            catalog = Get-CoreCaseReceipt 'scene database' (Join-Path $store 'catalog.stdout.log') '^PASS scene database$'
            programs = Get-CoreCaseReceipt 'source shader bindings' (Join-Path $store 'cold.stdout.log') '^PASS source shader bindings, startup, read/write and API separation$'
            validation = Get-CoreCaseReceipt 'scene catalog' (Join-Path $update 'validate.stdout.log') '^PASS [1-9][0-9]* catalog checks through the production decoder and validator$'
            update = Get-CoreCaseReceipt 'scene update' $loopback '^PASS local fallback, ETag binding, HTTP, rejection, atomic failure, history and revocations$'
            publication = Get-CoreCaseReceipt 'scene publication' $loopback '^PASS concurrent publication, stale reply, shared lock and retry$'
            motion = Get-CoreCaseReceipt 'scene decode' $motionLog '^MOCK motion\.decode late-load, keyed layouts, invalid recipe, learning, correction and promotion passed$'
            dx11 = Get-CoreCaseReceipt 'scene DX11' $motionLog '^WARP DX11 motion\.decode RG16F signed UV, sparse mask, missing binding and zero audit passed$'
            dx12 = Get-CoreCaseReceipt 'scene DX12' $motionLog '^WARP DX12 Vulkan route, signed UV, sparse source, linked history and zero audit passed$'
        }
    }
    if (($pairs.ordinary | ConvertTo-Json -Compress) -cne ($pairs.dev | ConvertTo-Json -Compress)) {
        throw 'Scene database results differ between ordinary and DEV.'
    }
    # The Manager has one build configuration and reads the same offline snapshot.
    $manager = & (Join-Path $repo 'tools/test-nnm-database.ps1') -OutputRoot $Directory -Snapshot $catalog
    $log = Join-Path $manager[-1] 'result.log'
    return [ordered]@{
        status='Passed'; evidence='CPU / MOCK / WARP / loopback'; builds=$pairs
        manager = Get-CoreCaseReceipt 'NNM database' $log '^PASS offline resource matches distribution$'
    }
}


function Assert-CoreFgReceipt($Case, [string]$Log, [string]$Variant) {
    $id = "$($Case.suite)/$($Case.name)"
    $null = Get-CoreCaseReceipt $id $Log $Case.receipt.Replace('{dev}', $Variant)
    # A partial window/provider run can print a general receipt without exercising every retained route.
    if ($Case.suite -cin @('standalone-xefg','standalone-vfg') -and $Case['existingTrace']) {
        foreach ($scenario in $Case.scenarios) {
            $null = Get-CoreCaseReceipt "$id/$scenario" $Log $Case.expect[$scenario].Replace('{dev}', $Variant)
        }
    }
}

function Resume-CoreParityFinalization {
    param([string]$PriorDirectory, [string]$Repository, $CurrentContext, $Registration, [hashtable[]]$Partial, [hashtable]$CompileInputs)
    if (!$PriorDirectory) { return }
    Assert-TestArtifactPath $PriorDirectory
    $priorPath = Join-Path $PriorDirectory 'result.json'
    if (!(Test-Path -LiteralPath $priorPath -PathType Leaf)) { return }
    $prior = Get-Content -LiteralPath $priorPath -Raw | ConvertFrom-Json -AsHashtable
    # A completed Core run may be carried forward after documentation-only
    # changes. Failed-run recovery still requires the same completed evidence.
    $priorPassed = $prior['status'] -ceq 'Passed' -and $prior['releaseParity'] -and $prior.releaseParity.status -ceq 'Passed'
    $priorFinalizationFailed = $prior['status'] -ceq 'Failed' -and $prior['releaseParity'] -and $prior.releaseParity.status -ceq 'Failed'
    if ($prior['schema'] -cne 'nr-nexus-ci-core/1' -or (!$priorPassed -and !$priorFinalizationFailed) -or
        !$prior.releaseParity.builds['ui'] -or !$prior['candidateReceiptContracts'] -or
        $prior.candidateReceiptContracts.status -cne 'Passed' -or !$prior['lookAccumulation'] -or
        $prior.lookAccumulation.status -cne 'passed' -or @($prior.independent | Where-Object status -CNE 'Passed').Count) { return }
    $previous = [string]$prior.sourceCommit
    if ($previous -cnotmatch '^[0-9a-f]{40}$') { return }
    & git --no-optional-locks -C $Repository merge-base --is-ancestor $previous $CurrentContext.commit
    if ($LASTEXITCODE -ne 0) { return }
    $tree = (& git --no-optional-locks -C $Repository rev-parse "$previous^{tree}").Trim()
    $changed = @(& git --no-optional-locks -C $Repository diff --name-only $previous $CurrentContext.commit)
    $allowedChangedPaths = if ($priorPassed) {
        # Completed-run reuse is deliberately narrower than failed
        # finalization repair: no runtime, runtime-test or registration changes.
        # Staged source-receipt serialization is exercised by the fresh publishing test.
        @('README.md','THIRD_PARTY_NOTICES.md','distribution/NR-Nexus-Quick-Start.txt',
          'docs/BUILD.md','docs/USER_GUIDE.md','tools/ci-core.ps1','tools/release-all-resume.ps1','tests/run-release-ui-cache-tests.ps1',
          'tests/run-ci-publishing-tests.ps1','tests/cross_api/package.ps1','tools/reshade-package/stage.ps1',
          'tools/reshade-package/source-receipt.ps1')
    } else {
        @('README.md','tools/ci-core.ps1','tools/check-release-experiment-parity.ps1','tools/release-experiment-parity.json','tools/release-all-resume.ps1','tools/run-release-preflight.ps1')
    }
    if ($LASTEXITCODE -ne 0 -or $tree -cne $prior.sourceTree) { return }
    $recheck = @($changed | Where-Object {
        $_ -cnotin $allowedChangedPaths -and !($priorPassed -and $_ -cmatch '^docs/releases/[^/]+\.md$')
    })
    foreach ($path in $recheck) {
        if (!$priorPassed -or !(Test-ReleaseAllVfgTrailingBlankRepair $Repository $previous $CurrentContext.commit $path)) { return }
    }
    if (@(git --no-optional-locks -C $Repository status --porcelain=v1 --untracked-files=all).Count) { return }

    $setup = Get-Content -LiteralPath (Join-Path (Split-Path -Parent $PriorDirectory) 'all-origin.json') -Raw | ConvertFrom-Json -AsHashtable
    Assert-ReleaseUiCompileSetup $setup.setup $CompileInputs
    $previousContext = Get-ReleaseUiPriorBuildContext $CurrentContext @{commit=$previous;tree=$tree}
    $ordinary = Get-Content -LiteralPath (Join-Path $PriorDirectory 'ordinary-origins.json') -Raw | ConvertFrom-Json -AsHashtable
    $dev = Get-Content -LiteralPath (Join-Path $PriorDirectory 'dev-origins.json') -Raw | ConvertFrom-Json -AsHashtable
    if ($FinalizationSuiteDirectory) {
        Assert-TestArtifactPath $FinalizationSuiteDirectory
        foreach ($entry in Get-ChildItem -LiteralPath $FinalizationSuiteDirectory -Directory) {
            if ($entry.Name -notin $suites) { throw "Unexpected supplemental suite: $($entry.Name)" }
            $ordinary[$entry.Name] = $entry.FullName
        }
    }
    function Get-CoreFinalizationContext([string]$Directory) {
        Assert-TestArtifactPath $Directory
        $state = Get-Content -LiteralPath (Join-Path $Directory 'artifact-lifecycle.json') -Raw | ConvertFrom-Json -AsHashtable
        if ($state.status -cne 'Passed' -or $state.sourceCommit -cnotmatch '^[0-9a-f]{40}$') {
            throw "Missing exact completed Core receipt: $Directory"
        }
        $commit = $state.sourceCommit
        & git --no-optional-locks -C $Repository merge-base --is-ancestor $commit $CurrentContext.commit
        if ($LASTEXITCODE -ne 0) { throw "Receipt source is not an ancestor: $Directory" }
        $tree = (& git --no-optional-locks -C $Repository rev-parse "$commit^{tree}").Trim()
        Get-ReleaseUiPriorBuildContext $CurrentContext @{commit=$commit;tree=$tree}
    }
    $hashes = @{}
    $readerPath = Join-Path $PSScriptRoot 'check-release-experiment-parity.ps1'
    $reader = @{runnerPath=$readerPath;runnerHashes=@(Get-ReleasePairReaderHashes $Repository $previous)}
    foreach ($suite in $suites) {
        $dir = $ordinary[$suite]
        Assert-TestArtifactPath $dir
        $state = Get-Content -LiteralPath (Join-Path $dir 'artifact-lifecycle.json') -Raw | ConvertFrom-Json -AsHashtable
        if ($state.status -cne 'Passed' -or (Split-Path -Leaf $dir) -cne $suite) {
            throw "Missing prior ordinary suite: $suite."
        }
        $context = Get-CoreFinalizationContext $dir
        if ($ReusableSuites[$suite] -ieq $dir) {
            if ($PartialAllProofs[$suite]) {
                if ($dir -ine (Read-ReleaseAllPassedSuite -Origin $Partial -Suite $suite -Verified $hashes -Proof $PartialAllProofs[$suite] -SelectedPath $dir)) {
                    throw "Unverified selected All suite: $suite."
                }
            } elseif (!(Is-VerifiedAllSuite $suite $dir $state.sourceCommit) -and !(Test-ReleaseAllRunEvidence $dir $suite $state.sourceCommit)) {
                throw "Missing completed All suite: $suite."
            }
            continue
        }
        $origin = @{repository=$Repository;commit=$context.commit;allowRunnerExecution=$true}
        if ($true) {
            if ($suite -cin @('config','constants')) {
                $null = Get-CoreCaseReceipt $suite (Join-Path $dir 'run.log') '^status=passed$'
                $map = Get-Content -LiteralPath (Join-Path $dir 'input-hashes.json') -Raw | ConvertFrom-Json -AsHashtable
                $inputs = @($map.GetEnumerator() | ForEach-Object { @{path=$_.Key;sha256=$_.Value} })
            } elseif ($suite -ceq 'lifecycle') {
                $exit = Get-Content -LiteralPath (Join-Path $dir 'host-exit.json') -Raw | ConvertFrom-Json -AsHashtable
                $null = Get-CoreCaseReceipt $suite (Join-Path $dir 'host.stdout.log') '^[1-9][0-9]* checks, 0 failures; process exit naturally reclaims pinned DLLs$'
                $outputs = @(Get-Content -LiteralPath (Join-Path $dir 'outputs.json') -Raw | ConvertFrom-Json -AsHashtable)
                if ($exit.exit_code -ne 0 -or !(Test-ReleaseAllManifestInputs $outputs $hashes $null)) { throw 'Lifecycle output differs.' }
                $inputs = @(Get-Content -LiteralPath (Join-Path $dir 'inputs.json') -Raw | ConvertFrom-Json -AsHashtable) +
                    @(Get-Content -LiteralPath (Join-Path $dir 'dependency-inputs.json') -Raw | ConvertFrom-Json -AsHashtable)
            } else {
                $record = Get-Content -LiteralPath (Join-Path $dir 'result.json') -Raw | ConvertFrom-Json -AsHashtable
                if ($record.suite -cne $suite -or $record.build -cne 'passed' -or $record.run -cne 'passed') {
                    throw "Missing ordinary suite evidence: $suite."
                }
                $inputs = @(Get-Content -LiteralPath (Join-Path $dir 'inputs.json') -Raw | ConvertFrom-Json -AsHashtable)
            }
            if (!(Test-ReleaseAllManifestInputs $inputs $hashes $origin (Join-Path $dir 'inputs.json'))) { throw "Ordinary suite inputs changed: $suite." }
        }
    }
    $ordinary['bridge-motion'] = if ($prior['reusedBridgeBuild']) { $prior.reusedBridgeBuild.directory } else { Join-Path $PriorDirectory 'bridge-suites/bridge-motion' }
    $ordinary['ui'] = Join-Path $PriorDirectory 'suites/ui'
    $dev['ui'] = Join-Path $PriorDirectory 'dev-suites/ui'
    $suiteNames = @($Registration.rows | ForEach-Object { $_.cases | ForEach-Object { $_.suite } } | Sort-Object -Unique)
    $builds = @{}
    $compiler = Get-ReleaseUiCompilerIdentity
    foreach ($suite in $suiteNames) {
        $off = $ordinary[$suite]; $on = $dev[$suite]
        if (!$off -or !$on) { throw "Missing completed Core paths: $suite." }
        $offContext = Get-CoreFinalizationContext $off
        $onContext = Get-CoreFinalizationContext $on
        if ($suite -ceq 'ui') {
            $pair = [ordered]@{}
            foreach ($mode in 'Off','On') {
                $directory = if ($mode -ceq 'Off') { $off } else { $on }
                $record = Get-Content -LiteralPath (Join-Path $directory 'result.json') -Raw | ConvertFrom-Json -AsHashtable
                $id = $record.buildIdentity
                $manifest = Get-Content -LiteralPath (Join-Path $directory 'inputs.json') -Raw | ConvertFrom-Json -AsHashtable
                if (!(Test-ReleaseAllManifestInputs @($manifest.inputs) $hashes $null)) { throw "Monitor session inputs changed: $mode." }
                $null = Get-CoreCaseReceipt "monitor-session/$mode" (Join-Path $directory 'monitor-session.stdout.log') '^PASS production monitor session evidence cases; checks=[1-9][0-9]*$'
                if ($record.build -cne 'passed' -or $record.run -cne 'passed' -or $id.mode -cne $mode -or
                    $id.cases -cnotcontains 'monitor-session' -or
                    (Get-FileHash -LiteralPath (Join-Path $directory 'ui-menu-tests.exe')).Hash -cne $id.executableSha256) {
                    throw "Missing completed monitor-session $mode identity."
                }
                $pair[$mode] = $id
            }
            if ($pair.Off.executableSha256 -ceq $pair.On.executableSha256) { throw 'Monitor session requires distinct executables.' }
            $builds[$suite] = $pair
        } else {
            try {
                $pair = Assert-ReleaseParityBuildPair $suite $off $on $onContext $offContext $reader.runnerHashes
            } catch {
                # A resumed Core may have separately built a suite without the
                # Vulkan include used by the original All and the DEV batch.
                # If finalization failed on argument parity, verify the actual
                # completed All alternative against DEV instead of repeating
                # the entire pair. Never relax the compiler/evidence checks.
                if (!$priorFinalizationFailed -or $_.Exception.Message -cne
                    "$suite builds require distinct EXEs and matching compiler, source and non-DEV arguments.") { throw }
                $allDirectory = [IO.Path]::GetFullPath($setup.directory)
                Assert-TestArtifactPath $allDirectory
                $allReceipt = Get-Content -LiteralPath (Join-Path $allDirectory 'artifact-lifecycle.json') -Raw | ConvertFrom-Json -AsHashtable
                if ($allReceipt.status -cne 'Passed' -or $allReceipt.sourceCommit -cne $previous) { throw }
                $alternate = Join-Path $allDirectory $suite
                Assert-TestArtifactPath $alternate
                $alternateReceipt = Get-Content -LiteralPath (Join-Path $alternate 'artifact-lifecycle.json') -Raw | ConvertFrom-Json -AsHashtable
                if ($alternateReceipt.status -cne 'Passed' -or $alternateReceipt.sourceCommit -cne $previous) { throw }
                $pair = Assert-ReleaseParityBuildPair $suite $alternate $on $previousContext $previousContext $reader.runnerHashes
                $ordinary[$suite] = $alternate
                Write-Host "Core finalization reused the matching completed All ordinary build: $suite"
            }
            Assert-ReleaseUiCompilerIdentity $pair.Off $compiler
            Assert-ReleaseUiCompilerIdentity $pair.On $compiler
            $builds[$suite] = $pair
        }
    }
    foreach ($suite in $policySuites) {
        $policy = Get-Content -LiteralPath (Join-Path $ordinary[$suite] 'result.json') -Raw | ConvertFrom-Json -AsHashtable
        if ($policy.dependency_policy -cne 'passed') { throw "Missing static dependency isolation: $suite." }
    }
    $devController = Get-Content -LiteralPath (Join-Path $dev['adaptive-resolution'] 'result.json') -Raw | ConvertFrom-Json -AsHashtable
    if ($devController.dependency_policy -cne 'passed') { throw 'DEV controller requires STATIC dependency isolation.' }
    $caseDirs = @{}
    $caseLogs = @{}
    $seen = @{}
    foreach ($case in $independentCases.Keys) {
        # The DEV decision has the same name as the ordinary checkpoint.
        $completed = @($prior.independent | Where-Object {
            $_.name -ceq $case -and $_.executableSha256 -ceq $builds['fg-native'].Off.executableSha256
        })
        $fresh = $ReusableIndependentCases[$case]
        if ($completed.Count -ne 1) {
            throw "Finalization needs the verified independent checkpoint: $case."
        }
        if ($fresh -and $fresh.executableSha256 -cne $completed[0].executableSha256) { throw "Independent EXE differs: $case." }
        $caseDir = $completed[0].logs
        $log = $completed[0].stdout
        Assert-TestArtifactPath $caseDir
        Assert-TestArtifactPath $log
        if ($completed[0].inputsSha256 -cne $builds['fg-native'].Off.inputsSha256 -or
            @($completed[0].arguments).Count -ne 1 -or $completed[0].arguments[0] -cne "--$case") {
            throw "Independent invocation differs: $case"
        }
        $done = Get-Content -LiteralPath (Join-Path $caseDir 'artifact-lifecycle.json') -Raw | ConvertFrom-Json -AsHashtable
        if ($done.status -cne 'Passed') { throw "Independent checkpoint failed: $case" }
        if ($caseDir -ieq $ordinary['fg-native']) {
            if ($log -ine (Join-Path $caseDir "$case.stdout.log") -or $builds['fg-native'].Off.cases -cnotcontains $case) {
                throw "Direct suite case differs: $case"
            }
        } else {
            $checkpoint = Get-Content -LiteralPath (Join-Path $caseDir 'checkpoint.json') -Raw | ConvertFrom-Json -AsHashtable
            if ($checkpoint.sourceCommit -cne $done.sourceCommit -or $log -ine (Join-Path $caseDir 'test.stdout.log')) {
                throw "Independent checkpoint source differs: $case"
            }
            foreach ($name in 'test.stdout.log','test.stderr.log') {
                if ((Get-FileHash -LiteralPath (Join-Path $caseDir $name)).Hash -cne $checkpoint.logs[$name]) {
                    throw "Independent case log changed: $case"
                }
            }
        }
        $caseDirs[$case] = $caseDir
        $caseLogs[$case] = $log
        $seen[$case] = Get-CoreCaseReceipt $case $log $independentCases[$case]
        if ($adaptiveContractReceipts.ContainsKey($case)) { foreach ($pattern in $adaptiveContractReceipts[$case]) { $null = Get-CoreCaseReceipt $case $log $pattern } }
    }
    $bridgeLog = Join-Path $ordinary['bridge-motion'] 'warp-edit-reuse-production.stdout.log'
    $null = Get-CoreCaseReceipt 'bridge-edit-reuse-production' $bridgeLog '^PASS case=bridge-edit-reuse-production evidence=WARP\+MOCK dev=0$'
    $decision = Get-CoreCaseReceipt 'native-present-decision' (Join-Path $dev['fg-native'] 'native-present-decision.stdout.log') '^PASS case=native-present-decision evidence=WARP\+MOCK dev=1$'
    $rows = @(foreach ($row in $Registration.rows) {
        $cases = @(foreach ($case in $row.cases) {
            $pair = $builds[$case.suite]
            if ($pair.On.cases -cnotcontains $case.name) { throw "Missing DEV invocation: $($case.suite)/$($case.name)" }
            $off = if ($case.suite -ceq 'fg-native' -and $caseDirs[$case.name]) { $caseLogs[$case.name] } else {
                if ($pair.Off.cases -cnotcontains $case.name) { throw "Missing ordinary invocation: $($case.suite)/$($case.name)" }
                Join-Path $ordinary[$case.suite] "$($case.log).stdout.log"
            }
            $r = Compare-ReleaseParityCase $row.id $case $off (Join-Path $dev[$case.suite] "$($case.log).stdout.log")
            $r.suite = $case.suite
            $r.ordinaryExeSha256 = $pair.Off.executableSha256
            $r.devExeSha256 = $pair.On.executableSha256
            $r
        })
        @{id=$row.id;status='Passed';cases=$cases}
    })
    $accumulationDir = Join-Path $PriorDirectory 'look-accumulation'
    $accState = Get-Content -LiteralPath (Join-Path $accumulationDir 'artifact-lifecycle.json') -Raw | ConvertFrom-Json -AsHashtable
    $accInputs = Get-Content -LiteralPath (Join-Path $accumulationDir 'inputs.json') -Raw | ConvertFrom-Json -AsHashtable -NoEnumerate
    $accInputs = @($accInputs.GetEnumerator() | ForEach-Object { @{path=$_.Key;sha256=$_.Value} })
    if ($accState.sourceCommit -cne $previous -or $accState.status -cne 'Passed' -or
        !(Test-ReleaseAllManifestInputs @($accInputs) $hashes $null)) { throw 'NR edit accumulation inputs changed.' }
    $result = Get-Content -LiteralPath (Join-Path $PriorDirectory 'look-accumulation/result.json') -Raw | ConvertFrom-Json -AsHashtable
    $log = Join-Path $PriorDirectory 'look-accumulation/warp.log'
    if ($result.status -cne 'passed' -or $result.logSha256 -cne (Get-FileHash -LiteralPath $log).Hash) {
        throw 'NR edit accumulation checkpoint differs from its WARP log.'
    }
    $result['receipt'] = Get-CoreCaseReceipt 'look-accumulation' $log '^PASS NR edit accumulation: CPU motion/publication and [1-9][0-9]* WARP shader cases\. No NGX or game\.$'
    return @{
        previous=$previous;ordinary=$ordinary;dev=$dev;builds=$builds;rows=$rows;prior=$prior;accumulation=$result
        decision=$decision;bridgeLog=$bridgeLog;independent=$seen;caseDirectories=$caseDirs;caseLogs=$caseLogs
    }
}
try {
    $registration = Get-ReleaseParityRegistration -SourceRoot $repo -AllowPending
    $summary['releaseParity'] = [ordered]@{ status='Running'; pending=$registration.pending; rows=@(); builds=@{} }
    if ($registration.pending.Count) {
        $summary.releaseParity.status = 'Pending'
        throw "Release parity migration pending: $($registration.pending -join ', ')."
    }
    $hostRoot = Join-Path $repo '.local/renodx'
    $buildContext = Get-ReleaseParityBuildContext $repo $hostRoot


    $parityCases = @($registration.rows | ForEach-Object { $_.cases })
    $pairedFgCases = @($parityCases | Where-Object suite -CEQ 'fg-native' | ForEach-Object name | Select-Object -Unique)
    $pairedBridgeCases = @($parityCases | Where-Object suite -CEQ 'bridge-motion' | ForEach-Object name | Select-Object -Unique)
    foreach ($case in $parityCases | Where-Object { $_.suite -ceq 'fg-native' -and $_.log -cne 'adaptive-inline' }) {
        $independentCases[$case.name] = $case.receipt.Replace('{dev}', '0')
    }
    $devCases = @($pairedFgCases + 'native-present-decision' | Select-Object -Unique)
    # -SoftwareOnly controls runner selection; the compile guard also rejects
    # any accidental native adapter path inside the existing FG fixtures.
    if ("$previousCl" -notmatch '(?i)(?:^|\s)[/-]D\s*NR_NEXUS_TEST_WARP_ONLY(?:\s|$)') {
        $env:CL = ($previousCl + ' /DNR_NEXUS_TEST_WARP_ONLY').Trim()
    }
    $compileInputs = @{BuildProject=$BuildProject; ShaderIncludeDirectory=$ShaderIncludeDirectory}
    $suiteCompileInputs = $compileInputs.Clone()
    if ($PythonExecutable) { $suiteCompileInputs.PythonExecutable = $PythonExecutable }
    if ($VulkanIncludeDirectory) { $suiteCompileInputs.VulkanIncludeDirectory = $VulkanIncludeDirectory }
    $suiteOutput = Join-Path $OutputDirectory 'suites'
    $devOutput = Join-Path $OutputDirectory 'dev-suites'
    $previousDev = @{}
    $completedRefreshContext = $null
    # A previous Software preflight may have stopped before reaching Core.
    # Only consult its complete-Core refresh receipt if that receipt exists.
    if ($RefreshChangedInputs -and $ResumeFrom -and (Test-Path -LiteralPath (Join-Path $ResumeFrom 'result.json'))) {
        $priorCore = Get-Content -LiteralPath (Join-Path $ResumeFrom 'result.json') -Raw | ConvertFrom-Json -AsHashtable
        $priorCommit = [string]$priorCore.sourceCommit
        if ($priorCore.schema -ceq 'nr-nexus-ci-core/1' -and $priorCore.status -ceq 'Passed' -and
            $priorCore.releaseParity.status -ceq 'Passed' -and $priorCommit -cmatch '^[0-9a-f]{40}$') {
            $priorTree = (& git --no-optional-locks -C $repo rev-parse "$priorCommit^{tree}").Trim()
            & git --no-optional-locks -C $repo merge-base --is-ancestor $priorCommit $buildContext.commit
            if ($LASTEXITCODE -eq 0 -and $priorTree -ceq $priorCore.sourceTree) {
                $changed = @(& git --no-optional-locks -C $repo diff --name-only $priorCommit $buildContext.commit)
                if ($LASTEXITCODE -eq 0 -and !@($changed | Where-Object {
                    $_ -cnotin @('README.md','THIRD_PARTY_NOTICES.md','distribution/NR-Nexus-Quick-Start.txt',
                        'docs/BUILD.md','docs/USER_GUIDE.md','tools/ci-core.ps1','tools/release-all-resume.ps1','tools/run-release-preflight.ps1') -and
                    $_ -cnotmatch '^docs/releases/[^/]+\.md$'
                }).Count -and !@(git --no-optional-locks -C $repo status --porcelain=v1 --untracked-files=all).Count) {
                    $completedRefreshContext = Get-ReleaseUiPriorBuildContext $buildContext @{commit=$priorCommit;tree=$priorTree}
                }
            }
        }
    }
    if ($ResumeFrom) {
        Assert-TestArtifactPath $ResumeFrom
        $previousDevPath = Join-Path $ResumeFrom 'dev-origins.json'
        if (Test-Path -LiteralPath $previousDevPath -PathType Leaf) {
            $previousDev = Get-Content -LiteralPath $previousDevPath -Raw | ConvertFrom-Json -AsHashtable
        }
    }
    $uiPriorContext = $null
    $uiPairs = @{}
    if ($UiRefreshOriginCommit) {
        if (!$ResumeFrom) { throw 'Release UI refresh requires a previous core checkpoint.' }
        $origin = Get-ReleaseUiRefreshOrigin $repo $UiRefreshOriginCommit $summary.sourceCommit
        $uiPriorContext = Get-ReleaseUiPriorBuildContext $buildContext $origin
        $previousAllOrigin = Get-Content -LiteralPath (Join-Path (Split-Path -Parent $ResumeFrom) 'all-origin.json') -Raw | ConvertFrom-Json -AsHashtable
        Assert-ReleaseUiCompileSetup $previousAllOrigin.setup $compileInputs
        $uiCompiler = Get-ReleaseUiCompilerIdentity
        $origin['compiler'] = $uiCompiler
        $origin['setup'] = $compileInputs
        $summary['uiRefreshOrigin'] = $origin
        & (Join-Path $repo 'tests/run-release-ui-cache-tests.ps1')
    }
    function Read-UiUnchangedPair([string]$Suite, [string]$Off, [string]$On) {
        if (!$uiPriorContext -or !$Off -or !$On) { return }
        try {
            Assert-TestArtifactPath $Off
            Assert-TestArtifactPath $On
            foreach ($directory in @($Off,$On)) {
                $state = Get-Content -LiteralPath (Join-Path $directory 'artifact-lifecycle.json') -Raw | ConvertFrom-Json -AsHashtable
                if ($state.status -cne 'Passed' -or $state.sourceCommit -cne $uiPriorContext.commit) { return }
            }
            $pair = Assert-ReleaseParityBuildPair $Suite $Off $On $uiPriorContext
            Assert-ReleaseUiCompilerIdentity $pair.Off $uiCompiler
            Assert-ReleaseUiCompilerIdentity $pair.On $uiCompiler
            foreach ($case in @($parityCases | Where-Object suite -CEQ $Suite)) {
                if ($pair.On.cases -cnotcontains $case.name) {
                    throw "Missing DEV invocation: $($case.name)"
                }
                foreach ($mode in 'Off','On') {
                    if ($mode -ceq 'Off' -and $Suite -ceq 'fg-native' -and $independentCases.Contains($case.name)) { continue }
                    if ($mode -ceq 'Off' -and $pair.Off.cases -cnotcontains $case.name) { throw "Missing ordinary invocation: $($case.name)" }
                    $directory = if ($mode -ceq 'Off') { $Off } else { $On }
                    $variant = if ($mode -ceq 'Off') { '0' } else { '1' }
                    $log = Join-Path $directory "$($case.log).stdout.log"
                    Assert-CoreFgReceipt $case $log $variant
                }
            }
            if ($Suite -ceq 'fg-native') {
                $null = Get-CoreCaseReceipt 'native-present-decision' (Join-Path $On 'native-present-decision.stdout.log') '^PASS case=native-present-decision evidence=WARP\+MOCK dev=1$'
            }
            return @{off=$Off;on=$On}
        } catch { Write-Host ('Re-running {0}: {1}' -f $Suite,$_.Exception.Message) }
    }
    $partialAll = $null
    $partialVerified = @{}
    if ($PartialAllCheckpoint) {
        $partialAll = Get-ReleaseAllResumeOrigin $PartialAllCheckpoint $repo $PartialAllSetup
    }
    if ($VerifiedAllDirectory) {
        Assert-TestArtifactPath $VerifiedAllDirectory
        $allState = Get-Content -LiteralPath (Join-Path $VerifiedAllDirectory 'artifact-lifecycle.json') -Raw | ConvertFrom-Json -AsHashtable
        if ($allState.status -cne 'Passed' -or $allState.sourceCommit -cne $VerifiedAllCommit) { throw 'Verified All receipt differs.' }
        & git --no-optional-locks -C $repo merge-base --is-ancestor $VerifiedAllCommit $summary.sourceCommit
        if ($LASTEXITCODE -ne 0) { throw 'Verified All source is not an ancestor.' }
        & git --no-optional-locks -C $repo diff --quiet $VerifiedAllCommit $summary.sourceCommit -- tools/run-tests.ps1 tests/test-support.ps1
        if ($LASTEXITCODE -ne 0) { throw 'Verified All execution runner differs.' }
    }
    function Is-VerifiedAllSuite([string]$Suite,[string]$Directory,[string]$Commit) {
        return ($VerifiedAllDirectory -and $Commit -ceq $VerifiedAllCommit -and
            $Directory -ieq (Join-Path $VerifiedAllDirectory $Suite))
    }
    # Profile persistence uses a second process to verify the saved slots.
    # Keep these CPU receipts separate from the two monitor-session builds.
    $profileDirectory = $ReusableSuites['profiles']
    if ($profileDirectory -and (!(Test-Path -LiteralPath (Join-Path $profileDirectory 'artifact-lifecycle.json')) -or (Get-Content -LiteralPath (Join-Path $profileDirectory 'artifact-lifecycle.json') -Raw | ConvertFrom-Json).status -cne 'Passed')) { $profileDirectory = $null }
    if (!$profileDirectory) {
        $profileDirectory = Join-Path $OutputDirectory 'profiles'
        & (Join-Path $repo 'tests/run-profile-store-tests.ps1') -OutputDirectory $profileDirectory
    }
    $summary['pipelineProfiles'] = @{
        status='Passed'; evidence='CPU'
        store=(Get-CoreCaseReceipt 'profiles/store' (Join-Path $profileDirectory 'test.stdout.log') '^[1-9][0-9]* profile store checks passed$')
        restore=(Get-CoreCaseReceipt 'profiles/restore' (Join-Path $profileDirectory 'restore.stdout.log') '^[1-9][0-9]* fresh process checks passed$')
    }
    # A changed-input refresh must use per-suite validation and recompilation
    # rather than requiring the old, complete Core proof to remain equivalent.
    $finalization = if (!$RefreshChangedInputs) { try { Resume-CoreParityFinalization $ResumeFrom $repo $buildContext $registration $partialAll $compileInputs } catch { Write-Host "Using per-case parity evidence: $($_.Exception.Message)" } }
    if ($FinalizationSuiteDirectory -and !$finalization) { throw 'Completed Core finalization could not verify its original evidence; no tests have been restarted.' }
    if ($finalization) {
        foreach ($name in 'candidateReceiptContracts','presentMonMetrics','presentMonSession','crossApiDisplayInputs',
            'crossApiComponents','sceneDatabase','nativeSlHdrFrontend','fgHdrTransport','hdrHostGuiFrontend','presentFrameTrace') {
            if (!$finalization.prior[$name]) { throw "Missing completed Core evidence: $name" }
            $summary[$name] = $finalization.prior[$name]
        }
        foreach ($name in 'candidateReceiptContracts','presentMonMetrics','presentMonSession','crossApiComponents','sceneDatabase',
            'nativeSlHdrFrontend','fgHdrTransport','hdrHostGuiFrontend') {
            if ($summary[$name].status -cne 'Passed') { throw "Prior Core evidence failed: $name" }
        }
        $summary['finalizationOrigin'] = @{directory=$ResumeFrom;sourceCommit=$finalization.previous}
        $summary['reusedSuites'] = $finalization.ordinary
        $summary['reusedDevSuites'] = $finalization.dev
        $summary['lookAccumulation'] = $finalization.accumulation
        $fg = $finalization.ordinary['fg-native']
        $summary['adaptiveInlineReceipt'] = Get-CoreCaseReceipt 'adaptive-inline' (Join-Path $fg 'adaptive-inline.stdout.log') '^PASS case=adaptive-inline evidence=WARP\+MOCK dev=0$'
        $summary['adaptiveFgServiceReceipt'] = Get-CoreCaseReceipt 'adaptive-fg-service' (Join-Path $fg 'adaptive-fg-service.stdout.log') '^PASS adaptive single/dual-color two-Pass Service evidence=WARP\+MOCK frames=[0-9]+ source_successes=[0-9]+ model_calls=[0-9]+ preparation_calls=[0-9]+ preparation_failures=[0-9]+$'
        $summary.independent = @(foreach ($case in $independentCases.Keys) {
            $priorCase = @($finalization.prior.independent | Where-Object {
                $_.name -ceq $case -and $_.executableSha256 -ceq $finalization.builds['fg-native'].Off.executableSha256
            })
            if ($priorCase.Count -ne 1 -or $priorCase[0].receipt -cne $finalization.independent[$case]) { throw "Core case checkpoint differs: $case." }
            $priorCase[0].logs = $finalization.caseDirectories[$case]
            $priorCase[0].reused = $true
            $priorCase[0]
        })
        $bridge = @($finalization.prior.independent | Where-Object name -CEQ 'bridge-edit-reuse-production')
        if ($bridge.Count -ne 1 -or $bridge[0].executableSha256 -cne $finalization.builds['bridge-motion'].Off.executableSha256) {
            throw 'Bridge receipt differs.'
        }
        $summary.independent += $bridge[0]
        $summary.independent += @{name='native-present-decision';status='Passed';evidence='WARP+MOCK';
            receipt=$finalization.decision;executableSha256=$finalization.builds['fg-native'].On.executableSha256}
        $caseDirs = $finalization.caseDirectories
        $summary['presentFrameTrace'] = & (Join-Path $PSScriptRoot 'check-present-frame-traces.ps1') -OrdinaryLog (Join-Path $caseDirs['nr-edit-reuse-present-contracts'] 'test.stdout.log') -XefgLog (Join-Path $caseDirs['nr-edit-reuse-xefg-contracts'] 'test.stdout.log')
        $summary['inlineFrameTrace'] = & (Join-Path $PSScriptRoot 'check-inline-frame-traces.ps1') -PublicLog $finalization.caseLogs['nr-edit-reuse-contracts-public'] -BridgeLog $finalization.bridgeLog
        $summary.releaseParity.builds = $finalization.builds
        $summary.releaseParity.rows = $finalization.rows
        $summary.releaseParity.status = 'Passed'
        $outcome = 'Passed'
        Write-Host 'Finalized the prior Core builds and cases after rechecking their inputs and receipts.'
        return
    }
    $candidateReceiptChecks = @(& (Join-Path $repo 'tests/candidate_acceptance_tests.ps1'))
    $candidateReceipt = @($candidateReceiptChecks | Where-Object {
        $_ -is [string] -and $_ -cmatch '^PASS candidate acceptance: [1-9][0-9]* receipt negatives, input drift and preflight integration\.$'
    })
    if ($candidateReceipt.Count -ne 1) { throw 'Candidate receipt validation contracts did not complete.' }
    $summary['candidateReceiptContracts'] = @{status='Passed'; evidence='CPU'; receipt=$candidateReceipt[0]}

    # Both ordinary and DEV use the same metrics implementation. Exercise the
    # collector record/aggregation contract independently of GPU and ETW access.
    $monitorMetricsOutput = Join-Path $OutputDirectory 'presentmon-metrics'
    $monitorMetricsChecks = @(& (Join-Path $repo 'tests/run-presentmon-metrics.ps1') -OutputDirectory $monitorMetricsOutput)
    $monitorMetricReceipt = @($monitorMetricsChecks | Where-Object {
        $_ -is [string] -and $_ -cmatch '^PASS: [1-9][0-9]* checks$'
    })
    if ($monitorMetricReceipt.Count -ne 1) { throw 'PresentMon CPU metric contracts did not complete.' }
    $summary['presentMonMetrics'] = @{status='Passed'; evidence='CPU'; receipt=$monitorMetricReceipt[0]}
    $monitorSessionOutput = Join-Path $OutputDirectory 'presentmon-session'
    $monitorSessionChecks = @(& (Join-Path $repo 'tests/run-presentmon-session.ps1') -OutputDirectory $monitorSessionOutput)
    $monitorSessionReceipt = @($monitorSessionChecks | Where-Object {
        $_ -is [string] -and $_ -ceq 'PRESENTMON_SESSION: scoped helper transport, measured FPS, denied state, repeat toggle, non-overlapping providers and EOF shutdowns passed.'
    })
    if ($monitorSessionReceipt.Count -ne 1) { throw 'PresentMon CPU helper lifecycle contracts did not complete.' }
    $summary['presentMonSession'] = @{status='Passed'; evidence='CPU+MOCK'; receipt=$monitorSessionReceipt[0]}
    $summary['crossApiDisplayInputs'] = Test-CrossApiDisplayInputs $OutputDirectory $ReShadeArchivePath $ReShadeV3Directory $ReShadeV4Directory $ReShadeV5Directory $ReShadeV6Directory $ReShadeUnmodifiedDirectory

    $summary['crossApiComponents'] = Test-CrossApiComponentPairs $OutputDirectory $registration
    $summary['sceneDatabase'] = Test-CoreSceneDatabase (Join-Path $OutputDirectory 'scene-database')
    $accumulation = Join-Path $OutputDirectory 'look-accumulation'
    & (Join-Path $repo 'tests/run-look-accumulation-tests.ps1') -OutputDirectory $accumulation
    $accumulationResult = Get-Content -LiteralPath (Join-Path $accumulation 'result.json') -Raw | ConvertFrom-Json -AsHashtable
    $accumulationLog = Join-Path $accumulation 'warp.log'
    if ($accumulationResult.status -cne 'passed' -or $accumulationResult.logSha256 -cne (Get-FileHash -LiteralPath $accumulationLog).Hash) {
        throw 'NR edit accumulation requires a complete CPU and WARP receipt.'
    }
    $summary['lookAccumulation'] = $accumulationResult
    $summary['lookAccumulation']['receipt'] = Get-CoreCaseReceipt 'look-accumulation' $accumulationLog         '^PASS NR edit accumulation: CPU motion/publication and [1-9][0-9]* WARP shader cases\. No NGX or game\.$'
    function Get-CoreOrdinaryContext([string]$Suite, [string]$Directory, $DefaultContext) {
        if ($partialAll -and $ReusableSuites[$Suite] -ieq $Directory -and ($suiteOrigin = @($partialAll | Where-Object { (Join-Path $_.path $Suite) -ieq $Directory } | Select-Object -First 1))) {
            $suiteOrigin = $suiteOrigin[0]
            $tree = (& git --no-optional-locks -C $repo rev-parse "$($suiteOrigin.commit)^{tree}").Trim()
            return Get-ReleaseUiPriorBuildContext $DefaultContext @{commit=$suiteOrigin.commit;tree=$tree}
        }
        return $DefaultContext
    }
    $ordinary = @{}
    $reusedSuites = [ordered]@{}
    $priorOrdinary = @{}
    if ($ResumeFrom) {
        Assert-TestArtifactPath $ResumeFrom
        $priorOrigins = Join-Path $ResumeFrom 'ordinary-origins.json'
        if (Test-Path -LiteralPath $priorOrigins -PathType Leaf) {
            $priorOrdinary = Get-Content -LiteralPath $priorOrigins -Raw | ConvertFrom-Json -AsHashtable
        }
    }
    $needed = @(foreach ($suite in $suites) {
        $ordinary[$suite] = Join-Path $suiteOutput $suite
        $candidate = if ($priorOrdinary[$suite]) { $priorOrdinary[$suite] } elseif ($ResumeFrom) { Join-Path $ResumeFrom "suites/$suite" }
        $candidates = @($ReusableSuites[$suite], $candidate) + @($resumeCandidates | ForEach-Object { $mapPath=Join-Path $_ 'ordinary-origins.json'; if (Test-Path -LiteralPath $mapPath) { (Get-Content -LiteralPath $mapPath -Raw | ConvertFrom-Json -AsHashtable)[$suite] }; Join-Path $_ "suites/$suite" }) | Where-Object { $_ } | Select-Object -Unique
        foreach ($candidate in $candidates) {
            $directory = [IO.Path]::GetFullPath($candidate)
            Assert-TestArtifactPath $directory
            $resultPath = Join-Path $directory 'result.json'
            $inputsPath = Join-Path $directory 'inputs.json'
            # Legacy runner receipts are validated by the same partial-All
            # reader, including their original input/output hashes and logs.
            if ($suite -cin @('config','constants','lifecycle') -and $ReusableSuites[$suite] -ieq $directory -and (Test-Path -LiteralPath (Join-Path $directory 'artifact-lifecycle.json'))) {
                $state = Get-Content -LiteralPath (Join-Path $directory 'artifact-lifecycle.json') -Raw | ConvertFrom-Json -AsHashtable
                if ($state.status -ceq 'Passed' -and (Test-ReleaseAllRunEvidence $directory $suite $state.sourceCommit)) {
                    if ($suite -cin @('config','constants')) {
                        $map = Get-Content -LiteralPath (Join-Path $directory 'input-hashes.json') -Raw | ConvertFrom-Json -AsHashtable
                        $entries = @($map.GetEnumerator() | ForEach-Object { @{path=$_.Key;sha256=$_.Value} })
                        if (!(Test-ReleaseAllManifestInputs $entries $partialVerified $null)) { continue }
                    } else {
                        $entries = @(Get-Content -LiteralPath (Join-Path $directory 'outputs.json') -Raw | ConvertFrom-Json -AsHashtable)
                        if (!(Test-ReleaseAllManifestInputs $entries $partialVerified $null)) { continue }
                    }
                    $ordinary[$suite] = $directory; $reusedSuites[$suite] = $directory; break
                }
            }
            $marker = Join-Path $directory 'artifact-lifecycle.json'
            if (!(Test-Path -LiteralPath $marker -PathType Leaf) -or
                !(Test-Path -LiteralPath $resultPath -PathType Leaf) -or !(Test-Path -LiteralPath $inputsPath -PathType Leaf)) {
                continue
            }
            $state = Get-Content -LiteralPath $marker -Raw | ConvertFrom-Json -AsHashtable
            $result = Get-Content -LiteralPath $resultPath -Raw | ConvertFrom-Json -AsHashtable
            $identity = $result['buildIdentity']
            $buildEvidenceContext = $buildContext
            $sourceMatched = $state.sourceCommit -ceq $summary.sourceCommit
            $verifiedPartialSuite = $false
            if (!$sourceMatched -and $partialAll -and $ReusableSuites[$suite] -ieq $directory -and ($suiteOrigin = @($partialAll | Where-Object { (Join-Path $_.path $suite) -ieq $directory } | Select-Object -First 1))) {
                $suiteOrigin = $suiteOrigin[0].Clone()
                $suiteOrigin['allowRunnerExecution'] = [bool]($PartialAllProofs[$suite] -and $PartialAllProofs[$suite].arguments)
                if (!(Is-VerifiedAllSuite $suite $directory $state.sourceCommit) -and
                    (!$PartialAllProofs[$suite] -or $directory -ine (Read-ReleaseAllPassedSuite -Origin $partialAll -Suite $suite -Verified $partialVerified -Proof $PartialAllProofs[$suite] -SelectedPath $directory))) { continue }
                if ($state.sourceCommit -cne $suiteOrigin.commit) { throw "Unverified partial suite source: $suite." }
                $priorTree = (& git --no-optional-locks -C $repo rev-parse "$($suiteOrigin.commit)^{tree}").Trim()
                $buildEvidenceContext = Get-ReleaseUiPriorBuildContext $buildContext @{commit=$suiteOrigin.commit;tree=$priorTree}
                $sourceMatched = $true
                $verifiedPartialSuite = $true
            }
            $explicitOff = $suite -notin $explicitOffSuites -or
                ($identity -and $identity.mode -ceq 'Off' -and $identity.softwareOnly -eq $true -and
                    ($identity.source | ConvertTo-Json -Depth 5 -Compress) -ceq ($buildEvidenceContext | ConvertTo-Json -Depth 5 -Compress))
            if ($uiPriorContext -and $state.sourceCommit -ceq $uiPriorContext.commit -and $suite -in $explicitOffSuites) {
                $on = if ($previousDev[$suite]) { $previousDev[$suite] } else { Join-Path $ResumeFrom "dev-suites/$suite" }
                $pair = Read-UiUnchangedPair $suite $directory $on
                if ($pair) {
                    $ordinary[$suite] = $directory
                    $reusedSuites[$suite] = $directory
                    $uiPairs[$suite] = $pair
                    break
                }
            }
            if ($state.status -ceq 'Passed' -and $sourceMatched -and
                $result.suite -ceq $suite -and $result.build -ceq 'passed' -and $result.run -ceq 'passed' -and $explicitOff) {
                $manifest = Get-Content -LiteralPath $inputsPath -Raw | ConvertFrom-Json -AsHashtable -NoEnumerate
                $manifestOrigin = if ($verifiedPartialSuite) { $suiteOrigin } else { @{commit=$state.sourceCommit} }
                if (@($manifest).Count -and (Test-ReleaseAllManifestInputs @($manifest) $partialVerified $manifestOrigin $inputsPath)) {
                    # Targeted runs share the suite executable and can omit registered output paths.
                    if ($suite -cin @('standalone-xefg','standalone-vfg')) {
                        try {
                            foreach ($case in @($parityCases | Where-Object suite -CEQ $suite)) {
                                $log = Join-Path $directory "$($case.log).stdout.log"
                                Assert-CoreFgReceipt $case $log '0'
                            }
                        } catch {
                            Write-Host ('Re-running ordinary {0}: {1}' -f $suite,$_.Exception.Message)
                            continue
                        }
                    }
                    $ordinary[$suite] = $directory
                    $reusedSuites[$suite] = $directory
                    break
                }
            }
        }
        if (!$reusedSuites.Contains($suite)) { $suite }
    })
    $ordinary | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $OutputDirectory 'ordinary-origins.json') -Encoding utf8
    if ($needed.Count) {
        $baseRun = @{Suite=$needed; SoftwareOnly=$true; UiPreview='None'; OutputDirectory=$suiteOutput; RetentionMode='Standard'}
        if (@($needed | Where-Object { $_ -in $explicitOffSuites }).Count) { $baseRun.DevControlMode = 'Off' }
        & (Join-Path $PSScriptRoot 'run-tests.ps1') @baseRun @suiteCompileInputs
    }
    $summary['reusedSuites'] = $reusedSuites
    foreach ($policySuite in $policySuites) {
        $policy = Get-Content -LiteralPath (Join-Path $ordinary[$policySuite] 'result.json') -Raw | ConvertFrom-Json
        if ($policy.suite -cne $policySuite -or $policy.build -cne 'passed' -or $policy.run -cne 'passed' -or
            $policy.dependency_policy -cne 'passed') {
            throw "$policySuite requires a passing CPU run and STATIC dependency check."
        }
    }
    # A real composition swap chain and production shaders exercise the
    # original Streamline transport contract; this is not a vendor SDK run.
    $nativeHdr = $ordinary['host-gui-dx12']
    $nativeHdrResult = Get-Content -LiteralPath (Join-Path $nativeHdr 'result.json') -Raw | ConvertFrom-Json
    if ($nativeHdrResult.suite -cne 'host-gui-dx12' -or $nativeHdrResult.build -cne 'passed' -or $nativeHdrResult.run -cne 'passed') {
        throw 'Native Streamline HDR frontend requires a passing WARP build and run.'
    }
    $summary['nativeSlHdrFrontend'] = @{status='Passed';evidence='WARP';receipt=(Get-CoreCaseReceipt 'native-sl-hdr-frontend' (Join-Path $nativeHdr 'test.stdout.log') '^native_sl_hdr_warp records=7 submitted=7 accepted=7 original_creates=1$')}
    $summary['fgHdrTransport'] = @{status='Passed';evidence='WARP';receipt=(Get-CoreCaseReceipt 'fg-hdr-transport' (Join-Path $nativeHdr 'test.stdout.log') '^hdr_transport12 standby=1 fp16_pq=1 rollback=1 native_pq=1 native_fp16=1$')}
    $summary['hdrHostGuiFrontend'] = @{status='Passed';evidence='WARP+MOCK';receipt=(Get-CoreCaseReceipt 'hdr-host-gui-frontend' (Join-Path $nativeHdr 'test.stdout.log') '^hdr_host_gui_warp converted=1 total=2 retry_reused=1 missing_layer=full$')}
    $fg = $ordinary['fg-native']
    $executable = Join-Path $fg 'fg_native_tests.exe'
    $executableHash = (Get-FileHash -LiteralPath $executable).Hash
    $caseDirectories = @{}
    $caseLogs = @{}
    $fgManifest = Join-Path $fg 'inputs.json'
    $inputs = @(Get-Content -LiteralPath $fgManifest -Raw | ConvertFrom-Json -AsHashtable)
    $fgOrigin = @($partialAll | Where-Object { (Join-Path $_.path 'fg-native') -ieq $fg } | Select-Object -First 1)
    $fgOrigin = if ($fgOrigin) {
        $origin = $fgOrigin[0].Clone()
        $origin['allowRunnerExecution'] = [bool]($PartialAllProofs['fg-native'] -and $PartialAllProofs['fg-native'].arguments)
        $origin
    } else { @{commit=$summary.sourceCommit} }
    $summary['adaptiveInlineReceipt'] = Get-CoreCaseReceipt 'adaptive-inline' (Join-Path $fg 'adaptive-inline.stdout.log') `
        '^PASS case=adaptive-inline evidence=WARP\+MOCK dev=0$'
    $summary['adaptiveFgServiceReceipt'] = Get-CoreCaseReceipt 'adaptive-fg-service' (Join-Path $fg 'adaptive-fg-service.stdout.log') `
        '^PASS adaptive single/dual-color two-Pass Service evidence=WARP\+MOCK frames=[0-9]+ source_successes=[0-9]+ model_calls=[0-9]+ preparation_calls=[0-9]+ preparation_failures=[0-9]+$'
    foreach ($case in $independentCases.Keys) {
        if (!(Test-ReleaseAllManifestInputs $inputs $partialVerified $fgOrigin $fgManifest)) { throw 'Core FG input changed.' }
        $reuse = $ReusableIndependentCases[$case]
        if (!$reuse) {
            $identity = (Get-Content -LiteralPath (Join-Path $fg 'result.json') -Raw | ConvertFrom-Json -AsHashtable).buildIdentity
            $log = Join-Path $fg "$case.stdout.log"
            if ($identity.cases -ccontains $case -and $identity.mode -ceq 'Off' -and $identity.softwareOnly -and (Test-Path -LiteralPath $log -PathType Leaf)) {
                $reuse = @{logs=$fg;directSuiteLog=$true;stdout=$log;stdoutSha256=(Get-FileHash -LiteralPath $log).Hash;executableSha256=$identity.executableSha256;inputsSha256=$identity.inputsSha256;arguments=@("--$case")}
            }
        }
        $reused = ($reuse -and $reuse.executableSha256 -ceq $executableHash -and $reuse.inputsSha256 -ceq (Get-FileHash -LiteralPath $fgManifest).Hash -and @($reuse.arguments).Count -eq 1 -and $reuse.arguments[0] -ceq "--$case")
        if ($reused) {
            $directory = [IO.Path]::GetFullPath($reuse.logs)
            Assert-TestArtifactPath $directory
            $state = Get-Content -LiteralPath (Join-Path $directory 'artifact-lifecycle.json') -Raw | ConvertFrom-Json -AsHashtable
            if ($reuse['directSuiteLog']) {
                $suiteIdentity = (Get-Content -LiteralPath (Join-Path $directory 'result.json') -Raw | ConvertFrom-Json -AsHashtable).buildIdentity
                if ($directory -ine $fg -or $suiteIdentity.cases -cnotcontains $case -or $suiteIdentity.mode -cne 'Off' -or !$suiteIdentity.softwareOnly -or $reuse.stdout -ine (Join-Path $directory "$case.stdout.log") -or (Get-FileHash -LiteralPath $reuse.stdout).Hash -cne $reuse.stdoutSha256) { throw "Reused FG suite case differs: $case" }
            } else {
            $checkpoint = Get-Content -LiteralPath (Join-Path $directory 'checkpoint.json') -Raw | ConvertFrom-Json -AsHashtable
            if ($state.status -cne 'Passed' -or $checkpoint.identity -cne $reuse.checkpointIdentity -or $checkpoint.sourceCommit -cne $reuse.sourceCommit) {
                throw "Reused core case lacks a matching successful invocation: $case"
            }
            foreach ($name in 'test.stdout.log','test.stderr.log') { if ((Get-FileHash -LiteralPath (Join-Path $directory $name)).Hash -cne $checkpoint.logs[$name]) { throw "Reused case log changed: $case" } }
            }
        } else {
            $directory = Initialize-TestOutput (Join-Path $OutputDirectory $case)
            Invoke-TestProcess $executable $directory 'test' @("--$case") -TimeoutMilliseconds 180000
        }
        $caseDirectories[$case] = $directory
        $stdout = if ($reused -and $reuse['directSuiteLog']) { $reuse.stdout } else { Join-Path $directory 'test.stdout.log' }
        $caseLogs[$case] = $stdout
        $receipt = Get-CoreCaseReceipt $case $stdout $independentCases[$case]
        $caseResult = @{name=$case;status='Passed';receipt=$receipt;logs=$directory;stdout=$stdout;arguments=@("--$case");inputsSha256=(Get-FileHash -LiteralPath $fgManifest).Hash;reused=[bool]$reused
            evidence=$(if ($case -eq 'private-streamline-retirement') { 'CPU+MOCK' }
                       elseif ($case -in @('adaptive-status','output-framerate-sdk')) { 'MOCK' }
                       else { 'WARP+MOCK' })
            executableSha256=$executableHash}
        if ($adaptiveContractReceipts.ContainsKey($case)) {
            $caseResult.adaptiveContractReceipts = @(foreach ($pattern in $adaptiveContractReceipts[$case]) {
                Get-CoreCaseReceipt "$case adaptive contract $pattern" $stdout $pattern
            })
        }
        if (!$reused) { Complete-TestOutput $directory }
        $summary.independent += $caseResult
    }
    $summary['presentFrameTrace'] = & (Join-Path $PSScriptRoot 'check-present-frame-traces.ps1') `
        -OrdinaryLog (Join-Path $caseDirectories['nr-edit-reuse-present-contracts'] 'test.stdout.log') `
        -XefgLog (Join-Path $caseDirectories['nr-edit-reuse-xefg-contracts'] 'test.stdout.log')
    if (!(Test-ReleaseAllManifestInputs $inputs $partialVerified $fgOrigin $fgManifest)) { throw 'Core FG input changed.' }

    $bridgeOutput = Join-Path $OutputDirectory 'bridge-suites'
    $bridge = Join-Path $bridgeOutput 'bridge-motion'
    if ($uiPriorContext) {
        $previousBridge = Join-Path $ResumeFrom 'bridge-suites/bridge-motion'
        $bridgeDev = if ($previousDev['bridge-motion']) { $previousDev['bridge-motion'] } else { Join-Path $ResumeFrom 'dev-suites/bridge-motion' }
        $pair = Read-UiUnchangedPair 'bridge-motion' $previousBridge $bridgeDev
        if ($pair) {
            $bridge = $pair.off
            $uiPairs['bridge-motion'] = $pair
        }
    }
    $bridgeCaseLogs = @{}
    if (!$uiPairs['bridge-motion'] -and $ReusableSuites['bridge-motion']) {
        $candidate = [IO.Path]::GetFullPath($ReusableSuites['bridge-motion'])
        Assert-TestArtifactPath $candidate
        try {
            $state = Get-Content -LiteralPath (Join-Path $candidate 'artifact-lifecycle.json') -Raw | ConvertFrom-Json -AsHashtable
            $result = Get-Content -LiteralPath (Join-Path $candidate 'result.json') -Raw | ConvertFrom-Json -AsHashtable
            $identity = $result.buildIdentity
            $manifest = Join-Path $candidate 'inputs.json'
            $origin = if ($state.sourceCommit -ceq $summary.sourceCommit) { @{commit=$state.sourceCommit} } else {
                $bridgeOrigin = @($partialAll | Where-Object { (Join-Path $_.path 'bridge-motion') -ieq $candidate } | Select-Object -First 1)
                if ($bridgeOrigin) {
                    $bridgeProofOrigin = $bridgeOrigin[0].Clone()
                    $bridgeProofOrigin['allowRunnerExecution'] = [bool]($PartialAllProofs['bridge-motion'] -and $PartialAllProofs['bridge-motion'].arguments)
                    $bridgeProofOrigin
                }
            }
            if ($origin -and $state.status -ceq 'Passed' -and $result.run -ceq 'passed' -and $identity.mode -ceq 'Off' -and $identity.softwareOnly -eq $true -and
                (Get-FileHash -LiteralPath (Join-Path $candidate $identity.executable)).Hash -ceq $identity.executableSha256 -and
                (Get-FileHash -LiteralPath $manifest).Hash -ceq $identity.inputsSha256 -and
                (Test-ReleaseAllManifestInputs @(Get-Content -LiteralPath $manifest -Raw | ConvertFrom-Json -AsHashtable) $partialVerified $origin $manifest)) {
                $bridge = $candidate
                $exe = Join-Path $bridge $identity.executable
                foreach ($name in $pairedBridgeCases) {
                    $case = @($parityCases | Where-Object { $_.suite -ceq 'bridge-motion' -and $_.name -ceq $name })[0]
                    $log = Join-Path $bridge "$($case.log).stdout.log"
                    if ($identity.cases -ccontains $name -and (Test-Path -LiteralPath $log -PathType Leaf)) {
                        Assert-CoreFgReceipt $case $log '0'
                    } else {
                        $directory = Initialize-TestOutput (Join-Path $OutputDirectory "bridge-case-$name")
                        Invoke-TestProcess $exe $directory 'test' @('--warp',"--$name") -TimeoutMilliseconds 180000
                        $log = Join-Path $directory 'test.stdout.log'
                        Assert-CoreFgReceipt $case $log '0'
                        Complete-TestOutput $directory
                    }
                    $bridgeCaseLogs[$name] = $log
                }
                $summary['reusedBridgeBuild'] = @{directory=$bridge;sourceCommit=$state.sourceCommit;executableSha256=$identity.executableSha256;cases=$bridgeCaseLogs}
            }
        } catch { throw "Reusable Bridge evidence failed validation: $($_.Exception.Message)" }
    }
    if (!$uiPairs['bridge-motion'] -and !$bridgeCaseLogs.Count) {
        & (Join-Path $PSScriptRoot 'run-tests.ps1') -Suite bridge-motion -BridgeCase $pairedBridgeCases -DevControlMode Off `
            -SoftwareOnly -UiPreview None -OutputDirectory $bridgeOutput -RetentionMode Standard @suiteCompileInputs
    }
    $bridgeResult = Get-Content -LiteralPath (Join-Path $bridge 'result.json') -Raw | ConvertFrom-Json
    if ($bridgeResult.suite -cne 'bridge-motion' -or $bridgeResult.build -cne 'passed' -or $bridgeResult.run -cne 'passed') {
        throw 'Bridge production edit reuse requires a passing Bridge build and run.'
    }
    $bridgeStdout = if ($bridgeCaseLogs['edit-reuse-production']) { $bridgeCaseLogs['edit-reuse-production'] } else { Join-Path $bridge 'warp-edit-reuse-production.stdout.log' }
    $bridgeReceipt = Get-CoreCaseReceipt 'bridge-edit-reuse-production' $bridgeStdout `
        '^PASS case=bridge-edit-reuse-production evidence=WARP\+MOCK dev=0$'
    $summary.independent += @{name='bridge-edit-reuse-production';status='Passed';evidence='WARP+MOCK';receipt=$bridgeReceipt
        executableSha256=(Get-FileHash -LiteralPath (Join-Path $bridge 'd3d11_bridge_motion_tests.exe')).Hash}
    $summary['inlineFrameTrace'] = & (Join-Path $PSScriptRoot 'check-inline-frame-traces.ps1') `
        -PublicLog (Join-Path $caseDirectories['nr-edit-reuse-contracts-public'] 'test.stdout.log') -BridgeLog $bridgeStdout

    $devSuites = $explicitOffSuites + 'bridge-motion'
    $ordinaryBuilds = @{ 'bridge-motion'=$bridge }
    foreach ($suite in $explicitOffSuites) { $ordinaryBuilds[$suite] = $ordinary[$suite] }
    $devBuilds = @{}
    $devReused = [ordered]@{}
    $devReusedContexts = @{}
    $neededDev = @(foreach ($suite in $devSuites) {
        $devBuilds[$suite] = Join-Path $devOutput $suite
        if ($uiPairs[$suite]) {
            $devBuilds[$suite] = $uiPairs[$suite].on
            $devReused[$suite] = $uiPairs[$suite].on
            continue
        }
        $candidatePaths = @(foreach ($root in $resumeCandidates) {
            $originsPath = Join-Path $root 'dev-origins.json'
            if (Test-Path -LiteralPath $originsPath) { (Get-Content -LiteralPath $originsPath -Raw | ConvertFrom-Json -AsHashtable)[$suite] }
            Join-Path $root "dev-suites/$suite"
        }) | Where-Object { $_ } | Select-Object -Unique
        foreach ($candidate in $candidatePaths) {
            Assert-TestArtifactPath $candidate
            $marker = Join-Path $candidate 'artifact-lifecycle.json'
            if (!(Test-Path -LiteralPath $marker -PathType Leaf)) { continue }
            try {
                $state = Get-Content -LiteralPath $marker -Raw | ConvertFrom-Json -AsHashtable
                if ($state.status -cne 'Passed' -or $state.sourceCommit -cnotmatch '^[0-9a-f]{40}$') { continue }
                $candidateContext = $buildContext
                if ($state.sourceCommit -cne $buildContext.commit) {
                    & git --no-optional-locks -C $repo merge-base --is-ancestor $state.sourceCommit $buildContext.commit
                    if ($LASTEXITCODE -ne 0) { continue }
                    $tree = (& git --no-optional-locks -C $repo rev-parse "$($state.sourceCommit)^{tree}").Trim()
                    $candidateContext = Get-ReleaseUiPriorBuildContext $buildContext @{commit=$state.sourceCommit;tree=$tree}
                }
                $pair = Assert-ReleaseParityBuildPair $suite $ordinaryBuilds[$suite] $candidate $candidateContext (Get-CoreOrdinaryContext $suite $ordinaryBuilds[$suite] $buildContext)
                foreach ($case in @($parityCases | Where-Object suite -CEQ $suite)) {
                    if ($pair.On.cases -cnotcontains $case.name) { throw "Missing DEV invocation: $($case.name)" }
                    Assert-CoreFgReceipt $case (Join-Path $candidate "$($case.log).stdout.log") '1'
                }
                if ($suite -ceq 'fg-native') {
                    $null = Get-CoreCaseReceipt 'native-present-decision' (Join-Path $candidate 'native-present-decision.stdout.log') '^PASS case=native-present-decision evidence=WARP\+MOCK dev=1$'
                }
                $devBuilds[$suite] = $candidate; $devReused[$suite] = $candidate; $devReusedContexts[$suite] = $candidateContext
                break
            } catch { Write-Host ('Re-running DEV {0}: {1}' -f $suite,$_.Exception.Message) }
        }
        if ($devReused.Contains($suite)) { continue }
        $suite
    })
    $devBuilds | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $OutputDirectory 'dev-origins.json') -Encoding utf8
    $summary['reusedDevSuites'] = $devReused
    $summary['uiUnchangedPairs'] = $uiPairs
    if ($neededDev.Count) {
        $devRun = @{ Suite=$neededDev; DevControlMode='On'; SoftwareOnly=$true; UiPreview='None'
            OutputDirectory=$devOutput; RetentionMode='Standard' }
        if ($neededDev -contains 'fg-native') { $devRun.NativeCase = $devCases }
        if ($neededDev -contains 'bridge-motion') { $devRun.BridgeCase = $pairedBridgeCases }
        & (Join-Path $PSScriptRoot 'run-tests.ps1') @devRun @suiteCompileInputs
    }
    $monitorPair = [ordered]@{}
    foreach ($mode in 'Off','On') {
        $suiteRoot = if ($mode -eq 'Off') { $suiteOutput } else { $devOutput }
        $directory = Join-Path $suiteRoot 'ui'
        & (Join-Path $repo 'tests/run-ui-layout-tests.ps1') -MonitorSessionMode $mode `
            -OutputDirectory $directory -RetentionMode Standard @compileInputs
        $null = Get-CoreCaseReceipt "monitor-session/$mode" (Join-Path $directory 'monitor-session.stdout.log') `
            '^PASS production monitor session evidence cases; checks=[1-9][0-9]*$'
        $result = Get-Content -LiteralPath (Join-Path $directory 'result.json') -Raw | ConvertFrom-Json -AsHashtable
        if ($result.build -cne 'passed' -or $result.run -cne 'passed' -or $result.buildIdentity.mode -cne $mode) {
            throw "UI monitor session requires a completed $mode run."
        }
        $monitorPair[$mode] = $result.buildIdentity
    }
    if ($monitorPair.Off.executableSha256 -ceq $monitorPair.On.executableSha256) {
        throw 'UI monitor session requires distinct ordinary and DEV executables.'
    }
    $summary.releaseParity.builds['ui'] = $monitorPair
    $after = Get-ReleaseParityBuildContext $repo $hostRoot
    if (($after | ConvertTo-Json -Depth 5 -Compress) -cne ($buildContext | ConvertTo-Json -Depth 5 -Compress)) {
        throw 'Core source or locked dependencies changed between the two modes.'
    }
    foreach ($suite in $ordinaryBuilds.Keys) {
        $pairContext = if ($uiPairs[$suite]) { $uiPriorContext } elseif ($devReusedContexts[$suite]) {
            $devReusedContexts[$suite]
        } else { $buildContext }
        $ordinaryContext = if ($uiPairs[$suite]) { $uiPriorContext } else { $buildContext }
        $summary.releaseParity.builds[$suite] = Assert-ReleaseParityBuildPair $suite $ordinaryBuilds[$suite] `
            $devBuilds[$suite] $pairContext (Get-CoreOrdinaryContext $suite $ordinaryBuilds[$suite] $ordinaryContext)
    }
    $ordinaryBuilds['ui'] = Join-Path $suiteOutput 'ui'
    $devBuilds['ui'] = Join-Path $devOutput 'ui'
    $devController = Get-Content -LiteralPath (Join-Path $devBuilds['adaptive-resolution'] 'result.json') -Raw | ConvertFrom-Json
    if ($devController.dependency_policy -cne 'passed') { throw 'DEV controller requires STATIC dependency isolation.' }
    $devFg = $summary.releaseParity.builds['fg-native'].On.directory
    $summary.independent += @{name='native-present-decision';status='Passed';evidence='WARP+MOCK'
        receipt=(Get-CoreCaseReceipt 'native-present-decision' (Join-Path $devFg 'native-present-decision.stdout.log') `
            '^PASS case=native-present-decision evidence=WARP\+MOCK dev=1$')
        executableSha256=$summary.releaseParity.builds['fg-native'].On.executableSha256}
    foreach ($row in $registration.rows) {
        $cases = @(foreach ($case in $row.cases) {
            $pair = $summary.releaseParity.builds[$case.suite]
            if ($pair.On.cases -cnotcontains $case.name) { throw "Missing DEV invocation: $($case.suite)/$($case.name)" }
            $offDirectory = $ordinaryBuilds[$case.suite]
            $offLogName = "$($case.log).stdout.log"
            if ($case.suite -ceq 'fg-native' -and $independentCases.Contains($case.name)) {
                $offDirectory = Split-Path -Parent $caseLogs[$case.name]
                $offLogName = Split-Path -Leaf $caseLogs[$case.name]
            } elseif ($case.suite -ceq 'bridge-motion' -and $bridgeCaseLogs[$case.name]) {
                $offDirectory = Split-Path -Parent $bridgeCaseLogs[$case.name]
                $offLogName = Split-Path -Leaf $bridgeCaseLogs[$case.name]
            } elseif ($pair.Off.cases -cnotcontains $case.name) {
                throw "Missing ordinary invocation: $($case.suite)/$($case.name)"
            }
            $receipt = Compare-ReleaseParityCase $row.id $case (Join-Path $offDirectory $offLogName) `
                (Join-Path $devBuilds[$case.suite] "$($case.log).stdout.log")
            $receipt['suite'] = $case.suite
            $receipt['ordinaryExeSha256'] = $pair.Off.executableSha256
            $receipt['devExeSha256'] = $pair.On.executableSha256
            $receipt
        })
        $summary.releaseParity.rows += @{ id=$row.id; status='Passed'; cases=$cases }
    }
    $summary.releaseParity.status = 'Passed'
    $outcome = 'Passed'
} finally {
    $env:CL = $previousCl
    $summary.status = $outcome
    if ($summary.Contains('releaseParity') -and $summary.releaseParity.status -eq 'Running') {
        $summary.releaseParity.status = 'Failed'
    }
    $summary | ConvertTo-Json -Depth 12 | Set-Content -LiteralPath (Join-Path $OutputDirectory 'result.json') -Encoding utf8
    foreach ($directory in @($global:NexusTestOutputs.Keys | Where-Object {
        $_ -eq $OutputDirectory -or $_.StartsWith($OutputDirectory + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)
    } | Sort-Object Length -Descending)) { Complete-TestOutput $directory -Outcome $outcome }
}
