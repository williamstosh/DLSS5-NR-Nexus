[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot '../tools/release-ui-cache.ps1')
$cases = @(
    @{accept=$true; paths=@('tests/run-ui-layout-tests.ps1')},
    @{accept=$true; paths=@('tests/ui_menu_tests.cpp','tools/run-release-preflight.ps1','tools/ci-core.ps1')},
    @{accept=$true; paths=@('tests/ui_layout_tests.cpp')},
    @{accept=$false; paths=@()},
    @{accept=$false; paths=@('tools/run-release-preflight.ps1','tools/ci-core.ps1')},
    @{accept=$false; paths=@('tests/ui_menu_tests.cpp','tests/test-support.ps1')},
    @{accept=$false; paths=@('tests/run-ui-layout-tests.ps1','tools/run-tests.ps1')},
    @{accept=$false; paths=@('tests/run-ui-layout-tests.ps1','tests/fg_native_tests.cpp')},
    @{accept=$false; paths=@('tests/run-ui-layout-tests.ps1','dlssnr.hpp')},
    @{accept=$false; paths=@('tests/run-ui-layout-tests.ps1','host/lock.json')},
    @{accept=$false; paths=@('tests/run-ui-layout-tests.ps1','tools/check-release-experiment-parity.ps1')},
    @{accept=$false; paths=@('tests/run-ui-layout-tests.ps1','tools/release-experiment-parity.json')}
)
foreach ($case in $cases) {
    if ((Test-ReleaseUiRefreshScope $case.paths) -ne $case.accept) {
        throw "Unexpected cache disposition for: $($case.paths -join ', ')"
    }
}
$current = [ordered]@{commit='new';tree='new-tree';hostCommit='host';hostPatchSha256='same';
    dependencies=[ordered]@{dependency='same'};workingInputs=[ordered]@{}}
$prior = Get-ReleaseUiPriorBuildContext $current @{commit='old';tree='old-tree'}
if ($prior.commit -cne 'old' -or $prior.tree -cne 'old-tree' -or $current.commit -cne 'new' -or
    $current.tree -cne 'new-tree' -or $prior.hostCommit -cne $current.hostCommit -or
    $prior.hostPatchSha256 -cne $current.hostPatchSha256 -or
    ($prior.dependencies | ConvertTo-Json -Compress) -cne ($current.dependencies | ConvertTo-Json -Compress)) {
    throw 'Cache source rebinding changed current input/host identity.'
}
"PASS UI-only preflight scope: $($cases.Count) positive and negative checks, immutable context."

$setup = @{BuildProject=(Join-Path $PSScriptRoot 'dlss5.vcxproj');ShaderIncludeDirectory=(Join-Path $PSScriptRoot 'compiled-shaders')}
Assert-ReleaseUiCompileSetup $setup $setup
$compiler = @{compiler=(Join-Path $PSScriptRoot 'cl.exe');compilerSha256=('A' * 64);
    compilerEnvironment=@{CL='/DNR_NEXUS_TEST_WARP_ONLY';_CL_=''}}
Assert-ReleaseUiCompilerIdentity $compiler $compiler
foreach ($case in @(
    { Assert-ReleaseUiCompileSetup $setup @{BuildProject=$setup.BuildProject} },
    { Assert-ReleaseUiCompileSetup $setup @{BuildProject=$setup.BuildProject;ShaderIncludeDirectory=(Join-Path $PSScriptRoot 'foreign-shaders')} },
    { $different=$compiler.Clone();$different.compiler=Join-Path $PSScriptRoot 'copied/cl.exe';Assert-ReleaseUiCompilerIdentity $compiler $different },
    { $different=$compiler.Clone();$different.compilerSha256='B' * 64;Assert-ReleaseUiCompilerIdentity $compiler $different },
    { $different=$compiler.Clone();$different.compilerEnvironment=@{CL='/DOTHER';_CL_=''};Assert-ReleaseUiCompilerIdentity $compiler $different },
    { $different=$compiler.Clone();$different.compilerEnvironment=@{CL=$compiler.compilerEnvironment.CL;_CL_='/DOTHER'};Assert-ReleaseUiCompilerIdentity $compiler $different }
)) {
    $rejected = $false
    try { & $case } catch { $rejected = $true }
    if (!$rejected) { throw 'A changed build or compiler identity was accepted.' }
}
'PASS UI-only preflight build identity: 2 same-input controls, 6 mismatch controls.'

