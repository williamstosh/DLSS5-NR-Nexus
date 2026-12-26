#requires -Version 7
# SPDX-License-Identifier: MIT
[CmdletBinding()]
param(
  [Parameter(Mandatory)][string]$Executable,
  [Parameter(Mandatory)][string]$Etl,
  [Parameter(Mandatory)][uint32]$TargetPid,
  [Parameter(Mandatory)][uint32]$SourcePid,
  [string]$ReferenceExecutable,
  [string]$OutputDirectory = (Join-Path $PSScriptRoot "../../tmp/presentmon-source-test/$([guid]::NewGuid().ToString('N'))"),
  [switch]$ExpectHardware,
  [switch]$ExpectNoSource
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot '../../tests/test-support.ps1')
$exe = (Resolve-Path -LiteralPath $Executable).Path
$trace = (Resolve-Path -LiteralPath $Etl).Path
if (!$SourcePid -or !$TargetPid -or $SourcePid -eq $TargetPid -or ($ExpectHardware -and $ExpectNoSource)) {
  throw 'Choose distinct nonzero PIDs and one source expectation.'
}

# Always replay the named ETL, including for negative parser tests.
function Invoke-SourceReplay([string]$Binary, [uint32]$Primary, [string[]]$Options = @(), [int]$ExpectedCode = 0) {
  $start = [Diagnostics.ProcessStartInfo]::new($Binary)
  $start.UseShellExecute = $false
  $start.CreateNoWindow = $true
  $start.RedirectStandardOutput = $start.RedirectStandardError = $true
  foreach ($arg in (@('--etl',$trace,'--pid',"$Primary",'--pcl') + $Options)) { $start.ArgumentList.Add($arg) }
  $process = [Diagnostics.Process]::Start($start)
  $bytes = [IO.MemoryStream]::new()
  try {
    $stdout = $process.StandardOutput.BaseStream.CopyToAsync($bytes)
    $stderr = $process.StandardError.ReadToEndAsync()
    $process.WaitForExit()
    $stdout.GetAwaiter().GetResult() | Out-Null
    $errorText = $stderr.GetAwaiter().GetResult()
    if ($process.ExitCode -ne $ExpectedCode) { throw "Expected exit $ExpectedCode, received $($process.ExitCode). $errorText" }
    $raw = $bytes.ToArray()
    [pscustomobject]@{
      digest = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($raw))
      diagnostics = $errorText.Trim()
      lines = [Text.Encoding]::ASCII.GetString($raw).Split([char]10, [StringSplitOptions]::RemoveEmptyEntries)
    }
  } finally {
    $bytes.Dispose()
    $process.Dispose()
  }
}

