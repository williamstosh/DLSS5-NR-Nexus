# Reuse verified child suites of an ordinary Software Suite all.
# A reviewed source-form cleanup may remove excess LF bytes at EOF from
# the portable VFG companion files. Never accept a change to other bytes
# or to the mandatory final newline. Actual suite manifests still match.
function Test-ReleaseAllTrailingLfRemoval([byte[]]$Previous, [byte[]]$Current) {
    if (!$Previous -or !$Current -or $Previous.Length -le $Current.Length -or
        $Current[$Current.Length-1] -ne 10) { return $false }
    for ($i=0; $i -lt $Current.Length; $i++) {
        if ($Previous[$i] -ne $Current[$i]) { return $false }
    }
    for ($i=$Current.Length; $i -lt $Previous.Length; $i++) {
        if ($Previous[$i] -ne 10) { return $false }
    }
    return $true
}

function Get-ReleaseAllCommitBlob([string]$Repository, [string]$Commit, [string]$Path) {
    $proc = [Diagnostics.Process]::new()
    $proc.StartInfo = [Diagnostics.ProcessStartInfo]::new('git')
    $proc.StartInfo.WorkingDirectory = $Repository
    $proc.StartInfo.UseShellExecute = $false
    $proc.StartInfo.CreateNoWindow = $true
    $proc.StartInfo.RedirectStandardOutput = $true
    foreach ($arg in @('--no-optional-locks','cat-file','blob',($Commit + ':' + $Path))) {
        $proc.StartInfo.ArgumentList.Add($arg)
    }
    $stream = [IO.MemoryStream]::new()
    try {
        if (!$proc.Start()) { throw 'Could not read the reviewed Git blob.' }
        $proc.StandardOutput.BaseStream.CopyTo($stream)
        $proc.WaitForExit()
        if ($proc.ExitCode -ne 0) { throw 'Could not resolve the reviewed Git blob.' }
        return ,$stream.ToArray()
    } finally { $stream.Dispose(); $proc.Dispose() }
}

function Test-ReleaseAllVfgTrailingBlankRepair([string]$Repository, [string]$Previous, [string]$Current, [string]$Path) {
    if ($Path -cnotin @('tools/vfg-portable/CMakeLists.txt','tools/vfg-portable/build.ps1','tools/vfg-portable/worker.cpp')) {
        return $false
    }
    return (Test-ReleaseAllTrailingLfRemoval (Get-ReleaseAllCommitBlob $Repository $Previous $Path) (Get-ReleaseAllCommitBlob $Repository $Current $Path))
}

