# CPU only. No fixture processes, window access or graphics devices.
[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'carrier_recovery_checks.ps1')

function New-RecoveryExample([string]$Mode) {
    $run = [ordered]@{ mode=$Mode; api='dx11'; frequency=1000; ack=$true; sourcePid=21; hwnd=341; sourceCreated=11
        foreground=@{pid=21;created=11;hwnd=341}
        firstPid=22; firstCreated=12; firstExit=$(if ($Mode -eq 'Close') { 0 } else { 91 }); secondPid=23
        secondCreated=13; secondExit=0; armQpc=190 }
    $rows = @()
    $log = ''
    foreach ($generation in 1,2) {
        $begin = 100*$generation
        $base = @{ source_pid=21; processor_pid=21+$generation; generation=$generation; session_qpc=$begin; schema=1 }
        $log += "NR-BRIDGE source_pid=21 source_hwnd=341 api=dx11 carrier_pid=$($base.processor_pid) generation=$generation route=direct" + [Environment]::NewLine
        $rows += [pscustomobject]($base + @{ type='session'; source_window=341; output_window=341+$generation
            source_bits=32; laa=$false; api=0xb000; width=1280; height=720; format=87; color=0; luid_high=0; luid_low=1; frequency=1000 })
        foreach ($i in 1..8) {
            $qpc = $begin + 10*$i
            $rows += [pscustomobject]($base + @{ type='frame'; visible=$true; editing=$false; redraw=$false; present_result=0
                sequence=$qpc; ready_value=$qpc; source_qpc=$qpc; source_submitted_qpc=$qpc+1; acquired_qpc=$qpc+2
                submitted_qpc=$qpc+3; presented_qpc=$qpc+4 })
        }
        if ($generation -eq 2 -or $Mode -eq 'Close') {
            $rows += [pscustomobject]($base + @{ type='memory'; final=$true; status=4; error=0; records_dropped=0; records_written=8 })
        }
    }
    @{ Run=$run; Rows=$rows; SourceLog=$log; SourceFrames=@(@{present_qpc=191;return_qpc=192;status=0},@{present_qpc=193;return_qpc=194;status=0}) }
}

foreach ($mode in 'Abort','Close') {
    $good = New-RecoveryExample $mode
    $result = Assert-CarrierRecovery @good
    if ($result.sourcePresentsDuringGap -ne 2 -or $result.carriers[0].drainObserved -ne ($mode -eq 'Close') -or
        $result.armToVisiblePresentMs -ne 24) { throw 'Invalid recovery summary.' }
}
if ((Get-RecoveryEventKey test Close $good.Rows[0] 11 12) -cne 'Local\NRNexusFixture.test.Close.21.11.341.22.12.342') {
    throw 'Unexpected event identity.'
}
$cases = @(
    { $bad.Run.foreground.pid=31 }, { $bad.Run.foreground.hwnd=123 }, { $bad.Run.foreground.created=12 },
    { $bad.Run.ack=$false }, { $bad.Run.firstExit=0 }, { $bad.Run.secondExit=91 },
    { $bad.Run.secondPid=22 }, { $bad.Run.secondCreated=10 }, { $bad.SourceFrames=@() },
    { $bad.Rows[9].luid_low=2 }, { $bad.Rows[9].source_window=444 }, { $bad.Rows[9].generation=1 },
    { $bad.Rows[10].sequence=112 }, { $bad.Rows[10].ready_value=11 }, { $bad.Rows[10].source_qpc=170 },
    { $bad.Rows[11].session_qpc=99 }, { $bad.Rows[11].visible=$false }, { $bad.Rows[12].redraw=$true },
    { $bad.Rows[-1].status=5 }, { $bad.Rows[-1].records_dropped=1 }, { $bad.SourceLog += $bad.SourceLog }
)
foreach ($change in $cases) {
    $bad = New-RecoveryExample Abort
    & $change
    $caught = $false
    try { Assert-CarrierRecovery @bad | Out-Null } catch { $caught = $true }
    if (!$caught) { throw "Accepted invalid recovery: $change" }
}
Write-Host "MOCK: both recovery modes, event identity and $($cases.Count) rejection cases passed."