# A source-form release fix may remove only surplus, final Git LF bytes.
. (Join-Path $PSScriptRoot '../tools/release-all-resume.ps1')
$lfCases = @(
    @{before=[byte[]]@(97,10,10);after=[byte[]]@(97,10);accept=$true},
    @{before=[byte[]]@(97,10,98,10,10,10);after=[byte[]]@(97,10,98,10);accept=$true},
    @{before=[byte[]]@(97,10,10);after=[byte[]]@(98,10);accept=$false},
    @{before=[byte[]]@(97,10,10,98,10);after=[byte[]]@(97,10,98,10);accept=$false},
    @{before=[byte[]]@(97,10,98,10);after=[byte[]]@(97,10);accept=$false},
    @{before=[byte[]]@(97,10);after=[byte[]]@(97);accept=$false},
    @{before=[byte[]]@(97,10);after=[byte[]]@(97,10,10);accept=$false},
    @{before=[byte[]]@(97,10,10);after=[byte[]]@(97,10,10);accept=$false},
    @{before=[byte[]]@(97,10,10);after=[byte[]]@();accept=$false}
)
foreach ($case in $lfCases) {
    if ((Test-ReleaseAllTrailingLfRemoval $case.before $case.after) -ne $case.accept) {
        throw 'Incorrect preflight scope decision for a trailing LF change.'
    }
}
"PASS VFG release source-form scope: $($lfCases.Count) trailing-LF and changed-content checks."

# Standard test retention may remove the binary that was produced and tested,
# but it must not make a missing true input or changed receipt acceptable.
. (Join-Path $PSScriptRoot 'test-support.ps1')
$cleanupRoot = Join-Path (Split-Path -Parent $PSScriptRoot) ('tmp/release-fixture-receipt-' + [guid]::NewGuid().ToString('N'))
$fixtureDirectory = Join-Path $cleanupRoot 'scene-fixture'
Assert-TestArtifactPath $fixtureDirectory
[void][IO.Directory]::CreateDirectory($fixtureDirectory)
$manifest = Join-Path $fixtureDirectory 'inputs.json'
$statePath = Join-Path $fixtureDirectory 'artifact-lifecycle.json'
$resultPath = Join-Path $fixtureDirectory 'result.json'
$fixture = Join-Path $fixtureDirectory 'fixture.exe'
$commit = 'a' * 40
$entry = @{path=$fixture;sha256='B' * 64}
$entries = @($entry)
$manifestText = ConvertTo-Json -InputObject $entries
[IO.File]::WriteAllText($manifest, $manifestText)
[IO.File]::WriteAllText((Join-Path $fixtureDirectory 'test.stdout.log'), 'PASS fixture')
$state = @{schema='nr-nexus-test-output/1';entry='run-tests.ps1';status='Passed';sourceCommit=$commit;
    mode='Standard';keepRawArtifacts=$false;cleanupErrors=@();fixtureExecutable='fixture.exe';
    cleanup=@(@{kind='fixture-executable';path='fixture.exe';bytes=128})}
$result = @{suite='scene-fixture';build='passed';run='passed';buildIdentity=@{
    source=@{commit=$commit};mode='Off';softwareOnly=$true;executable='fixture.exe';
    inputsSha256=(Get-FileHash -LiteralPath $manifest).Hash;executableSha256=$entry.sha256}}
