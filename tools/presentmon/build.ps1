#requires -Version 7
[CmdletBinding()]
param([Parameter(Mandatory)][string]$OutputDirectory, [string]$SourceCache, [switch]$VerifyWriterMatch)
$ErrorActionPreference = 'Stop'
$repo = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
$output = [IO.Path]::GetFullPath($OutputDirectory)
$lock = Get-Content -Raw -LiteralPath (Join-Path $PSScriptRoot upstream.lock.json) | ConvertFrom-Json -AsHashtable
if (-not $SourceCache) { $SourceCache = Join-Path $repo "tmp/presentmon-source/$($lock.commit)" }
$scratch = [IO.Path]::GetFullPath((Join-Path $repo 'tmp/presentmon-build'))
$work = Join-Path $scratch ([Guid]::NewGuid().ToString('N'))
$cache = [IO.Path]::GetFullPath($SourceCache)
$oldTemp = @($env:TEMP, $env:TMP, $env:TMPDIR)
$oldTelemetry = $env:VSCMD_SKIP_SENDTELEMETRY
try {
  [IO.Directory]::CreateDirectory($work) | Out-Null
  $env:TEMP = $env:TMP = $env:TMPDIR = $work
  $env:VSCMD_SKIP_SENDTELEMETRY = '1'
  $stage = Join-Path $work source
  foreach ($relative in $lock.files.Keys) {
    $file = Join-Path $cache $relative
    $want = $lock.files[$relative]
    if (-not (Test-Path -LiteralPath $file)) {
      [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($file)) | Out-Null
      $download = Join-Path $work source.download
      $url = "https://raw.githubusercontent.com/GameTechDev/PresentMon/$($lock.commit)/$relative"
      Invoke-WebRequest -Uri $url -OutFile $download -MaximumRetryCount 2
      if ((Get-FileHash -LiteralPath $download).Hash -ne $want) { throw "Hash mismatch: $relative" }
      try { [IO.File]::Move($download,$file) } catch [IO.IOException] {
        if (-not (Test-Path -LiteralPath $file)) { throw }
      }
    }
    if ((Get-FileHash -LiteralPath $file).Hash -ne $want) { throw "Hash mismatch in cache: $relative" }
    $destination = Join-Path $stage $relative
    [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($destination)) | Out-Null
    [IO.File]::Copy($file,$destination,$true)
  }
  Push-Location $repo
  try {
    $prefix = [IO.Path]::GetRelativePath($repo,$stage).Replace('\','/')
    & git apply --no-index --whitespace=nowarn "--directory=$prefix" (Join-Path $PSScriptRoot standalone.patch)
    if ($LASTEXITCODE) { throw 'PresentData patch did not apply' }
  } finally { Pop-Location }
  $vswhere = Join-Path ([Environment]::GetEnvironmentVariable('ProgramFiles(x86)')) 'Microsoft Visual Studio/Installer/vswhere.exe'
  $vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
  if (-not $vs) { throw 'Visual Studio C++ x64 Build Tools are required' }
  $vc = Join-Path $vs 'VC/Auxiliary/Build/vcvarsall.bat'
  $files = @((Join-Path $PSScriptRoot main.cpp), (Join-Path $stage 'IntelPresentMon/CommonUtilities/Hash.cpp'))
  $files += (Get-ChildItem -LiteralPath (Join-Path $stage PresentData) -File -Filter '*.cpp').FullName
  $exe = Join-Path $work nexus-presentmon.exe
  $rsp = @('/nologo','/MP2','/utf-8','/EHsc','/O2','/Gy','/Gw','/MT','/std:c++latest','/DNDEBUG','/DUNICODE','/D_UNICODE',
    '/DWIN32_LEAN_AND_MEAN','/DNOMINMAX',('/I"{0}"' -f $PSScriptRoot),('/I"{0}\PresentData"' -f $stage))
  $rsp += $files | ForEach-Object { '"{0}"' -f $_ }
  $rsp += @('/link','/OPT:REF','/OPT:ICF','/INCREMENTAL:NO',('/OUT:"{0}"' -f $exe),
    'advapi32.lib','ole32.lib','tdh.lib','user32.lib')
  [IO.File]::WriteAllLines((Join-Path $work compile.rsp),[string[]]@(($rsp -join ' ')),[Text.UnicodeEncoding]::new($false,$true))
  Push-Location $work
  try {
    $compile = ('call "{0}" x64 >nul && cl.exe @compile.rsp' -f $vc)
    if ($VerifyWriterMatch) {
      $compile += (' && cl.exe /nologo /std:c++20 /EHsc /MT "{0}" /Fe:writer-test.exe && writer-test.exe' -f (Join-Path $PSScriptRoot test-writer.cpp))
    }
    & $env:ComSpec /d /c $compile
    if ($LASTEXITCODE -or -not (Test-Path -LiteralPath $exe)) { throw 'Portable collector build failed' }
  } finally { Pop-Location }
  [IO.Directory]::CreateDirectory($output) | Out-Null
  [IO.File]::Copy($exe,(Join-Path $output nexus-presentmon.exe),$true)
  Get-Item -LiteralPath (Join-Path $output nexus-presentmon.exe)
  $target = (Resolve-Path -LiteralPath $work).Path
  if ([IO.Path]::GetDirectoryName($target) -ne $scratch -or [IO.Path]::GetFileName($target) -notmatch '^[0-9a-f]{32}$') {
    throw 'Unexpected scratch directory during cleanup'
  }
  Remove-Item -LiteralPath $target -Recurse -Force
} finally {
  $env:TEMP, $env:TMP, $env:TMPDIR = $oldTemp
  $env:VSCMD_SKIP_SENDTELEMETRY = $oldTelemetry
}