$work = Initialize-TestOutput $OutputDirectory
$outcome = 'Failed'
try {
  $file = Join-Path $work "source-$SourcePid.npm1"
  Register-TestDisposable $work $file 'side-stream'
  $options = @('--source-pid',"$SourcePid",'--source-output',$file)
  $primary = Invoke-SourceReplay $exe $TargetPid
  $dual = Invoke-SourceReplay $exe $TargetPid $options
  if ($primary.digest -cne $dual.digest) { throw 'Enabling the source changed the primary wire.' }
  if ($primary.diagnostics -cmatch 'NPM1-SOURCE' -or $dual.diagnostics -cnotmatch "^NPM1-SOURCE pid=$SourcePid (?:[a-z_]+=\d+ ?)+$") {
    throw "Unexpected source counters: $($dual.diagnostics)"
  }
  $stats = [ordered]@{}
  foreach ($pair in ($dual.diagnostics.Split(' ') | Select-Object -Skip 1)) {
    $key, $value = $pair.Split('=')
    $stats[$key] = [uint64]$value
  }
  if ($ReferenceExecutable) {
    $reference = (Resolve-Path -LiteralPath $ReferenceExecutable).Path
    if ($primary.digest -cne (Invoke-SourceReplay $reference $TargetPid).digest) {
      throw 'The reference and primary collector outputs differ.'
    }
    $null = Invoke-SourceReplay $reference $TargetPid $options 2
  }
  $single = Invoke-SourceReplay $exe $SourcePid
  $directFile = Join-Path $work "direct-$SourcePid.npm1"
  Register-TestDisposable $work $directFile 'direct-stream'
  $directOptions = @('--source-primary','--source-output',$directFile)
  if ($ReferenceExecutable) { $null = Invoke-SourceReplay $reference $SourcePid $directOptions 2 }
  $direct = Invoke-SourceReplay $exe $SourcePid $directOptions
  if ($direct.digest -cne $single.digest) { throw 'Direct observation changed the ordinary main stream.' }
  if ($direct.diagnostics -cnotmatch "^NPM1-SOURCE pid=$SourcePid ") { throw 'Direct observation is missing source diagnostics.' }
  if ((Get-FileHash -LiteralPath $file).Hash -ne (Get-FileHash -LiteralPath $directFile).Hash) {
    throw 'Direct and dual source receipts differ. Check for actual cross-process ownership conflicts.'
  }
  $lines = [IO.File]::ReadAllLines($file)
  if ($lines.Count -lt 3 -or $lines[0] -cne $single.lines[0] -or $lines[0] -cnotmatch "^NPM1 HELLO [1-9]\d* $SourcePid$" -or
      $lines[1] -cne 'NPM1 STATUS ready 0' -or $lines[-1] -cne 'NPM1 STATUS ended 0') {
    throw 'Invalid source stream handshake or shutdown.'
  }
  $hardware = [Collections.Generic.HashSet[string]]::new()
  foreach ($line in $single.lines) {
    $d = $line.Split(' ')
    if ($d[1] -ceq 'D' -and $d[8] -ceq 'H') { [void]$hardware.Add(($d[2,3,4,9,10,11] -join '/')) }
  }
  $ordered = @{}
  $counts = [ordered]@{ calls = 0; unknown = 0; discarded = 0; hardware = 0; os = 0 }
  for ($i = 2; $i -lt $lines.Count - 1; $i++) {
    $p = $lines[$i].Split(' ')
    if ($p.Count -ne 8 -or $p[0] -cne 'NPM1' -or $p[1] -cne 'P' -or ![uint64]$p[2] -or $p[6] -cnotmatch '^\d+$' -or
        $p[7] -cnotmatch '^\d+$' -or [uint64]$p[3] -le [uint64]$ordered[$p[2]]) { throw "Invalid source packet at $i." }
    $ordered[$p[2]] = $p[3]
    $counts.calls++
    if ($p[4] -ceq 'U' -and $p[5] -ceq '0') { $counts.unknown++; continue }
    if ($p[4] -ceq 'D' -and $p[5] -ceq '0') { $counts.discarded++; continue }
    if ($p[4] -cne 'S' -or $p[5] -cne '1') { throw "Unexpected source outcome at $i." }
    $d = $lines[++$i].Split(' ')
    if ($d.Count -ne 16 -or $d[0] -cne 'NPM1' -or $d[1] -cne 'D' -or $d[2] -cne $p[2] -or $d[3] -cne $p[3] -or
        [uint64]$d[4] -lt [uint64]$p[3] -or ($d[5,6,7,12,13,14] -join ' ') -cne 'U 0 0 0 0 0') {
      throw "Unmatched or role-contaminated source display at $i."
    }
    if ($d[8] -ceq 'H') {
      if (![uint64]$p[6]) { throw 'Hardware receipt missing its native window.' }
      if (!$hardware.Remove(($d[2,3,4,9,10,11] -join '/'))) { throw 'A source H has no unique single-PID scan.' }
      $counts.hardware++
    } elseif ($d[8] -ceq 'O') { $counts.os++ }
    else { throw 'Unknown source timeline.' }
  }
  if ($ExpectHardware -and (!$counts.hardware -or $hardware.Count)) { throw 'Hardware scan set differs from single-PID replay.' }
  if ($ExpectNoSource -and ($counts.calls -or $stats.dxgi)) { throw 'Unexpected source submissions.' }
  if ($counts.calls -ne $stats.ok -or $stats.submitted -gt $counts.calls -or $counts.hardware -gt $stats.submitted) {
    throw 'Source DXGI or verified packet counts disagree.'
  }
  foreach ($key in 'unknown','discarded','os','hardware') {
    if ($counts[$key] -ne $stats[$key]) { throw "Wrong source counter $key." }
  }
  $digest = (Get-FileHash -LiteralPath $file).Hash
  $null = Invoke-SourceReplay $exe $TargetPid $options 1
  $null = Invoke-SourceReplay $exe $TargetPid @('--source-pid',"$TargetPid",'--source-output',$file) 2
  $null = Invoke-SourceReplay $exe $TargetPid @('--source-pid',"$SourcePid") 2
  $null = Invoke-SourceReplay $exe $TargetPid @('--source-output',$file) 2
  $null = Invoke-SourceReplay $exe $TargetPid @('--source-primary') 2
  $null = Invoke-SourceReplay $exe $TargetPid ($options + '--source-primary') 2
  $null = Invoke-SourceReplay $exe $TargetPid ($directOptions + @('--source-pid',"$SourcePid")) 2
  $null = Invoke-SourceReplay $exe $TargetPid @('--source-pid',"$SourcePid",'--source-output','relative.npm1') 2
  if ((Get-FileHash -LiteralPath $file).Hash -cne $digest) { throw 'An existing file was modified.' }
  [ordered]@{
    evidence = 'ETL_REPLAY'; collector_sha256 = (Get-FileHash -LiteralPath $exe).Hash
    etl_sha256 = (Get-FileHash -LiteralPath $trace).Hash; primary_pid = $TargetPid; source_pid = $SourcePid
    primary_sha256 = $primary.digest; primary_lines = $primary.lines.Count; source_sha256 = $digest
    reference_checked = [bool]$ReferenceExecutable; source = $counts; diagnostics = $stats
    direct_primary_sha256 = $direct.digest; direct_side_checked = $true
  } | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $work 'result.json') -Encoding utf8NoBOM
  Write-Host "PASS ETL source replay, $($primary.lines.Count) primary lines unchanged, $($counts.calls) source packets, $($counts.hardware) H, $($counts.os) O."
  Write-Host $dual.diagnostics
  $outcome = 'Passed'
} finally {
  Complete-TestOutput $work -Outcome $outcome
}