function Get-ReleaseAllResumeOrigin {
    param([string]$Checkpoint, [string]$Repository, [hashtable]$Setup, [hashtable]$Visited = @{})
    $Checkpoint = [IO.Path]::GetFullPath($Checkpoint)
    Assert-TestArtifactPath $Checkpoint
    if ($Visited.ContainsKey($Checkpoint)) { throw "Cyclic partial All receipt: $Checkpoint" }
    $Visited[$Checkpoint] = $true
    $run = Get-Content -LiteralPath (Join-Path $Checkpoint 'result.json') -Raw | ConvertFrom-Json -AsHashtable
    $setupReceipt = Get-Content -LiteralPath (Join-Path $Checkpoint 'all-origin.json') -Raw | ConvertFrom-Json -AsHashtable
    $all = Join-Path $Checkpoint 'all'
    if ($run.mode -cne 'Software' -or $run.status -cnotin @('Failed','Passed') -or $setupReceipt.directory -ine $all) {
        throw 'Partial All resume requires a terminal original Software run and its own All directory.'
    }
    Assert-TestArtifactPath $all
    $state = Get-Content -LiteralPath (Join-Path $all 'artifact-lifecycle.json') -Raw | ConvertFrom-Json -AsHashtable
    $previous = [string]$run.sourceCommit
    $current = [string](& git --no-optional-locks -C $Repository rev-parse HEAD)
    # All may have completed before a later independent/Core preflight step failed.
    if ($state.status -cnotin @('Failed','Passed') -or ($run.status -ceq 'Passed' -and $state.status -cne 'Passed') -or
        $state.sourceCommit -cne $previous -or
        $state.entry -ine (Join-Path $Repository 'tools/run-tests.ps1') -or
        $previous -cnotmatch '^[0-9a-f]{40}$' -or $current -cnotmatch '^[0-9a-f]{40}$') {
        throw 'Partial All resume has no exact terminal All source receipt.'
    }
    Assert-ReleaseUiCompileSetup $setupReceipt.setup $Setup @('BuildProject','ShaderIncludeDirectory','PythonExecutable','VulkanIncludeDirectory')
    & git --no-optional-locks -C $Repository merge-base --is-ancestor $previous $current
    if ($LASTEXITCODE -ne 0) { throw 'Partial All source is not an ancestor of the current candidate.' }
    $dirty = @(& git --no-optional-locks -C $Repository status --porcelain=v1 --untracked-files=all)
    if ($LASTEXITCODE -ne 0 -or $dirty.Count) { throw 'Partial All resume requires a clean current checkout.' }
    $paths = @(& git --no-optional-locks -C $Repository diff --no-renames --name-only $previous $current)
    if ($LASTEXITCODE -ne 0) { throw 'Could not resolve preflight scope changes.' }
    $unexpected = @($paths | Where-Object {
        $_ -cnotmatch '^(README\.md|THIRD_PARTY_NOTICES\.md|distribution/NR-Nexus-Quick-Start\.txt|docs/(BUILD\.md|USER_GUIDE\.md|releases/[^/]+\.md)|tests/[^/]+\.(cpp|hpp)|dlssnr\.hpp|ui/independent_fg_panel\.hpp|ui/lang/zh-(Hans|Hant)\.hpp)$' -and
        $_ -cnotin @('tools/release-all-resume.ps1','tools/run-tests.ps1','tools/run-release-preflight.ps1','tools/ci-core.ps1','tools/check-release-experiment-parity.ps1','tools/release-experiment-parity.json',
            'tools/check-execution-policy-dependencies.ps1','tools/presentmon/README.md','tools/presentmon/build.ps1','tools/presentmon/released-collector.lock.json',
            'temporal/dx11_frontend.hpp','tests/test-support.ps1','tools/archive-test-output.ps1','tools/game-test/test-frameview-output.ps1','tools/new-candidate-acceptance-receipt.ps1','tools/package.ps1',
            'tests/run-release-ui-cache-tests.ps1','tests/run-ci-publishing-tests.ps1','tests/cross_api/package.ps1',
            'tools/reshade-package/stage.ps1','tools/reshade-package/source-receipt.ps1')
    })
    foreach ($path in $unexpected) {
        if (!(Test-ReleaseAllVfgTrailingBlankRepair $Repository $previous $current $path)) {
            throw 'Project preflight resume input scope has changed; partial reuse is limited to the reviewed file list.'
        }
    }
    # Only the reviewed opt-in resume wiring may differ in the previous
    # run-tests manifest; do not exempt subsequent changes to that runner.
    $activation = [string](& git --no-optional-locks -C $Repository log -1 --diff-filter=A --format=%H HEAD -- tools/release-all-resume.ps1)
    $runnerHashes = @()
    if ($activation -cmatch '^[0-9a-f]{40}$') {
        & git --no-optional-locks -C $Repository diff --quiet $activation HEAD -- tools/run-tests.ps1
        $newRunnerMatches = $LASTEXITCODE -eq 0
        & git --no-optional-locks -C $Repository diff --quiet $previous "$activation^" -- tools/run-tests.ps1
        if ($newRunnerMatches -and $LASTEXITCODE -eq 0) {
            $blob = @(& git --no-optional-locks -C $Repository show "${previous}:tools/run-tests.ps1")
            if ($LASTEXITCODE -eq 0 -and $blob.Count) {
                $text = ($blob -join "`n") + "`n"
                $runnerHashes = @($text,$text.Replace("`n","`r`n") | ForEach-Object {
                    [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($_)))
                })
            }
        }
    }
    # A single reviewed error-message clarification cannot alter a successful
    # run. Preserve the exact original hashes only if that is the entire diff.
    $supportPath = Join-Path $Repository 'tests/test-support.ps1'
    $supportHashes = @()
    $supportBlob = @(& git --no-optional-locks -C $Repository show "${previous}:tests/test-support.ps1")
    if ($LASTEXITCODE -eq 0 -and $supportBlob.Count) {
        $oldSupport = ($supportBlob -join "`n") + "`n"
        $newSupport = [IO.File]::ReadAllText($supportPath).Replace("`r`n", "`n")
        if ($oldSupport.Contains('throw "Refusing nonempty output: $resolved"') -and
            $oldSupport.Replace('throw "Refusing nonempty output: $resolved"', 'throw "Test output directory is not empty: $resolved; use a new output directory"') -ceq $newSupport) {
            $supportHashes = @($oldSupport, $oldSupport.Replace("`n", "`r`n") | ForEach-Object {
                [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($_)))
            })
        }
    }
    $origin = @{path=$all;commit=$previous;runnerPath=(Join-Path $Repository 'tools/run-tests.ps1');runnerHashes=$runnerHashes;supportPath=$supportPath;supportHashes=$supportHashes}
    $resumePath = Join-Path $all 'resumed-suites.json'
    if (Test-Path -LiteralPath $resumePath -PathType Leaf) {
        $resume = Get-Content -LiteralPath $resumePath -Raw | ConvertFrom-Json -AsHashtable
        if (!$resume.checkpoint -or !$resume.suites) { throw 'Partial All has an incomplete resume record.' }
        $origin.parent = Get-ReleaseAllResumeOrigin $resume.checkpoint $Repository $Setup $Visited
        & git --no-optional-locks -C $Repository merge-base --is-ancestor $origin.parent.commit $previous
        if ($LASTEXITCODE -ne 0) { throw 'Partial All ancestor is later than the resuming source.' }
        $origin.resumed = $resume.suites
    }
    $compilerOrigin = Get-ReleaseAllSuiteOrigin $origin 'update'
    $compiled = Get-Content -LiteralPath (Join-Path $compilerOrigin.path 'update/result.json') -Raw | ConvertFrom-Json -AsHashtable
    if ($compiled.buildIdentity.source.commit -cne $compilerOrigin.commit -or $compiled.buildIdentity.mode -cne 'Off' -or
        $compiled.buildIdentity.softwareOnly -ne $true) { throw 'The prior All compiler receipt is not ordinary Software.' }
    Assert-ReleaseUiCompilerIdentity $compiled.buildIdentity (Get-ReleaseUiCompilerIdentity)
    return $origin
}

