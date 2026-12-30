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

# Gather actual source receipts across independent checkpoints and their recorded
# ancestors. A stopped aggregate is not a Passed aggregate; its completed child
# receipts can still be independently considered.
function Get-ReleaseAllResumeOrigin {
    param([string[]]$Checkpoint, [string]$Repository, [hashtable]$Setup, [hashtable]$Visited = @{})
    $current = [string](& git --no-optional-locks -C $Repository rev-parse HEAD)
    if ($LASTEXITCODE -ne 0 -or $current -cnotmatch '^[0-9a-f]{40}$') { throw 'Current source identity unavailable.' }
    $origins = [Collections.Generic.List[hashtable]]::new()
    foreach ($root in $Checkpoint) {
        $root = [IO.Path]::GetFullPath($root,$Repository)
        Assert-TestArtifactPath $root
        if ($Visited.ContainsKey($root)) { continue }
        $Visited[$root] = $true
        try {
            $setupReceipt = Get-Content -LiteralPath (Join-Path $root 'all-origin.json') -Raw | ConvertFrom-Json -AsHashtable
            $all = [IO.Path]::GetFullPath($setupReceipt.directory)
            Assert-TestArtifactPath $all
            Assert-ReleaseUiCompileSetup $setupReceipt.setup $Setup @('BuildProject','ShaderIncludeDirectory','PythonExecutable','VulkanIncludeDirectory')
            $state = Get-Content -LiteralPath (Join-Path $all 'artifact-lifecycle.json') -Raw | ConvertFrom-Json -AsHashtable
            $previous = [string]$state.sourceCommit
            if ($state.status -cnotin @('Running','Failed','Passed') -or $state.entry -ine (Join-Path $Repository 'tools/run-tests.ps1') -or
                $previous -cnotmatch '^[0-9a-f]{40}$' -or $state.mode -cne 'Standard' -or $state.keepRawArtifacts) { continue }
            if ($state.status -ceq 'Running') {
                # PID reuse is possible; a live process is sufficient reason not
                # to read a potentially still-mutating checkpoint.
                if (Get-Process -Id $state.ownerPid -ErrorAction SilentlyContinue) { continue }
            }
            $runPath = Join-Path $root 'result.json'
            if (Test-Path -LiteralPath $runPath -PathType Leaf) {
                $run = Get-Content -LiteralPath $runPath -Raw | ConvertFrom-Json -AsHashtable
                if ($run.mode -cne 'Software' -or $run.status -cnotin @('Running','Failed','Passed')) { continue }
            }
            & git --no-optional-locks -C $Repository merge-base --is-ancestor $previous $current
            if ($LASTEXITCODE -ne 0) { continue }
            $origin = @{path=$all;commit=$previous;repository=$Repository;current=$current;checkpoint=$root}
            if (![string]::IsNullOrEmpty([string]$setupReceipt['fgDirectory'])) {
                $fg = [IO.Path]::GetFullPath($setupReceipt.fgDirectory)
                Assert-TestArtifactPath $fg
                $fgState = Get-Content -LiteralPath (Join-Path $fg 'artifact-lifecycle.json') -Raw | ConvertFrom-Json -AsHashtable
                if ($fgState.sourceCommit -cmatch '^[0-9a-f]{40}$') {
                    & git --no-optional-locks -C $Repository merge-base --is-ancestor $fgState.sourceCommit $current
                    if ($LASTEXITCODE -eq 0) {
                        $origins.Add(@{path=(Split-Path -Parent $fg);commit=$fgState.sourceCommit;repository=$Repository;current=$current;checkpoint=$root;onlySuite='fg-native'})
                    }
                }
            }
            $origins.Add($origin)
            $resumePath = Join-Path $all 'resumed-suites.json'
            if (Test-Path -LiteralPath $resumePath -PathType Leaf) {
                $resume = Get-Content -LiteralPath $resumePath -Raw | ConvertFrom-Json -AsHashtable
                foreach ($prior in @(if ($resume['checkpoints']) { $resume.checkpoints } elseif ($resume['checkpoint']) { $resume.checkpoint })) {
                    foreach ($item in @(Get-ReleaseAllResumeOrigin $prior $Repository $Setup $Visited)) { $origins.Add($item) }
                }
            }
        } catch { Write-Host "Ignoring unusable All origin $root : $($_.Exception.Message)" }
    }
    return $origins.ToArray()
}

