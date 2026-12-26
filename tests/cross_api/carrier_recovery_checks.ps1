# Offline verifier shared by the fixture and its synthetic tests.
function Get-RecoveryEventKey($Id, $Mode, $Session, $SourceCreated, $CarrierCreated) {
    'Local\NRNexusFixture.' + (@($Id,$Mode,$Session.source_pid,$SourceCreated,$Session.source_window,
                                $Session.processor_pid,$CarrierCreated,$Session.output_window) -join '.')
}

function Test-RecoveryFrame($Frame) {
    $Frame.type -eq 'frame' -and $Frame.visible -and !$Frame.editing -and !$Frame.redraw -and $Frame.present_result -eq 0
}

function Assert-RecoveryForeground($Run, $Session) {
    if (!$Run.foreground.hwnd -or $Run.foreground.pid -ne $Run.sourcePid -or
        $Run.foreground.created -ne $Run.sourceCreated -or $Run.foreground.hwnd -ne $Session.source_window -or
        $Session.source_pid -ne $Run.sourcePid) { throw 'Foreground and bridge source identities disagree.' }
}

function Assert-CarrierRecovery($Run, $Rows, $SourceFrames, $SourceLog) {
    $sessions = @($Rows | Where-Object type -EQ 'session')
    $expected = if ($Run.mode -ceq 'Abort') { 91 } elseif ($Run.mode -ceq 'Close') { 0 } else { throw 'Invalid recovery mode.' }
    if (!$Run.ack -or $Run.firstExit -ne $expected -or $Run.secondExit -ne 0 -or
        $Run.sourceCreated -ge $Run.firstCreated -or $Run.firstCreated -ge $Run.secondCreated -or
        $sessions.Count -ne 2 -or $sessions[0].generation -ne 1 -or $sessions[1].generation -ne 2 -or
        $sessions[0].processor_pid -eq $sessions[1].processor_pid -or $sessions[0].processor_pid -ne $Run.firstPid -or
        $sessions[1].processor_pid -ne $Run.secondPid -or $sessions[0].session_qpc -ge $Run.armQpc -or
        $sessions[1].session_qpc -le $Run.armQpc) { throw 'Unexpected recovery or process identities.' }
    $found = [regex]::Matches($SourceLog,'NR-BRIDGE source_pid=(\d+) source_hwnd=(\d+) api=(\w+) carrier_pid=(\d+) generation=(\d+)')
    if ($found.Count -ne 2) { throw 'Expected exactly two producer bindings.' }
    $summary = @()
    $seen = 0
    $last = $previous = $ready = 0L
    foreach ($session in $sessions) {
        Assert-RecoveryForeground $Run $session
        $index = $session.generation - 1
        $binding = $found[$index].Groups
        foreach ($field in 'source_pid','source_window','source_bits','laa','api','width','height','format','color','luid_high','luid_low','frequency') {
            if ($sessions[0].$field -ne $session.$field) { throw "Source changed during recovery: $field" }
        }
        if ($session.source_pid -ne $Run.sourcePid -or $session.source_window -ne $Run.hwnd -or
            $session.source_bits -ne 32 -or $session.laa -or $session.frequency -ne $Run.frequency -or
            $session.api -ne @{dx11=0xb000;dx12=0xc000}[$Run.api] -or !$session.output_window -or
            $binding[1].Value -ne "$($Run.sourcePid)" -or $binding[2].Value -ne "$($Run.hwnd)" -or
            $binding[3].Value -ne $Run.api -or $binding[4].Value -ne "$($session.processor_pid)" -or
            $binding[5].Value -ne "$($session.generation)") { throw 'Source and carrier identities disagree.' }
        $records = @($Rows | Where-Object { $_.schema -eq 1 -and $_.source_pid -eq $session.source_pid -and
            $_.generation -eq $session.generation -and $_.session_qpc -eq $session.session_qpc -and
            $_.processor_pid -eq $session.processor_pid })
        $seen += $records.Count
        $frames = @($records | Where-Object { $_.type -eq 'frame' -and !$_.redraw } | Sort-Object acquired_qpc)
        $visible = @($frames | Where-Object { Test-RecoveryFrame $_ })
        $final = @($records | Where-Object { $_.type -eq 'memory' -and $_.final })
        $aborted = $index -eq 0 -and $expected -ne 0
        if ($visible.Count -lt 8 -or (!$index -and $visible[7].presented_qpc -gt $Run.armQpc) -or
            ($index -and $visible[0].source_qpc -le $Run.armQpc)) { throw 'Missing visible frames before or after recovery.' }
        if ($aborted) {
            if ($final.Count) { throw 'Unexpected graceful drain on simulated abrupt exit.' }
        } elseif ($final.Count -ne 1 -or $final[0].status -ne 4 -or $final[0].error -ne 0 -or
                  $final[0].records_dropped -ne 0 -or $final[0].records_written -ne @($records | Where-Object type -EQ 'frame').Count) {
            throw 'Missing or incomplete carrier drain.'
        }
        foreach ($frame in $frames) {
            if ($frame.sequence -le $last -or $frame.ready_value -le $ready -or $frame.acquired_qpc -lt $previous -or
                $frame.source_qpc -gt $frame.source_submitted_qpc -or $frame.source_submitted_qpc -gt $frame.acquired_qpc -or
                $frame.acquired_qpc -gt $frame.submitted_qpc -or $frame.submitted_qpc -gt $frame.presented_qpc) {
                throw 'Stale frame or unordered fence timeline.'
            }
            $last = $frame.sequence
            $ready = $frame.ready_value
            $previous = $frame.presented_qpc
        }
        $summary += [ordered]@{ pid=$session.processor_pid; generation=$session.generation; sessionQpc=$session.session_qpc
            frames=$frames.Count; visible=$visible.Count; firstVisibleQpc=$visible[0].presented_qpc
            lastVisibleQpc=$visible[-1].presented_qpc; lastSequence=$last; drainObserved=!!$final.Count }
    }
    if ($seen -ne $Rows.Count) { throw 'Unbound bridge diagnostics.' }
    $through = @($SourceFrames | Where-Object { [long]$_.present_qpc -gt $Run.armQpc -and
        [long]$_.return_qpc -lt $sessions[1].session_qpc -and [long]$_.status -eq 0 })
    if ($through.Count -lt 2) { throw 'No proof of continued source presentation.' }
    [ordered]@{ run=$Run; carriers=$summary; sourcePresentsDuringGap=$through.Count
        armToVisiblePresentMs=($summary[1].firstVisibleQpc-$Run.armQpc)*1000.0/$Run.frequency }
}
