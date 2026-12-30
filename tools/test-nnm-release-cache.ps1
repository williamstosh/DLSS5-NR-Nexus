#Requires -Version 7.1
param([string]$OutputDirectory="tmp/nnm/release-cache/$([guid]::NewGuid().ToString('N'))")
$ErrorActionPreference='Stop'
$repo=Split-Path $PSScriptRoot -Parent; Set-Location $repo
. (Join-Path $PSScriptRoot '../tests/test-support.ps1')
$output=Initialize-TestOutput $OutputDirectory
$env:TEMP=$env:TMP=$env:TMPDIR=$output
$csc=Join-Path $env:WINDIR 'Microsoft.NET/Framework64/v4.0.30319/csc.exe'
$exe=Join-Path $output 'ReleaseCacheFixture.exe'
$files=@('NnmAssets.cs','NnmInstallService.cs','GameManager.cs','OfficialSetup.cs','Discovery.cs','GameSelection.cs','Catalog.cs','CatalogSteamTypes.cs','CatalogSteamLabels.cs','InstalledVersions.cs','HostHandoff.cs')|%{Join-Path $repo ('distribution/installer/'+$_)}
& $csc /nologo /target:exe /platform:x64 "/out:$exe" /r:System.Web.Extensions.dll /r:System.Net.Http.dll /r:System.IO.Compression.dll /r:System.IO.Compression.FileSystem.dll /r:System.Windows.Forms.dll @files (Join-Path $repo 'tests/nnm_release_cache.cs')
if($LASTEXITCODE){throw 'Manager release cache fixture compilation failed.'}
& $exe $output 2>&1|Tee-Object -FilePath (Join-Path $output 'result.log')
if($LASTEXITCODE){throw 'Manager release cache fixture failed.'}