# Retain the actual origin and its commit even when several All runs reused
# the same suite. A resume record can only point into its verified predecessor.
function Get-ReleaseAllSuiteOrigin {
    param([hashtable]$Origin, [string]$Suite)
    if (!$Origin) { return }
    if ($Origin['resumed'] -and $Origin['resumed'].ContainsKey($Suite)) {
        $source = Get-ReleaseAllSuiteOrigin $Origin.parent $Suite
        if (!$source -or $Origin.resumed[$Suite] -ine (Join-Path $source.path $Suite) -or
            (Test-Path -LiteralPath (Join-Path $Origin.path $Suite))) {
            throw "Invalid reused All suite origin: $Suite"
        }
        return $source
    }
    return $Origin
}

# These fixtures record their produced EXE in the input manifest so the build
# identity binds the actual tested binary. Standard retention intentionally
# removes that executable after a successful run. Validate its original receipt
# rather than requiring the generated output to remain on disk.
function Get-ReleaseAllCleanedFixtureOutput {
    param([string]$ManifestPath, [hashtable]$InputRecord, [string]$Commit)
    if (!$ManifestPath -or [IO.Path]::GetFileName($ManifestPath) -cne 'inputs.json' -or
        $Commit -cnotmatch '^[0-9a-f]{40}$' -or
        [string]$InputRecord.sha256 -cnotmatch '^[0-9a-fA-F]{64}$') { return }
    $directory = Split-Path -Parent $ManifestPath
    Assert-TestArtifactPath $directory
    try {
        $result = Get-Content -LiteralPath (Join-Path $directory 'result.json') -Raw | ConvertFrom-Json -AsHashtable
        $state = Get-Content -LiteralPath (Join-Path $directory 'artifact-lifecycle.json') -Raw | ConvertFrom-Json -AsHashtable
        $identity = $result['buildIdentity']
        if (!$identity -or $result.suite -cne (Split-Path -Leaf $directory) -or
            $result.build -cne 'passed' -or $result.run -cne 'passed' -or
            $identity.source.commit -cne $Commit -or $identity.mode -cne 'Off' -or $identity.softwareOnly -ne $true -or
            (Get-FileHash -LiteralPath $ManifestPath).Hash -ine $identity.inputsSha256 -or
            $identity.executableSha256 -ine $InputRecord.sha256 -or
            $state.schema -cne 'nr-nexus-test-output/1' -or
            [IO.Path]::GetFileName($state.entry) -cne 'run-tests.ps1' -or
            $state.status -cne 'Passed' -or $state.sourceCommit -cne $Commit -or
            $state.mode -cne 'Standard' -or $state.keepRawArtifacts -or @($state.cleanupErrors).Count) { return }
        $name = [string]$identity.executable
        if (!$name -or [IO.Path]::GetFileName($name) -cne $name -or [IO.Path]::GetExtension($name) -ine '.exe' -or
            $state.fixtureExecutable -cne $name -or $InputRecord.path -ine (Join-Path $directory $name) -or
            (Test-Path -LiteralPath $InputRecord.path)) { return }
        $cleanup = @($state.cleanup | Where-Object { $_.kind -ceq 'fixture-executable' -and $_.path -ceq $name -and $_.bytes -gt 0 })
        if ($cleanup.Count -ne 1 -or !(Test-ReleaseAllLog $directory 'test.stdout.log')) { return }
        return @{path=$InputRecord.path;sha256=$identity.executableSha256;sourceCommit=$Commit;bytes=$cleanup[0].bytes;
            manifestSha256=$identity.inputsSha256;disposition='recorded-generated-fixture-cleanup'}
    } catch { return }
}