# Normalize only fixture output paths. All options, include order, defines and
# linker arguments remain part of the actual invocation identity.
function ConvertTo-ReleaseAllArguments([string[]]$Arguments, [string]$Directory) {
    $directory = [IO.Path]::GetFullPath($Directory).TrimEnd([char[]]@('\','/'))
    return @($Arguments | ForEach-Object {
        $_.Replace($directory, '<fixture>', [StringComparison]::OrdinalIgnoreCase).Replace('\','/')
    })
}

function Test-ReleaseAllArguments([string[]]$Previous, [string]$PreviousDirectory, [string[]]$Current, [string]$CurrentDirectory) {
    if (!$Previous.Count -or !$Current.Count) { return $false }
    return ((ConvertTo-Json -Compress -InputObject @(ConvertTo-ReleaseAllArguments $Previous $PreviousDirectory)) -ceq
        (ConvertTo-Json -Compress -InputObject @(ConvertTo-ReleaseAllArguments $Current $CurrentDirectory)))
}

# A new header can shadow an unchanged include without appearing in the old
# compiler dependency list. Search additions against the actual include roots,
# including quote-relative roots of every previously compiled source/header.
function Test-ReleaseAllAddedInclude {
    param([string[]]$AddedPaths,[string[]]$DependencyPaths,[string[]]$Arguments)
    if (!$AddedPaths.Count) { return $false }
    $roots = @($Arguments | ForEach-Object {
        if ($_ -match '^/(?:external:)?I(.+)$') { [IO.Path]::GetFullPath($Matches[1].Trim('"')) }
    })
    $roots += @($DependencyPaths | ForEach-Object { Split-Path -Parent $_ })
    $roots += @($env:INCLUDE -split ';' | Where-Object { $_ -and [IO.Path]::IsPathFullyQualified($_) })
    $tokens = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    $dynamic = $false
    foreach ($path in $DependencyPaths) {
        if (!(Test-Path -LiteralPath $path -PathType Leaf)) { continue }
        foreach ($line in [IO.File]::ReadLines($path)) {
            if ($line -match '^\s*#\s*include\s*[<"]([^>"]+)[>"]' -or $line -match '__has_include\s*\(\s*[<"]([^>"]+)[>"]') {
                [void]$tokens.Add($Matches[1].Replace('\','/'))
            } elseif ($line -match '^\s*#\s*include\s+[^<"]' -or $line -match '__has_include\s*\(') { $dynamic=$true }
        }
    }
    foreach ($added in $AddedPaths) {
        foreach ($root in $roots | Sort-Object -Unique) {
            $relative = [IO.Path]::GetRelativePath($root,$added).Replace('\','/')
            if ($relative -eq '..' -or $relative.StartsWith('../') -or [IO.Path]::IsPathFullyQualified($relative)) { continue }
            if ($tokens.Contains($relative)) { return $true }
            # Macro-expanded includes that actually resolved are represented
            # by the compiler closure. Match a shadow of that path rather than
            # treating any unrelated new repository file as a dependency.
            if ($dynamic -and @($DependencyPaths | Where-Object {
                $_.Replace('\','/').EndsWith('/'+$relative,[StringComparison]::OrdinalIgnoreCase)
            }).Count) { return $true }
        }
    }
    return $false
}
# These fixtures record their produced EXE in the input manifest so the build
# identity binds the actual tested binary. Standard retention intentionally
# removes that executable after a successful run. Validate its original receipt
# rather than requiring the generated output to remain on disk.
function Get-ReleaseAllCleanedFixtureOutput {
    param([string]$ManifestPath, [hashtable]$InputRecord, [string]$Commit, [ValidateSet('Off','On')][string]$ExpectedMode = 'Off')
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
            $identity.source.commit -cne $Commit -or $identity.mode -cne $ExpectedMode -or $identity.softwareOnly -ne $true -or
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

# The orchestration runner can acquire extra receipt/resume wiring without
# changing the executed test. Verify its recorded bytes against its original
# Git blob and the actual auxiliary compile/run bodies against current source;
# current planned arguments, cases and external inputs are separately compared.
function Test-ReleaseAllRunnerExecution {
    param([hashtable]$Origin,[string]$Path,[string]$RecordedSha)
    if (!$Origin -or !$Origin['repository'] -or !$Origin['allowRunnerExecution']) { return $false }
    $relative = [IO.Path]::GetRelativePath($Origin.repository,$Path).Replace('\','/')
    if ($relative -cne 'tools/run-tests.ps1') { return $false }
    $blob = Get-ReleaseAllCommitBlob $Origin.repository $Origin.commit $relative
    $old = [Text.Encoding]::UTF8.GetString($blob).Replace("`r`n","`n")
    $hashes = @($old,$old.Replace("`n","`r`n") | ForEach-Object {
        [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($_)))
    })
    if ($RecordedSha -notin $hashes) { return $false }
    $now = [IO.File]::ReadAllText($Path).Replace("`r`n","`n")
    foreach ($bounds in @(
        @('    $providerFixture = $null','    $dependencies = (Get-Content'),
        @('    if (-not $BuildOnly -and -not $skipVulkanRun) {','    $result = @{suite=$item;')
    )) {
        $texts = foreach ($body in @($old,$now)) {
            $start = $body.IndexOf($bounds[0],[StringComparison]::Ordinal)
            if ($start -lt 0) { return $false }
            $end = $body.IndexOf($bounds[1],$start,[StringComparison]::Ordinal)
            if ($end -le $start) { return $false }
            $body.Substring($start,$end-$start)
        }
        if ($texts[0] -cne $texts[1]) { return $false }
    }
    return $true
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
        if ($Verified[$path] -ine $entry.sha256 -and !(Test-ReleaseAllRunnerExecution $Origin $path $entry.sha256)) {
            # Only the final pairing reader may change without affecting the
            # suite's compiler/build context producer.
            if (!$Origin -or !$Origin['allowRunnerExecution'] -or
                $path -ine (Join-Path $Origin.repository 'tools/check-release-experiment-parity.ps1') -or
                $entry.sha256 -notin @(Get-ReleasePairReaderHashes $Origin.repository $Origin.commit)) { return $false }
        }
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

# Historical MSVC receipts captured the exact compiler and SDK headers but
# did not enumerate the implicit Windows SDK import libraries. For named
# libraries only, the same installed version has affirmative provenance if
# the checked old dependency closure contains that exact SDK's headers.
# Explicit vendor/library paths still require a recorded file hash.
function Test-ReleaseAllHistoricalSystemLibrary {
    param([string]$Path,[string[]]$Arguments,[string[]]$Closure)
    if ([IO.Path]::GetExtension($Path) -ine '.lib' -or
        [IO.Path]::GetFileName($Path) -notin $Arguments) { return $false }
    $normalized = $Path.Replace('\','/')
    $includeRoot = if ($normalized -match '^(.*?/Windows Kits/[^/]+)/Lib/([^/]+)/') {
        "$($Matches[1])/Include/$($Matches[2])/"
    } elseif ($normalized -match '^(.*?/VC/Tools/MSVC/[^/]+)/lib/') {
        "$($Matches[1])/include/"
    }
    if (!$includeRoot) { return $false }
    return [bool]@($Closure | Where-Object { $_.Replace('\','/').StartsWith($includeRoot,[StringComparison]::OrdinalIgnoreCase) }).Count
}
function Test-ReleaseAllExtendedCompilerEnvironment($Recorded) {
    if (!$Recorded) { return $false }
    foreach ($key in @('INCLUDE','LIB')) {
        if ($Recorded.ContainsKey($key) -and [string]$Recorded[$key] -cne [string][Environment]::GetEnvironmentVariable($key)) { return $false }
    }
    return $true
}
function Get-ReleaseAllSuiteOrigin {
    param([hashtable[]]$Origin,[string]$Suite,[string]$SelectedPath)
    if (!$SelectedPath) { return }
    foreach ($candidate in $Origin) {
        if ($candidate['onlySuite'] -and $candidate.onlySuite -cne $Suite) { continue }
        if ((Join-Path $candidate.path $Suite) -ieq $SelectedPath) { return $candidate }
    }
}
function Read-ReleaseAllPassedSuite {
    param([hashtable[]]$Origin, [string]$Suite, [hashtable]$Verified,
        [string[]]$Arguments, [string]$Directory, [string[]]$InputPaths, [string[]]$Cases,
        [string[]]$DispatchInputs, [hashtable]$Proof, [string]$SelectedPath)
    if ($Proof) {
        if (!$SelectedPath -or $Proof.origin -ine $SelectedPath) { return }
        $Arguments = @($Proof['arguments'])
        $Directory = [string]$Proof['directory']
        $InputPaths = @($Proof['inputPaths'])
        $Cases = @($Proof['cases'])
        $DispatchInputs = @($Proof['dispatchInputs'])
    }
    foreach ($candidate in $Origin) {
        if ($candidate['onlySuite'] -and $candidate.onlySuite -cne $Suite) { continue }
        # Compiler execution equivalence belongs to this suite's invocation,
        # not to other delegated or compiled children of the same ancestor.
        $candidate = $candidate.Clone()
        $source = Join-Path $candidate.path $Suite
        if ($SelectedPath -and $source -ine $SelectedPath) { continue }
        Assert-TestArtifactPath $source
        $marker = Join-Path $source 'artifact-lifecycle.json'
        if (!(Test-Path -LiteralPath $marker -PathType Leaf)) { continue }
        try {
            $state = Get-Content -LiteralPath $marker -Raw | ConvertFrom-Json -AsHashtable
            if ($state.status -cne 'Passed' -or $state.sourceCommit -cne $candidate.commit -or
                $state.mode -cne 'Standard' -or $state.keepRawArtifacts -or @($state.cleanupErrors).Count) { continue }
            $files = @(Get-ChildItem -LiteralPath $source -Force -Recurse)
            if (@($files | Where-Object { $_.Attributes -band [IO.FileAttributes]::ReparsePoint }).Count) { continue }
            $manifests = @($files | Where-Object { !$_.PSIsContainer -and $_.Name -like '*inputs.json' })
            $allEntries = [Collections.Generic.List[object]]::new()
            $compilerReceipts = [Collections.Generic.List[object]]::new()
            $candidate["allowRunnerExecution"] = [bool]$Arguments
            if ($Suite -cin @('config','constants','preset-dialog')) {
                $map = Get-Content -LiteralPath (Join-Path $source 'input-hashes.json') -Raw | ConvertFrom-Json -AsHashtable
                foreach ($pair in $map.GetEnumerator()) { $allEntries.Add(@{path=$pair.Key;sha256=$pair.Value}) }
            } elseif (!$manifests.Count) { continue }
            if ($Suite -ceq 'lifecycle') {
                $outputs = @(Get-Content -LiteralPath (Join-Path $source 'outputs.json') -Raw | ConvertFrom-Json -AsHashtable)
                if (!(Test-ReleaseAllManifestInputs $outputs $Verified $candidate)) { continue }
            }
            $valid = $true
            foreach ($manifest in $manifests) {
                $data = Get-Content -LiteralPath $manifest.FullName -Raw | ConvertFrom-Json -AsHashtable -NoEnumerate
                $entries = if ($data -is [Collections.IDictionary]) { $data['inputs'] } else { $data }
                if (!(Test-ReleaseAllManifestInputs @($entries) $Verified $candidate $manifest.FullName)) { $valid=$false;break }
                foreach ($entry in $entries) { $allEntries.Add($entry) }
                if ($data -is [Collections.IDictionary] -and ($data["dependencies"] -or $data["arguments"])) { $compilerReceipts.Add($data) }
            }
            if (!$valid) { continue }
            $entryPaths = @($allEntries | ForEach-Object { $_.path })
            if (@($DispatchInputs).Count -and $DispatchInputs) {
                # A delegate has its own execution code. Require its current
                # invocation input closure, not merely a parent All pass.
                if (@($DispatchInputs | Where-Object { $_ -and $_ -notin $entryPaths }).Count) { continue }
                $added = @(& git --no-optional-locks -C $candidate.repository diff --diff-filter=A --no-renames --name-only $candidate.commit $candidate.current)
                if ($LASTEXITCODE -ne 0) { continue }
                $addedPaths = @($added | ForEach-Object { Join-Path $candidate.repository $_ })
                foreach ($receipt in $compilerReceipts) {
                    if (!$receipt['dependencies'] -or !$receipt['arguments'] -or
                        !(Test-ReleaseAllManifestInputs @($receipt.dependencies) $Verified $candidate) -or
                        !(Test-ReleaseAllManifestInputs @($receipt.arguments) $Verified $candidate)) { $valid=$false;break }
                    Assert-ReleaseUiCompilerIdentity $receipt (Get-ReleaseUiCompilerIdentity)
                    if (!(Test-ReleaseAllExtendedCompilerEnvironment $receipt.compilerEnvironment)) { $valid=$false;break }
                    $allArgs = @($receipt.arguments | ForEach-Object { Get-Content -LiteralPath $_.path -Raw | ConvertFrom-Json })
                    foreach ($dependencyRecord in $receipt.dependencies) {
                        $data = (Get-Content -LiteralPath $dependencyRecord.path -Raw | ConvertFrom-Json).Data
                        $closure = @($data.Source) + @($data.Includes)
                        if (@($closure | Where-Object { $_ -and $_ -notin $entryPaths }).Count -or
                            (Test-ReleaseAllAddedInclude $addedPaths $closure $allArgs)) { $valid=$false;break }
                    }
                }
                if (!$valid) { continue }
                if (!$compilerReceipts.Count) {
                foreach ($dependency in @($files | Where-Object { !$_.PSIsContainer -and $_.Name -like '*dependencies.json' })) {
                    $data = (Get-Content -LiteralPath $dependency.FullName -Raw | ConvertFrom-Json).Data
                    $closure = @($data.Source) + @($data.Includes)
                    if (@($closure | Where-Object { $_ -and $_ -notin $entryPaths }).Count) { $valid=$false;break }
                    $arg = $dependency.FullName -replace 'dependencies\.json$','arguments.json'
                    if (!(Test-Path -LiteralPath $arg -PathType Leaf)) { $valid=$false;break }
                    $actualArgs = @(Get-Content -LiteralPath $arg -Raw | ConvertFrom-Json)
                    if (Test-ReleaseAllAddedInclude $addedPaths $closure $actualArgs) { $valid=$false;break }
                }
                }
                if (!$valid) { continue }
            } elseif (@($Arguments).Count -and $Arguments) {
                $record = Get-Content -LiteralPath (Join-Path $source 'result.json') -Raw | ConvertFrom-Json -AsHashtable
                $identity = $record['buildIdentity']
                if (!$identity -or !$identity['argumentsSha256'] -or !$identity['dependenciesSha256']) { continue }
                Assert-ReleaseUiCompilerIdentity $identity (Get-ReleaseUiCompilerIdentity)
                if (!(Test-ReleaseAllExtendedCompilerEnvironment $identity.compilerEnvironment)) { continue }
                if ($identity.ContainsKey('runtimeEnvironment')) {
                    $envNow = @(Get-ChildItem Env:NR_NEXUS_TEST_* | Where-Object Name -NotIn @('NR_NEXUS_TEST_RETENTION','NR_NEXUS_TEST_KEEP_RAW') |
                        Sort-Object Name | ForEach-Object { "$($_.Name)=$($_.Value)" })
                    if ((ConvertTo-Json -Compress -InputObject $envNow) -cne (ConvertTo-Json -Compress -InputObject @($identity.runtimeEnvironment))) { continue }
                }
                $argPath = Join-Path $source 'arguments.json'
                $depPath = Join-Path $source 'dependencies.json'
                if ((Get-FileHash -LiteralPath $argPath).Hash -ine $identity.argumentsSha256 -or
                    (Get-FileHash -LiteralPath $depPath).Hash -ine $identity.dependenciesSha256) { continue }
                $oldArgs = Get-Content -LiteralPath $argPath -Raw | ConvertFrom-Json
                if (!(Test-ReleaseAllArguments @($oldArgs) $source $Arguments $Directory)) { continue }
                if ($Cases -and @($Cases | Where-Object { $_ -cnotin @($identity.cases) }).Count) { continue }
                $dependencies = (Get-Content -LiteralPath $depPath -Raw | ConvertFrom-Json).Data
                $closure = @($dependencies.Source) + @($dependencies.Includes)
                if (@($closure | Where-Object { $_ -and $_ -notin $entryPaths }).Count) { continue }
                if (@($InputPaths | Where-Object { $_ -and $_ -notin $entryPaths -and !(Test-ReleaseAllHistoricalSystemLibrary $_ $Arguments $closure) }).Count) { continue }
                $added = @(& git --no-optional-locks -C $candidate.repository diff --diff-filter=A --no-renames --name-only $candidate.commit $candidate.current)
                if ($LASTEXITCODE -ne 0) { continue }
                if (Test-ReleaseAllAddedInclude @($added | ForEach-Object { Join-Path $candidate.repository $_ }) $closure $Arguments) { continue }
                $exe = Join-Path $source $identity.executable
                if (Test-Path -LiteralPath $exe -PathType Leaf) {
                    if ((Get-FileHash -LiteralPath $exe).Hash -ine $identity.executableSha256) { continue }
                } elseif (!(Get-ReleaseAllCleanedFixtureOutput (Join-Path $source 'inputs.json') @{path=$exe;sha256=$identity.executableSha256} $candidate.commit)) { continue }
            } else { continue }
            if (!(Test-ReleaseAllRunEvidence $source $Suite $candidate.commit)) { continue }
            return $source
        } catch { Write-Host "Re-testing $Suite (unusable partial All evidence at $source): $($_.Exception.Message)" }
    }
}
# The runner dot-sources the checker only to identify the actual source,
# host and dependency context. Registration and final pairing separately
# execute against the current checker, not the historical one.
function Get-ReleasePairReaderHashes([string]$Repository, [string]$Previous) {
    if ($Previous -cnotmatch '^[0-9a-f]{40}$') { return }
    $relative = 'tools/check-release-experiment-parity.ps1'
    $raw = Get-ReleaseAllCommitBlob $Repository $Previous $relative
    $old = [Text.Encoding]::UTF8.GetString($raw).Replace("`r`n","`n")
    $now = [IO.File]::ReadAllText((Join-Path $Repository $relative)).Replace("`r`n","`n")
    $sources = foreach ($body in @($old,$now)) {
        $tokens = $null; $errors = $null
        $ast = [Management.Automation.Language.Parser]::ParseInput($body,[ref]$tokens,[ref]$errors)
        if ($errors.Count) { return }
        $functions = @{}
        $dotSourceStatements = [Collections.Generic.List[string]]::new()
        foreach ($statement in $ast.EndBlock.Statements) {
            if ($statement -is [Management.Automation.Language.FunctionDefinitionAst]) {
                $functions[$statement.Name] = $statement.Extent.Text
            } else {
                $dotSourceStatements.Add($statement.Extent.Text)
                if ($statement.Extent.Text -ceq 'if ($MyInvocation.InvocationName -eq ''.'') { return }') { break }
            }
        }
        if (!$functions['Get-ReleaseParityBuildContext'] -or !$functions['Get-ReleaseParityGitRevision'] -or
            $dotSourceStatements.Count -ne 1) { return }
        [ordered]@{buildContext=$functions['Get-ReleaseParityBuildContext'];gitRevision=$functions['Get-ReleaseParityGitRevision'];
            dotSource=@($dotSourceStatements);parameters=$ast.ParamBlock.Extent.Text} | ConvertTo-Json -Depth 4 -Compress
    }
    if ($sources.Count -ne 2 -or $sources[0] -cne $sources[1]) { return }
    return @($old,$old.Replace("`n","`r`n") | ForEach-Object {
        [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($_)))
    })
}