[IO.File]::WriteAllText($statePath, (ConvertTo-Json $state -Depth 6))
[IO.File]::WriteAllText($resultPath, (ConvertTo-Json $result -Depth 6))
if (!(Get-ReleaseAllCleanedFixtureOutput $manifest $entry $commit) -or
    !(Test-ReleaseAllManifestInputs $entries @{} @{commit=$commit;runnerPath='';runnerHashes=@();supportPath='';supportHashes=@()} $manifest)) {
    throw 'A legitimately cleaned fixture output was not accepted.'
}
if ((Get-ReleaseAllCleanedFixtureOutput $manifest @{path=$fixture;sha256='C' * 64} $commit) -or
    (Get-ReleaseAllCleanedFixtureOutput $manifest @{path=(Join-Path $fixtureDirectory 'missing-source.hpp');sha256=$entry.sha256} $commit) -or
    (Get-ReleaseAllCleanedFixtureOutput $manifest $entry ('d' * 40))) {
    throw 'An incorrect output identity or missing source input was accepted.'
}
[IO.File]::WriteAllText($manifest, $manifestText + "`n")
if (Get-ReleaseAllCleanedFixtureOutput $manifest $entry $commit) { throw 'A changed manifest was accepted.' }
[IO.File]::WriteAllText($manifest, $manifestText)
$state.cleanup = @()
[IO.File]::WriteAllText($statePath, (ConvertTo-Json $state -Depth 6))
if (Get-ReleaseAllCleanedFixtureOutput $manifest $entry $commit) { throw 'A missing cleanup receipt was accepted.' }
$state.cleanup = @(@{kind='fixture-executable';path='fixture.exe';bytes=128})
[IO.File]::WriteAllText($statePath, (ConvertTo-Json $state -Depth 6))
$result.run = 'failed'
[IO.File]::WriteAllText($resultPath, (ConvertTo-Json $result -Depth 6))
if (Get-ReleaseAllCleanedFixtureOutput $manifest $entry $commit) { throw 'A failed test receipt was accepted.' }
$result.run = 'passed'
[IO.File]::WriteAllText($resultPath, (ConvertTo-Json $result -Depth 6))
[IO.File]::WriteAllText($fixture, 'different executable')
if ((Get-ReleaseAllCleanedFixtureOutput $manifest $entry $commit) -or
    (Test-ReleaseAllManifestInputs $entries @{} @{commit=$commit;runnerPath='';runnerHashes=@();supportPath='';supportHashes=@()} $manifest)) {
    throw 'A present executable with different bytes bypassed normal input validation.'
}
'PASS cleaned fixture evidence: exact receipt accepted; incorrect source, identity, manifest, cleanup, test result and present bytes rejected.'

# Dependency-level proof: normalized output location only; actual compile
# switches, include search order and source identity are not normalized away.
$oldDir=Join-Path $cleanupRoot 'old'
$newDir=Join-Path $cleanupRoot 'new'
if (!(Test-ReleaseAllArguments @('/DTEST=1',"/Fo$oldDir/a.obj","/Fe$oldDir/a.exe") $oldDir @('/DTEST=1',"/Fo$newDir/a.obj","/Fe$newDir/a.exe") $newDir)) {
    throw 'Equivalent actual compile invocations were rejected.'
}
if (Test-ReleaseAllArguments @('/DTEST=1',"/Fo$oldDir/a.obj") $oldDir @('/DTEST=2',"/Fo$newDir/a.obj") $newDir) {
    throw 'Changed compile definition accepted.'
}
$inc=Join-Path $cleanupRoot 'include'
$other=Join-Path $cleanupRoot 'other'
[void][IO.Directory]::CreateDirectory($inc)
[void][IO.Directory]::CreateDirectory($other)
$translation=Join-Path $other 'test.cpp'
[IO.File]::WriteAllText($translation, "#include <same.hpp> `n#if __has_include(<maybe.hpp>)`n#endif")
if (!(Test-ReleaseAllAddedInclude @((Join-Path $inc 'same.hpp')) @($translation) @("/I$inc")) -or
    !(Test-ReleaseAllAddedInclude @((Join-Path $inc 'maybe.hpp')) @($translation) @("/I$inc")) -or
    (Test-ReleaseAllAddedInclude @((Join-Path $inc 'unrelated.hpp')) @($translation) @("/I$inc")) -or
    (Test-ReleaseAllAddedInclude @((Join-Path $cleanupRoot 'foreign/same.hpp')) @($translation) @("/I$inc"))) {
    throw 'Added/shadow include search did not follow actual source and include roots.'
}
'PASS dependency-level argument identity and include shadowing: 6 positive/negative controls.'
$sysLib='C:/Program Files (x86)/Windows Kits/10/Lib/10.0.26100.0/um/x64/user32.lib'
$sdkHeader='C:/Program Files (x86)/Windows Kits/10/Include/10.0.26100.0/um/windows.h'
if (!(Test-ReleaseAllHistoricalSystemLibrary $sysLib @('user32.lib') @($sdkHeader)) -or
    (Test-ReleaseAllHistoricalSystemLibrary $sysLib @($sysLib) @($sdkHeader)) -or
    (Test-ReleaseAllHistoricalSystemLibrary $sysLib @('user32.lib') @($sdkHeader.Replace('26100','22000'))) -or
    (Test-ReleaseAllHistoricalSystemLibrary 'D:/vendor/user32.lib' @('user32.lib') @($sdkHeader))) {
    throw 'Historical named MSVC SDK provenance accepted a different or explicit vendor input.'
}
'PASS historical named system-library provenance: 4 scoped controls.'