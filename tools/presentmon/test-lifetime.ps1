#requires -Version 7
param([Parameter(Mandatory)][string]$Executable)
$ErrorActionPreference='Stop'
$exe=(Resolve-Path -LiteralPath $Executable).Path
$children=@()
$commands=@()
try {
  # This process is only a PID lifetime fixture. No game, graphics work or files.
  $target=[Diagnostics.Process]::new()
  $target.StartInfo=[Diagnostics.ProcessStartInfo]::new((Get-Process -Id $PID).Path)
  foreach($arg in '-NoLogo','-NoProfile','-NonInteractive','-Command','[Console]::In.ReadLine() | Out-Null') {
    $target.StartInfo.ArgumentList.Add($arg)
  }
  $target.StartInfo.UseShellExecute=$false
  $target.StartInfo.CreateNoWindow=$true
  $target.StartInfo.RedirectStandardInput=$true
  if (!$target.Start()) { throw 'Failed to start PID fixture' }
  for ($i=0; $i -lt 2; $i++) {
    $p=[Diagnostics.Process]::new()
    $p.StartInfo=[Diagnostics.ProcessStartInfo]::new($exe)
    $p.StartInfo.UseShellExecute=$false
    $p.StartInfo.RedirectStandardInput=$true
    $p.StartInfo.RedirectStandardOutput=$true
    $p.StartInfo.CreateNoWindow=$true
    $p.StartInfo.ArgumentList.Add('--pid')
    $p.StartInfo.ArgumentList.Add([string]$target.Id)
    if (!$p.Start()) { throw 'Failed to start collector' }
    $children+=@($p)
    $line=$p.StandardOutput.ReadLineAsync().WaitAsync([TimeSpan]::FromSeconds(8)).Result
    if ($line -eq 'NPM1 STATUS denied 5') {
      if (!$p.WaitForExit(3000) -or $p.ExitCode -eq 0) { throw 'Denied collector did not exit' }
      return 'Verified permission-denied reporting; positive session lifetime requires ETW privileges.'
    }
    if ($line -notmatch "^NPM1 HELLO [1-9][0-9]* $($target.Id)$" -or
        $p.StandardOutput.ReadLineAsync().WaitAsync([TimeSpan]::FromSeconds(8)).Result -ne 'NPM1 STATUS ready 0') {
      throw "Unexpected sampler handshake: $line"
    }
    $commands+=@($p.StandardOutput.ReadToEndAsync())
  }
  $children[0].StandardInput.Close()
  if (!$children[0].WaitForExit(5000) -or $children[1].HasExited -or $children[0].ExitCode) {
    throw 'Closing one subscriber affected its peer or failed to stop it'
  }
  $target.StandardInput.Close()
  if (!$target.WaitForExit(5000) -or !$children[1].WaitForExit(5000) -or $children[1].ExitCode) {
    throw 'The remaining sampler did not follow target process exit'
  }
  foreach ($reader in $commands) {
    if ($reader.Result -notmatch '(?m)^NPM1 STATUS ended 0$') { throw 'Collector did not acknowledge shutdown' }
  }
  $sessions = & logman.exe query -ets | Out-String
  if ($LASTEXITCODE -or $sessions -match "NRNexus\.PM\.$($target.Id)\.") { throw 'ETW session leaked or query failed' }
  'Verified overlapping samplers, isolated shutdown, target exit and ETW cleanup.'
} finally {
  if ($target -and !$target.HasExited) { $target.StandardInput.Close(); [void]$target.WaitForExit(5000) }
  foreach ($p in $children) {
    if (!$p.HasExited) { $p.StandardInput.Close(); [void]$p.WaitForExit(5000) }
    $p.Dispose()
  }
  if ($target) { $target.Dispose() }
}