function Test-ReleaseAllManifestInputs {
    param([object[]]$Inputs, [hashtable]$Verified, [hashtable]$Origin, [string]$ManifestPath)
    if (!$Inputs.Count) { return $false }
    foreach ($entry in $Inputs) {
        $path = [string]$entry.path
        if (![IO.Path]::IsPathFullyQualified($path) -or [string]$entry.sha256 -cnotmatch '^[0-9a-fA-F]{64}$') { return $false }
        if (!(Test-Path -LiteralPath $path -PathType Leaf)) {
            if ($Origin -and (Get-ReleaseAllCleanedFixtureOutput $ManifestPath $entry $Origin.commit)) { continue }
            return $false
        }
        if (!$Verified.ContainsKey($path)) { $Verified[$path] = (Get-FileHash -LiteralPath $path).Hash }
        if ($Verified[$path] -ine $entry.sha256 -and !($Origin -and $path -ieq $Origin.runnerPath -and
            $entry.sha256 -in $Origin.runnerHashes) -and !($Origin -and $path -ieq $Origin.supportPath -and
            $entry.sha256 -in $Origin.supportHashes)) { return $false }
    }
    return $true
}

function Test-ReleaseAllLog {
    param([string]$Directory, [string]$Name, [string]$Pattern = '\S')
    $path = Join-Path $Directory $Name
    return ((Test-Path -LiteralPath $path -PathType Leaf) -and
        [bool](Select-String -LiteralPath $path -Pattern $Pattern -CaseSensitive -Quiet))
}

