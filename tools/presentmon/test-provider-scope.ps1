#requires -Version 7
param([Parameter(Mandatory)][string]$Executable, [Parameter(Mandatory)][string]$WorkDirectory, [switch]$ExpectGlobal)
$ErrorActionPreference = 'Stop'
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
$work = [IO.Path]::GetFullPath($WorkDirectory)
if (!$work.StartsWith((Join-Path $root 'tmp')+'\', [StringComparison]::OrdinalIgnoreCase)) { throw 'Use the project tmp directory' }
[IO.Directory]::CreateDirectory($work) | Out-Null
$work = (Resolve-Path -LiteralPath $work).Path
$exe = (Resolve-Path -LiteralPath $Executable).Path
$fixture = Join-Path $work 'writer-scope-fixture.exe'
$oldTemp = @($env:TEMP, $env:TMP, $env:TMPDIR)
try {
  $env:TEMP = $env:TMP = $env:TMPDIR = $work
  if (!(Test-Path -LiteralPath $fixture)) {
    $vswhere = Join-Path ([Environment]::GetEnvironmentVariable('ProgramFiles(x86)')) 'Microsoft Visual Studio/Installer/vswhere.exe'
    $vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (!$vs) { throw 'Visual C++ x64 Build Tools required' }
    $vc = Join-Path $vs 'VC/Auxiliary/Build/vcvarsall.bat'
    Push-Location $work
    try {
      & $env:ComSpec /d /c ('call "{0}" x64 >nul && cl.exe /nologo /std:c++20 /EHsc /MT "{1}" /Fe:writer-scope-fixture.exe advapi32.lib' -f $vc,(Join-Path $PSScriptRoot 'test-provider-scope.cpp'))
      if ($LASTEXITCODE -or !(Test-Path -LiteralPath $fixture)) { throw 'Scope fixture build failed' }
    } finally { Pop-Location }
  }
  function Start-Child([string]$path, [string[]]$arguments) {
    $process = [Diagnostics.Process]::new()
    $process.StartInfo = [Diagnostics.ProcessStartInfo]::new($path)
    $process.StartInfo.WorkingDirectory = $work
    $process.StartInfo.UseShellExecute = $false
    $process.StartInfo.RedirectStandardInput = $true
    $process.StartInfo.RedirectStandardOutput = $true
    $process.StartInfo.CreateNoWindow = $true
    foreach($arg in $arguments) { $process.StartInfo.ArgumentList.Add($arg) }
    if (!$process.Start()) { throw 'Scope test child failed to start' }
    return $process
  }
  function Read-Line($process) {
    return $process.StandardOutput.ReadLineAsync().WaitAsync([TimeSpan]::FromSeconds(8)).Result
  }
  function Read-Enabled($process) {
    $process.StandardInput.WriteLine('check')
    $process.StandardInput.Flush()
    switch (Read-Line $process) {
      'enabled 0' { return $false }
      'enabled 1' { return $true }
      default { throw 'Unexpected provider enable state' }
    }
  }
  foreach ($mode in 'early','late') {
    $target = $other = $collector = $null
    try {
      $target = Start-Child $fixture @($mode)
      $otherMode = if ($mode -eq 'early') { 'late' } else { 'early' }
      $other = Start-Child $fixture @($otherMode)
      if ((Read-Line $target) -ne 'ready' -or (Read-Line $other) -ne 'ready') { throw 'Fixture handshake failed' }
      $early = if ($mode -eq 'early') { $target } else { $other }
      if (Read-Enabled $early) { throw 'Another session already enables the writer; run this isolated CPU-only test after capture ends' }
      $collector = Start-Child $exe @('--pid',[string]$target.Id)
      if ((Read-Line $collector) -notmatch "^NPM1 HELLO [1-9][0-9]* $($target.Id)$" -or (Read-Line $collector) -ne 'NPM1 STATUS ready 0') { throw 'Collector handshake failed' }
      $remainder = $collector.StandardOutput.ReadToEndAsync()
      $wanted = Read-Enabled $target
      $unrelated = Read-Enabled $other
      if (!$wanted -or $unrelated -ne $ExpectGlobal.IsPresent) { throw "Writer scope failed: target=$wanted unrelated=$unrelated target_registration=$mode" }
      $collector.StandardInput.Close()
      if (!$collector.WaitForExit(8000) -or $collector.ExitCode -or $remainder.Result -notmatch 'NPM1 STATUS ended 0') { throw 'Collector failed to close owned session' }
      if ((Read-Enabled $target) -or (Read-Enabled $other)) { throw 'Writer still enabled after collector closed' }
      "Writer registration=$mode target=$wanted unrelated=$unrelated; disabled after owned session closed"
    } finally {
      foreach ($p in @($collector,$target,$other)) {
        if ($p) {
          if (!$p.HasExited) { $p.StandardInput.Close(); [void]$p.WaitForExit(8000) }
          $p.Dispose()
        }
      }
    }
  }
} finally { $env:TEMP,$env:TMP,$env:TMPDIR = $oldTemp }
