[CmdletBinding()]
param(
    [string]$SourceRoot = (Split-Path $PSScriptRoot -Parent),
    [string]$OutputDirectory = (Join-Path $PSScriptRoot ('../tmp/tests/scene-upstream-' + [guid]::NewGuid().ToString('N'))),
    [string]$VcVars64
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'test-support.ps1')

# Upstream tests/scene_feed/CMakeLists.txt builds the CPU fixtures without the hook library or graphics SDKs.
$cases = [ordered]@{
    census_policy = '^census policy: all passed$'
    constant_copies = '^0 failures$'
    d3d12_bindings = '^d3d12 bindings: all passed$'
    engine_fingerprint = '^PASSED: 0 failure\(s\)$'
    game_inputs = '^game inputs: all checks passed$'
    live_policy = '^live policy: all passed$'
    mip_bias_policy = '^PASSED \(0 failed\)$'
    scene_graph = '^Generic scene graph: [1-9][0-9]* checks, 0 failed \(.+\)$'
    vulkan_observer = '^vulkan observer: all checks passed$'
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
    foreach ($name in $cases.Keys) {
        $relative = "tests/scene_feed/${name}_tests.cpp"
        $source = Join-Path $vendor $relative
        $pin = $lock.files[$relative]
        if (!$pin -or $pin.sha256 -cne $pin.upstream_sha256 -or (Get-FileHash -LiteralPath $source).Hash -ine $pin.sha256) {
            throw "Expected the original upstream fixture: $relative"
        }
        $obj = Join-Path $directory "$name.obj"
        $exe = Join-Path $directory "$name.exe"
        $deps = Join-Path $directory "$name.dependencies.json"
        $arguments = @('/nologo','/std:c++20','/EHsc','/W4','/WX','/utf-8','/O2','/MT',
            '/DUNICODE','/D_UNICODE','/DNOMINMAX','/DWIN32_LEAN_AND_MEAN',"/I$vendor/source/native",
            $source,"/Fo$obj","/Fe$exe",'/sourceDependencies',$deps)
        Register-TestCompilerOutput -Directory $directory -ObjectPath $obj -ExecutablePath $exe
        $arguments | ConvertTo-Json | Set-Content -LiteralPath "$directory/$name.arguments.json" -Encoding utf8
        & $compiler @arguments *> "$directory/$name.compile.log"
        if ($LASTEXITCODE -ne 0) { throw "Upstream CPU build failed: $directory/$name.compile.log" }
        $includes = (Get-Content -LiteralPath $deps -Raw | ConvertFrom-Json).Data.Includes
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