function Test-ReleaseAllRunEvidence {
    param([string]$Directory, [string]$Suite, [string]$Commit)
    $path = Join-Path $Directory 'result.json'
    if ($Suite -cin @('config','constants')) {
        return (Test-ReleaseAllLog $Directory 'run.log' '^status=passed$')
    }
    if ($Suite -ceq 'preset-dialog') {
        return (Test-ReleaseAllLog $Directory 'preset-dialog.stdout.log' '^[1-9][0-9]* checks, 0 failures; no dialog shown, no Explorer launched$')
    }
    if ($Suite -ceq 'lifecycle') {
        $exit = Get-Content -LiteralPath (Join-Path $Directory 'host-exit.json') -Raw | ConvertFrom-Json -AsHashtable
        return ($exit.exit_code -eq 0 -and
            (Test-ReleaseAllLog $Directory 'host.stdout.log' '^[1-9][0-9]* checks, 0 failures; process exit naturally reclaims pinned DLLs$'))
    }
    if ($Suite -ceq 'report') {
        return ((Test-ReleaseAllLog $Directory 'privacy.stdout.log' '^Report privacy and ZIP tests passed$') -and
            (Test-ReleaseAllLog $Directory 'upload-unit.stdout.log' '^Upload unit tests passed$') -and
            (Test-ReleaseAllLog $Directory 'upload-success.stdout.log' '^Upload expectation passed; status=200 ') -and
            (Test-ReleaseAllLog $Directory 'written.stdout.log' '^[1-9][0-9]* checks, 0 failures$'))
    }
    if ($Suite -ceq 'profiles') {
        return ((Test-ReleaseAllLog $Directory 'test.stdout.log' '^[1-9][0-9]* profile store checks passed$') -and
            (Test-ReleaseAllLog $Directory 'restore.stdout.log' '^[1-9][0-9]* fresh process checks passed$'))
    }
    if (!(Test-Path -LiteralPath $path -PathType Leaf)) { return $false }
    $record = Get-Content -LiteralPath $path -Raw | ConvertFrom-Json -AsHashtable
    if ($record['build'] -cne 'passed') { return $false }
    if ($Suite -ceq 'ui') {
        Assert-ReleaseUiSuiteReceipts $Directory
        return $record['run'] -ceq 'passed'
    }
    $expectedSuite = if ($Suite -ceq 'presets') { 'preset-store' } else { $Suite }
    if ($record['suite'] -cne $expectedSuite) { return $false }
    $identity = $record['buildIdentity']
    if ($identity) {
        $manifest = Join-Path $Directory 'inputs.json'
        if ($identity.source.commit -cne $Commit -or $identity.mode -cne 'Off' -or
            $identity.softwareOnly -ne $true -or (Get-FileHash -LiteralPath $manifest).Hash -cne $identity.inputsSha256) {
            return $false
        }
        foreach ($component in 'harness','mock') {
            if ($identity[$component] -and (Get-FileHash -LiteralPath (Join-Path $Directory "$component-inputs.json")).Hash -cne
                $identity[$component].inputsSha256) { return $false }
        }
    }
    if ($Suite -ceq 'vulkan-control-mask') {
        return ($record['run'] -ceq 'not_run' -and $record['skip_reason'] -ceq 'software_only_native_gpu_required')
    }
    if ($record['run'] -cne 'passed') { return $false }
    if ($Suite -ceq 'update') {
        return ((Test-ReleaseAllLog $Directory 'unit.stdout.log') -and (Test-ReleaseAllLog $Directory 'loopback.stdout.log'))
    }
    if ($Suite -ceq 'update-lifecycle') {
        return (Test-ReleaseAllLog $Directory 'host-lifecycle.stdout.log' '^NR_RELEASE_PARITY online-update host_unload_nonblocking_rebuild_state=passed$')
    }
    if ($Suite -ceq 'bridge-motion') {
        return ($identity.cases -ccontains '' -and $identity.cases -ccontains 'ordinary-present-prequeue' -and
            (Test-ReleaseAllLog $Directory 'warp.stdout.log' '^PASS motion GPU regression model_calls=[1-9][0-9]*$') -and
            (Test-ReleaseAllLog $Directory 'warp-ordinary-present-prequeue.stdout.log' '^PASS case=ordinary-present-prequeue evidence=WARP\+MOCK dev=0 '))
    }
    if ($Suite -ceq 'foveated-nr') {
        return (Test-ReleaseAllLog $Directory 'geometry-warp.stdout.log' '^PASS warp foveated guides ')
    }
    return (Test-ReleaseAllLog $Directory 'test.stdout.log')
}

