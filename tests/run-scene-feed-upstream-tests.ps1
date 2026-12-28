[CmdletBinding()]
param(
    [string]$SourceRoot = (Split-Path $PSScriptRoot -Parent),
    [string]$OutputDirectory = (Join-Path $PSScriptRoot ('../tmp/tests/scene-upstream-' + [guid]::NewGuid().ToString('N'))),
    [switch]$EnginesOnly,
    [string]$VcVars64
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'test-support.ps1')

# Upstream tests/scene_feed/CMakeLists.txt builds the CPU fixtures without the hook library or graphics SDKs.
$cases = [ordered]@{
    census_policy = '^census policy: all passed$'
    nexus_census_policy = '^Nexus census RGBA16 UNORM: all passed$'
    constant_copies = '^0 failures$'
    d3d12_bindings = '^d3d12 bindings: all passed$'
    engine_fingerprint = '^PASSED: 0 failure\(s\)$'
    game_inputs = '^game inputs: all checks passed$'
    live_policy = '^live policy: all passed$'
    mip_bias_policy = '^PASSED \(0 failed\)$'
    scene_graph = '^Generic scene graph: [1-9][0-9]* checks, 0 failed \(.+\)$'
    vulkan_observer = '^vulkan observer: all checks passed$'
}
if ($EnginesOnly) { $cases.Clear() }
$cases += [ordered]@{
    ue3_policy = '^PASSED: 0 failure\(s\)$'
    unreal_cvars = '^Unreal console variables: found through the game.s records, set, put back and refused$'
    fromsoft_screen = '^FROMSOFT_SCREEN_TESTS_PASS [1-9][0-9]*/[1-9][0-9]*$'
    fromsoft_older = '^[1-9][0-9]* checks, 0 failed$'
    unity_urp = '^Unity handle calls, URP scale, built-in window guard, camera selection, event and vector ownership passed$'
}
$vendor = Join-Path ([IO.Path]::GetFullPath($SourceRoot)) 'third_party/mfg-unlocker'
$lockPath = Join-Path $vendor 'upstream.lock.json'
$lock = Get-Content -LiteralPath $lockPath -Raw | ConvertFrom-Json -AsHashtable
$directory = Initialize-TestOutput $OutputDirectory
$outcome = 'Failed'
try {
    Initialize-TestBuild $VcVars64
    $compiler = (Get-Command cl.exe -CommandType Application).Path
    $paths = @($PSCommandPath, (Join-Path $PSScriptRoot 'test-support.ps1'), $compiler, $lockPath)
    $results = [ordered]@{}
    $fixtureIncludes = Join-Path $PSScriptRoot 'scene-engine'
    $fromsoft = Join-Path $vendor 'source/native/scene_feed/fromsoft_screen.cpp'
    $support = Join-Path $directory 'fromsoft.obj'
    $common = @('/nologo','/std:c++20','/EHsc','/W4','/WX','/utf-8','/O2','/MT',
        '/DUNICODE','/D_UNICODE','/DNOMINMAX','/DWIN32_LEAN_AND_MEAN',"/I$vendor/source/native","/I$fixtureIncludes")
    Register-TestCompilerOutput -Directory $directory -ObjectPath $support
    & $compiler @common /c $fromsoft "/Fo$support" /sourceDependencies "$directory/fromsoft.dependencies.json" *> "$directory/fromsoft.compile.log"
    if ($LASTEXITCODE) { throw "Upstream FromSoftware build failed: $directory/fromsoft.compile.log" }
    $fromsoftInputs = @($fromsoft) + (Get-Content -LiteralPath "$directory/fromsoft.dependencies.json" -Raw | ConvertFrom-Json).Data.Includes
    foreach ($name in $cases.Keys) {
        if ($name -eq 'nexus_census_policy') {
            $source = Join-Path $PSScriptRoot 'scene_census_policy_tests.cpp'
        } else {
            $relative = "tests/scene_feed/${name}_tests.cpp"
            $source = Join-Path $vendor $relative
            $pin = $lock.files[$relative]
            if (!$pin -or $pin.sha256 -cne $pin.upstream_sha256 -or (Get-FileHash -LiteralPath $source).Hash -ine $pin.sha256) {
                throw "Expected the original upstream fixture: $relative"
            }
        }
        $obj = Join-Path $directory "$name.obj"
        $exe = Join-Path $directory "$name.exe"
        $deps = Join-Path $directory "$name.dependencies.json"
        $arguments = $common + @($source,"/Fo$obj","/Fe$exe",'/sourceDependencies',$deps)
        if ($name.StartsWith('fromsoft_')) { $arguments += $support }
        if ($name -in 'unity_urp','unreal_cvars','fromsoft_screen','fromsoft_older') {
            $arguments += @('/link','user32.lib',"/IMPLIB:$directory/$name.lib")
        }
        Register-TestCompilerOutput -Directory $directory -ObjectPath $obj -ExecutablePath $exe
        $arguments | ConvertTo-Json | Set-Content -LiteralPath "$directory/$name.arguments.json" -Encoding utf8
        & $compiler @arguments *> "$directory/$name.compile.log"
        if ($LASTEXITCODE -ne 0) { throw "Upstream CPU build failed: $directory/$name.compile.log" }
        $includes = (Get-Content -LiteralPath $deps -Raw | ConvertFrom-Json).Data.Includes
        if ($name.StartsWith('fromsoft_')) { $includes += $fromsoftInputs }
        $paths += @($source) + $includes
        foreach ($header in $includes) {
            $key = [IO.Path]::GetRelativePath($vendor, $header).Replace('\','/')
            if ($key.StartsWith('../') -or [IO.Path]::IsPathRooted($key)) { continue }
            if (!$lock.files.Contains($key) -or (Get-FileHash -LiteralPath $header).Hash -ine $lock.files[$key].sha256) {
                throw "Upstream CPU dependency differs from its pin: $key"
            }
        }
        Invoke-TestProcess $exe $directory $name -DeferFailureCleanup
        $receipt = @(Get-Content -LiteralPath "$directory/$name.stdout.log" | Where-Object { $_ -cmatch $cases[$name] })
        if ($receipt.Count -ne 1) { throw "Missing or ambiguous upstream CPU receipt: $name" }
        $results[$name] = @{ receipt=$receipt[0]; executableSha256=(Get-FileHash -LiteralPath $exe).Hash }
    }
    # Compile with the same pinned driver and local reference contracts used
    # by the shipping payload. The fixture uses its own synthetic cameras.
    $clr = Join-Path $env:SystemRoot 'Microsoft.NET/Framework64/v4.0.30319'
    $python = Join-Path $SourceRoot '.local/game-compare-venv/Scripts/python.exe'
    if (!(Test-Path -LiteralPath $python -PathType Leaf)) { $python = (Get-Command python.exe -CommandType Application).Path }
    $unity = Join-Path $vendor 'source/native/scene_feed/unity'
    $fixture = Join-Path $vendor 'tests/scene_feed/UrpTests.cs'
    $inputs = @($fixture) + @('build_urp.py','CoreContract.cs','CanvasContract.cs','RenderCoreContract.cs',
        'UniversalContract.cs','UrpEvents.cs' | ForEach-Object { Join-Path $unity $_ })
    foreach ($source in $inputs) {
        $key = [IO.Path]::GetRelativePath($vendor, $source).Replace('\','/')
        if (!$lock.files.Contains($key) -or (Get-FileHash -LiteralPath $source).Hash -ine $lock.files[$key].sha256) {
            throw "Unity fixture differs from its pin: $key"
        }
    }
    $paths += $inputs + @($python, "$clr/csc.exe", "$clr/mscorlib.dll")
    $managed = Join-Path $directory 'managed'
    foreach ($file in @('SceneFeed.Urp.dll','references/SceneFeed.Urp.dll','references/UnityEngine.CoreModule.dll',
        'references/UnityEngine.UIModule.dll','references/Unity.RenderPipelines.Core.Runtime.dll',
        'references/Unity.RenderPipelines.Universal.Runtime.dll','references/UrpTests.exe')) {
        Register-TestDisposable -Directory $directory -Path "$managed/$file" -Kind 'compiler-intermediate'
    }
    & $python -B "$unity/build_urp.py" "$clr/csc.exe" $managed $fixture *> "$directory/urp.compile.log"
    if ($LASTEXITCODE) { throw "Upstream managed URP build failed: $directory/urp.compile.log" }
    $exe = Join-Path $managed 'references/UrpTests.exe'
    Invoke-TestProcess $exe $directory 'managed' -DeferFailureCleanup
    $receipt = @(Get-Content -LiteralPath "$directory/managed.stdout.log" | Where-Object {
        $_ -ceq 'URP motion input, camera lifetime, canvas exclusions, ownership and restore passed'
    })
    if ($receipt.Count -ne 1) { throw 'Expected one managed URP receipt' }
    $results['managed_urp'] = @{receipt=$receipt[0]; executableSha256=(Get-FileHash -LiteralPath $exe).Hash
        payloadSha256=(Get-FileHash -LiteralPath "$managed/SceneFeed.Urp.dll").Hash}
    @($paths | Sort-Object -Unique | ForEach-Object { @{path=$_; sha256=(Get-FileHash -LiteralPath $_).Hash} }) |
        ConvertTo-Json | Set-Content -LiteralPath "$directory/inputs.json" -Encoding utf8
    [ordered]@{suite='scene-upstream'; build='passed'; run='passed'; evidence='CPU'
        version=$lock.version; commit=$lock.commit; cases=$results} |
        ConvertTo-Json -Depth 5 | Set-Content -LiteralPath "$directory/result.json" -Encoding utf8
    $outcome = 'Passed'
    Write-Host "PASS Scene Feed upstream CPU: $($results.Count) tests, $($lock.version) @ $($lock.commit)"
} finally {
    Complete-TestOutput -Directory $directory -Outcome $outcome
}
