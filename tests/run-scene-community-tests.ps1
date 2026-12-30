[CmdletBinding()]
param([string]$DatabaseRepo = (Join-Path (Split-Path (Split-Path $PSScriptRoot -Parent) -Parent) 'NR-Nexus-Database'),
      [string]$Python,
      [string]$Node = 'node')
$ErrorActionPreference = 'Stop'
$repo = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$DatabaseRepo = (Resolve-Path -LiteralPath $DatabaseRepo).Path
$out = [IO.Path]::GetFullPath((Join-Path $repo ('tmp/scene-community-tests-' + [guid]::NewGuid().ToString('N'))))
if (!$out.StartsWith((Join-Path $repo 'tmp') + [IO.Path]::DirectorySeparatorChar,[StringComparison]::OrdinalIgnoreCase)) {
    throw 'Test output must be project tmp'
}
if (!$Python) { $Python = Join-Path $repo '.local/game-compare-venv/Scripts/python.exe' }
$Python = (Resolve-Path -LiteralPath $Python).Path
[void][IO.Directory]::CreateDirectory($out)
$previous = @($env:TEMP,$env:TMP,$env:TMPDIR,$env:PYTHONDONTWRITEBYTECODE)
$server = $null
Push-Location $repo
try {
    $env:TEMP=$env:TMP=$env:TMPDIR=$out
    $env:PYTHONDONTWRITEBYTECODE='1'
    . (Join-Path $PSScriptRoot 'test-support.ps1')
    Initialize-TestBuild
    $hostRoot = Join-Path $repo '.local/renodx'
    $exe = Join-Path $out 'game-tests.exe'
    $obj = Join-Path $out 'game-tests.obj'
    if ((Get-Location).Path -ne $repo -or $env:TEMP -ne $out -or $env:TMP -ne $out -or $env:TMPDIR -ne $out) { throw 'test paths' }
    & cl.exe /nologo /std:c++20 /EHsc /W4 /WX /MT /O2 /utf-8 /DNOMINMAX "/I$repo" "/I$hostRoot/external/json/include" "/I$hostRoot/src" "/I$hostRoot/external/reshade" (Join-Path $PSScriptRoot 'scene_community_tests.cpp') "/Fo$obj" "/Fe$exe" /link /INCREMENTAL:NO /DELAYLOAD:winhttp.dll *> "$out/cpp-build.log"
    if ($LASTEXITCODE) { Get-Content "$out/cpp-build.log"; throw 'C++ build failed' }
    $gameStore = Join-Path $out 'game-store'
    & $exe $gameStore | Tee-Object -FilePath "$out/cpp-results.log"
    if ($LASTEXITCODE) { throw 'C++ core tests failed' }

    $source = Join-Path $repo 'distribution/installer'
    $compiler = Join-Path $env:WINDIR 'Microsoft.NET/Framework64/v4.0.30319/csc.exe'
    $wpf = Join-Path (Split-Path $compiler) 'WPF'
    $manager = Join-Path $out 'manager-tests.exe'
    $arguments = @('/nologo','/platform:x64','/target:exe','/langversion:5','/codepage:65001','/main:NexusSetup.NnmCommunityTests',('/out:'+$manager),
        '/r:System.Web.Extensions.dll','/r:System.Windows.Forms.dll','/r:System.Drawing.dll','/r:System.Xml.Linq.dll','/r:System.Xaml.dll',
        '/r:System.Runtime.Serialization.dll','/r:System.IO.Compression.dll','/r:System.IO.Compression.FileSystem.dll','/r:System.Net.Http.dll')
    foreach ($name in 'WindowsBase','PresentationCore','PresentationFramework','UIAutomationTypes','UIAutomationProvider','UIAutomationClient') {
        $arguments += '/r:' + (Join-Path $wpf ($name + '.dll'))
    }
    $sources = (Get-ChildItem -LiteralPath $source -Filter '*.cs' -File -Recurse | Sort-Object Name).FullName
    & $compiler @arguments @sources (Join-Path $PSScriptRoot 'nnm_community_tests.cs') *> "$out/csharp-build.log"
    if ($LASTEXITCODE) { Get-Content "$out/csharp-build.log"; throw 'Manager build failed' }
    & $manager $gameStore | Tee-Object -FilePath "$out/csharp-results.log"
    if ($LASTEXITCODE) { throw 'Manager core tests failed' }
    & $exe $gameStore --verify-manager | Tee-Object -FilePath "$out/restart-results.log"
    if ($LASTEXITCODE) { throw 'C++ did not see manager receipt' }

    $managerStore = Join-Path $out 'manager-store'
    & $exe $managerStore *> "$out/manager-store.log"
    if ($LASTEXITCODE) { throw 'Synthetic manager store creation failed' }
    $nodeExe = (Get-Command $Node -CommandType Application | Select-Object -First 1).Path
    $sqlite = Join-Path $out 'inbox.sqlite'
    $stdout = Join-Path $out 'server.log'
    $stderr = Join-Path $out 'server-error.log'
    $server = Start-Process -FilePath $nodeExe -ArgumentList @(
        ('"{0}"' -f (Join-Path $PSScriptRoot 'scene_community_loopback.mjs')),
        ('"{0}"' -f $DatabaseRepo), ('"{0}"' -f $sqlite)) -WorkingDirectory $repo -WindowStyle Hidden -PassThru -RedirectStandardOutput $stdout -RedirectStandardError $stderr
    $started = $server.StartTime
    $port = 0
    for ($i=0; $i -lt 60 -and !$port; $i++) {
        if ($server.HasExited) { Get-Content $stderr; throw 'loopback server exited' }
        Start-Sleep -Milliseconds 100
        if (Test-Path -LiteralPath $stdout) {
            $line = Get-Content -LiteralPath $stdout | Select-Object -First 1
            if ($line -match '^READY ([0-9]+)$') { $port = [int]$matches[1] }
        }
    }
    if (!$port) { throw 'loopback port not ready' }
    $url = "http://127.0.0.1:$port/v1/contributions"
    & $exe (Join-Path $gameStore 'large') --post $url | Tee-Object -FilePath "$out/worker-cpp.log"
    if ($LASTEXITCODE) { throw 'WinHTTP receipt failed' }
    & $manager $managerStore --post $url | Tee-Object -FilePath "$out/worker-manager.log"
    if ($LASTEXITCODE) { throw 'Manager receipt failed' }
    $exports = Join-Path $out 'private-review'
    & $Python -B (Join-Path $DatabaseRepo 'tools/intake_review.py') --sqlite $sqlite pull $exports | Tee-Object -FilePath "$out/review-pull.log"
    if ($LASTEXITCODE) { throw 'Private inbox retrieval failed' }
    & $Python -B (Join-Path $PSScriptRoot 'scene_community_review_fixture.py') $exports $DatabaseRepo | Tee-Object -FilePath "$out/review-assert.log"
    if ($LASTEXITCODE) { throw 'Private reassembly integrity failed' }
    Write-Output $out
} finally {
    if ($server -and !$server.HasExited) {
        $owner = Get-Process -Id $server.Id -ErrorAction SilentlyContinue
        if ($owner -and $owner.StartTime -eq $started) { Stop-Process -Id $server.Id }
    }
    $env:TEMP=$previous[0];$env:TMP=$previous[1];$env:TMPDIR=$previous[2];$env:PYTHONDONTWRITEBYTECODE=$previous[3]
    Pop-Location
}
