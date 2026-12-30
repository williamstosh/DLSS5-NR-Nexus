#Requires -Version 7.1
[CmdletBinding()]
param([Parameter(Mandatory)][string]$OfflineAssets,
 [ValidatePattern('^\d+\.\d+\.\d+(?:-[A-Za-z0-9.-]+)?$')][string]$Version='2.3.0',
 [string]$OutputDirectory="tmp/nnm/install/$([guid]::NewGuid().ToString('N'))",
 [switch]$PrivateRuntimeOnly,[switch]$AmbiguousOnly,[switch]$SharedAndOfflineOnly,[switch]$RecoverOfflineOnly)
$ErrorActionPreference='Stop'
. (Join-Path $PSScriptRoot '../tests/test-support.ps1')
$output=Initialize-TestOutput $OutputDirectory
$repo=Split-Path -Parent $PSScriptRoot
$store=Join-Path $output 'store'
$engine=Join-Path $output 'engine'
$cache=Join-Path $store 'cache'
$inputRoot=(Resolve-Path -LiteralPath $OfflineAssets).Path
if(!$inputRoot.StartsWith('D:\',[StringComparison]::OrdinalIgnoreCase)){throw 'Test inputs must be on D:.'}
foreach($folder in 'Bridge','Vulkan'){[void][IO.Directory]::CreateDirectory((Join-Path $engine $folder))}
foreach($file in 'Manage.ps1','Inspect.ps1'){Copy-Item -LiteralPath (Join-Path $repo "distribution/bridge/$file") -Destination (Join-Path $engine "Bridge/$file")}
foreach($file in 'Manage.ps1','GameFiles.ps1','Layer.ps1','FindLayer.ps1'){Copy-Item -LiteralPath (Join-Path $repo "distribution/vulkan/$file") -Destination (Join-Path $engine "Vulkan/$file")}
Copy-Item -LiteralPath (Join-Path $repo 'host/reshade-official.lock.json') -Destination (Join-Path $engine 'Bridge/reshade-official.lock.json')
Copy-Item -LiteralPath (Join-Path $repo 'distribution/installer/data/Compatibility.ini') -Destination (Join-Path $engine 'Vulkan/Compatibility.ini')
# Non-runnable PE with one real import, matching the existing cross-API fixture.
function New-ManagerImage([string]$Path,[int]$Bits,[string]$Import){
 [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($Path))
 $b=[byte[]]::new(1024);$pe=64;$optional=$pe+24;$size=if($Bits-eq 32){224}else{240};$section=$optional+$size;$directories=$section-128
 foreach($v in @(@(0,0x5a4d),@(60,$pe),@($pe,0x4550),@(($pe+6),1),@(($directories-4),16),@(($section+8),512),@(($section+12),4096),@(($section+16),512),@(($section+20),512))){[BitConverter]::GetBytes([int]$v[1]).CopyTo($b,$v[0])}
 [BitConverter]::GetBytes([uint16]$(if($Bits-eq 32){0x14c}else{0x8664})).CopyTo($b,$pe+4)
 [BitConverter]::GetBytes([uint16]$size).CopyTo($b,$pe+20)
 [BitConverter]::GetBytes([uint16]2).CopyTo($b,$pe+22)
 [BitConverter]::GetBytes([uint16]$(if($Bits-eq 32){0x10b}else{0x20b})).CopyTo($b,$optional)
 [Text.Encoding]::ASCII.GetBytes('.rdata').CopyTo($b,$section)
 [BitConverter]::GetBytes(4096).CopyTo($b,$directories+8)
 [BitConverter]::GetBytes(40).CopyTo($b,$directories+12)
 [BitConverter]::GetBytes(4352).CopyTo($b,524)
 [Text.Encoding]::ASCII.GetBytes($Import).CopyTo($b,768)
 [IO.File]::WriteAllBytes($Path,$b)
}
New-ManagerImage (Join-Path $store 'native/game.exe') 64 d3d11.dll
New-ManagerImage (Join-Path $store 'bridge/game.exe') 32 ddraw.dll
New-ManagerImage (Join-Path $store 'native-vulkan/game.exe') 64 vulkan-1.dll
New-ManagerImage (Join-Path $store 'ambiguous/game.exe') 32 kernel32.dll
if($SharedAndOfflineOnly-or$RecoverOfflineOnly){
    # The extracted private shell is verified against its pinned source archive on each Manager launch.
    # Provide that already verified immutable tool while withholding all release metadata/archives.
    $empty=Join-Path $store 'empty-offline';[void][IO.Directory]::CreateDirectory($empty)
    $runtime=Join-Path $inputRoot 'PowerShell-7.6.11-win-x64.zip'
    Add-TestReadOnlyInputLink -Directory $output -Source $runtime -Destination (Join-Path $empty ([IO.Path]::GetFileName($runtime)))
}
$testFile=Join-Path $repo 'tests/nnm_install_acceptance.cs'
$csc=Join-Path $env:WINDIR 'Microsoft.NET/Framework64/v4.0.30319/csc.exe'
$exe=Join-Path $output 'InstallAcceptance.exe'
$files=@('NnmAssets.cs','NnmInstallService.cs','GameManager.cs','OfficialSetup.cs','Discovery.cs','GameSelection.cs','Catalog.cs','CatalogSteamTypes.cs','CatalogSteamLabels.cs','InstalledVersions.cs','HostHandoff.cs')|%{Join-Path $repo ('distribution/installer/'+$_)}
$env:TEMP=$output;$env:TMP=$output;$env:TMPDIR=$output
& $csc /nologo /target:exe /platform:x64 "/out:$exe" /r:System.Web.Extensions.dll /r:System.Net.Http.dll /r:System.IO.Compression.dll /r:System.IO.Compression.FileSystem.dll /r:System.Windows.Forms.dll @files $testFile
if($LASTEXITCODE){throw 'Manager installation test compilation failed.'}
& $exe $cache $store $engine $inputRoot ([int][bool]$PrivateRuntimeOnly).ToString() ([int][bool]$AmbiguousOnly).ToString() $Version ([int][bool]$SharedAndOfflineOnly).ToString() ([int][bool]$RecoverOfflineOnly).ToString() 2>&1|Tee-Object -FilePath (Join-Path $output 'result.log')
if($LASTEXITCODE){throw 'Manager installation acceptance failed.'}