function Read-ReleaseAllPassedSuite {
    param([hashtable]$Origin, [string]$Suite, [hashtable]$Verified)
    if (!$Origin) { return }
    $Origin = Get-ReleaseAllSuiteOrigin $Origin $Suite
    $directory = Join-Path $Origin.path $Suite
    Assert-TestArtifactPath $directory
    $marker = Join-Path $directory 'artifact-lifecycle.json'
    if (!(Test-Path -LiteralPath $marker -PathType Leaf)) { return }
    try {
        $state = Get-Content -LiteralPath $marker -Raw | ConvertFrom-Json -AsHashtable
        if ($state.status -cne 'Passed' -or $state.sourceCommit -cne $Origin.commit -or
            $state.mode -cne 'Standard' -or $state.keepRawArtifacts) { return }
        $files = @(Get-ChildItem -LiteralPath $directory -Force -Recurse)
        if (@($files | Where-Object { $_.Attributes -band [IO.FileAttributes]::ReparsePoint }).Count) { return }
        $manifests = @($files | Where-Object { !$_.PSIsContainer -and $_.Name -like '*inputs.json' })
        if ($Suite -cin @('config','constants','preset-dialog')) {
            # These existing runners record a path-to-SHA map, not inputs.json.
            $map = Get-Content -LiteralPath (Join-Path $directory 'input-hashes.json') -Raw | ConvertFrom-Json -AsHashtable
            $entries = @($map.GetEnumerator() | ForEach-Object { @{path=$_.Key;sha256=$_.Value} })
            if (!(Test-ReleaseAllManifestInputs $entries $Verified $Origin)) { return }
        } elseif (!$manifests.Count) { return }
        if ($Suite -ceq 'lifecycle') {
            $outputs = @(Get-Content -LiteralPath (Join-Path $directory 'outputs.json') -Raw | ConvertFrom-Json -AsHashtable)
            if (!(Test-ReleaseAllManifestInputs $outputs $Verified $Origin)) { return }
        }
        foreach ($manifest in $manifests) {
            $data = Get-Content -LiteralPath $manifest.FullName -Raw | ConvertFrom-Json -AsHashtable -NoEnumerate
            $entries = if ($data -is [Collections.IDictionary]) { $data['inputs'] } else { $data }
            if (!(Test-ReleaseAllManifestInputs @($entries) $Verified $Origin $manifest.FullName)) { return }
        }
        if (!(Test-ReleaseAllRunEvidence $directory $Suite $Origin.commit)) { return }
        return $directory
    } catch { Write-Host "Re-testing $Suite (unusable partial All evidence): $($_.Exception.Message)" }
}

# These are release evidence readers, not compiler inputs. The fixtures use
# Get-ReleaseParityBuildContext; that function and the rest of the file must
# stay byte-identical outside final ordinary/DEV pairing.
function Get-ReleasePairReaderHashes([string]$Repository, [string]$Previous) {
    if ($Previous -cnotmatch '^[0-9a-f]{40}$') { return }
    $relative = 'tools/check-release-experiment-parity.ps1'
    $oldLines = @(& git --no-optional-locks -C $Repository show "${Previous}:$relative")
    if ($LASTEXITCODE -ne 0 -or !$oldLines.Count) { return }
    $old = ($oldLines -join "`n") + "`n"
    $now = [IO.File]::ReadAllText((Join-Path $Repository $relative)).Replace("`r`n","`n")
    function Remove-PairReader([string]$Text) {
        $start = $Text.IndexOf('function Assert-ReleaseParityBuildPair(')
        $end = $Text.IndexOf('function Compare-ReleaseParityCase(', $start)
        if ($start -lt 0 -or $end -le $start) { throw 'Release parity checker function boundaries changed.' }
        return $Text.Remove($start, $end-$start)
    }
    if ((Remove-PairReader $old) -cne (Remove-PairReader $now)) { return }
    return @($old,$old.Replace("`n","`r`n") | ForEach-Object {
        [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($_)))
    })
}