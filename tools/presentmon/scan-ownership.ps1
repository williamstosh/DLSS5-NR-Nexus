#requires -Version 7
<#
.SYNOPSIS
Compare direct source and Carrier scan ownership in a retained diagnostic ETL.
.DESCRIPTION
Uses only the stored capture receipt and kernel events. Counts with a time
window are first whole-refresh QPCs, not Present calls, generated frames or PCL.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$CaptureDirectory,
    [string]$Executable = (Join-Path $PSScriptRoot '../../build/dev-control/Release/NR-Nexus/monitor/nexus-presentmon.exe')
)

$ErrorActionPreference = 'Stop'
$directory = (Resolve-Path -LiteralPath $CaptureDirectory).Path
$work = Join-Path $directory work
$etl = Join-Path $work 'vfg-display.etl'
$capture = Get-Content -Raw -LiteralPath (Join-Path $directory 'capture.json') | ConvertFrom-Json
$trace = Get-Content -Raw -LiteralPath (Join-Path $work 'vfg-capture-receipt.json') | ConvertFrom-Json
$session = $capture.session
if (!$trace.stopped -or !$trace.scan_filters_enabled -or $trace.etl -ine $etl -or
    $trace.etl_sha256 -ine (Get-FileHash -LiteralPath $etl -Algorithm SHA256).Hash -or
    $trace.qpc_frequency -ne $session.frequency -or $session.frequency -le 0 -or
    $trace.start_qpc -gt $capture.start_qpc -or $trace.end_qpc -lt $capture.end_qpc -or
    $capture.start_qpc -le 0 -or $capture.end_qpc -le $capture.start_qpc -or
    $session.source_pid -le 0 -or $session.processor_pid -le 0 -or $session.source_pid -eq $session.processor_pid -or
    $session.source_window -le 0 -or $session.output_window -le 0 -or $session.source_window -eq $session.output_window -or
    $session.source_pid -ne $capture.source.pid -or $session.source_window -ne $capture.source.hwnd -or
    $session.processor_pid -ne $capture.output.pid -or $session.output_window -ne $capture.output.hwnd -or
    $trace.pid -ne $capture.output.pid -or $trace.created -ne $capture.output.created -or
    $trace.path -ine $capture.output.path -or $trace.hwnd -ne $capture.output.hwnd) {
    throw 'The retained scan trace does not match this capture, time range or output identity.'
}

# Let PresentData check the ETL frequency, session loss and decoding status.
# The normal sidecar can produce no displays when the source owns scanout.
$wire = @(& $Executable --etl $etl --pid $session.processor_pid)
if ($LASTEXITCODE -ne 0 -or $wire[0] -cne "NPM1 HELLO $($session.frequency) $($session.processor_pid)" -or
    $wire[-1] -cne 'NPM1 STATUS ended 0' -or ($wire -match '^NPM1 STATUS (lost|failed|denied) ')) {
    throw 'Incomplete or lossy PresentMon replay.'
}

$open = @{}
$byContext = @{}
$bySequence = @{}
$byPlane = @{}
$pulses = @{}
$packets = [Collections.Generic.List[object]]::new()
$owners = @{ [long]$session.source_pid = [long]$session.source_window
             [long]$session.processor_pid = [long]$session.output_window }

# A queue number can belong to multiple contexts. Only a direct hardware
# packet or a matching IndependentFlip promotes one context to a scan owner.
function Register-ScanOwner($packet) {
    $sequence = $packet.sequence
    if ($bySequence.ContainsKey($sequence)) {
        $bySequence[$sequence].ambiguous = $true
        $packet.ambiguous = $true
    } else {
        $bySequence[$sequence] = $packet
    }
}

function Read-ScanEvent($eventRecord) {
    $id = $eventRecord.Id
    $thread = "$($eventRecord.ProcessId)/$($eventRecord.ThreadId)"
    if ($id -in 168,252) {
        $open[$thread] = @{ flip = $true }
        return
    }
    if ($id -eq 178) {
        $q = $eventRecord.Properties
        if (!$q[6].Value) { return }
        $sequence = [long]$q[2].Value
        $context = "$($q[0].Value)/$sequence"
        $type = [int]$q[1].Value
        $previous = $open[$thread]
        $packet = @{ pid = [long]$eventRecord.ProcessId; sequence = $sequence; type = $type
                     mmio = $type -eq 3 -and $previous.flip; ambiguous = $false }
        if ($previous.packet) { $previous.packet.ambiguous = $true; $packet.ambiguous = $true }
        if ($byContext.ContainsKey($context)) { $byContext[$context].ambiguous = $true; $packet.ambiguous = $true }
        $byContext[$context] = $packet
        $open[$thread] = @{ packet = $packet }
        if ($packet.mmio) { Register-ScanOwner $packet }
        return
    }
    if ($id -eq 184) {
        $packet = $open[$thread].packet
        $open.Remove($thread)
        if (!$packet -or !$owners.ContainsKey($packet.pid)) { return }
        $window = $eventRecord.Properties
        if ([long]$window[1].Value -ne $owners[$packet.pid] -or $window[5].Value -ne 0) { return }
        $packet.vidpn = [long]$window[2].Value
        $packets.Add($packet)
        return
    }
    if ($id -eq 266) {
        $independent = $eventRecord.Properties
        $packet = $byContext["$($independent[0].Value)/$($independent[1].Value)"]
        if ($packet) {
            $packet.independent = $true
            $packet.independent_source = [long]$independent[2].Value
            Register-ScanOwner $packet
        }
        return
    }
    if ($id -notin 17,259,273,382,386) { return }
    $fields = @{}
    foreach ($property in ([xml]$eventRecord.ToXml()).Event.EventData.Data) {
        $fields[$property.Name] += @($property.'#text')
    }
    $display = "$($fields.pDxgAdapter)/$($fields.VidPnSourceId)"
    $refresh = "$display/$($fields.FrameNumber)"
    if ($id -eq 17) {
        $stamp = [long]$fields.FrameQPCTime[0]
        if ($pulses.ContainsKey($refresh) -and $pulses[$refresh] -ne $stamp) { $stamp = 0 }
        $pulses[$refresh] = $stamp
    } elseif ($id -eq 386 -and $eventRecord.Version -ge 8) {
        $packet = $bySequence[[long]$fields.FlipSubmitSequence[0]]
        if (!$packet) { return }
        if ($packet.mpo -or $fields.LayerIndex.Count -ne 1 -or $fields.PresentId.Count -ne 1) {
            $packet.ambiguous = $true
            return
        }
        $packet.mpo = "$thread/$display/$($fields.LayerIndex)/$($fields.FlipPresentId)"
        $packet.present = [long]$fields.PresentId[0]
    } elseif ($id -eq 259 -and $eventRecord.Version -ge 3) {
        $packet = $bySequence[[long]$fields.FlipSubmitSequence[0] -shr 32]
        if (!$packet) { return }
        if ($packet.plane -or $packet.mpo -ne "$thread/$display/$($fields.LayerIndex)/$($fields.FlipPresentId)" -or
            !$packet.present -or $fields.Enabled[0] -ne 'true') {
            $packet.ambiguous = $true
            return
        }
        $packet.display = $display
        $packet.flip_source = [long]$fields.VidPnSourceId[0]
        $packet.plane = "$display/$($fields.LayerIndex)/$($packet.present)"
        if ($byPlane.ContainsKey($packet.plane)) {
            $byPlane[$packet.plane].ambiguous = $true
            $packet.ambiguous = $true
        }
        $byPlane[$packet.plane] = $packet
    } elseif ($id -in 273,382) {
        foreach ($entry in $fields.FlipSubmitSequence) {
            if (!$entry) { continue }
            $packet = $bySequence[[long]$entry -shr 32]
            if ($packet -and $packet.display -eq $display) { $packet.sync = $true }
        }
        if ($id -ne 273 -or $eventRecord.Version -lt 1 -or !$pulses[$refresh]) { return }
        $layer = 0
        foreach ($present in $fields.PresentIdOrPhysicalAddress) {
            $packet = $byPlane["$display/$layer/$present"]
            if ($packet -and !$packet.whole) { $packet.whole = $pulses[$refresh] }
            $layer++
        }
    }
}

$eventIds = (17,168,178,184,252,259,266,273,382,386 | ForEach-Object { "EventID=$_" }) -join ' or '
$filter = "*[System[Provider[@Guid='{802ec45a-1e99-4b83-9920-87c98277ba9d}'] and ($eventIds)]]"
$query = [System.Diagnostics.Eventing.Reader.EventLogQuery]::new(
    $etl, [System.Diagnostics.Eventing.Reader.PathType]::FilePath, $filter)
$reader = [System.Diagnostics.Eventing.Reader.EventLogReader]::new($query)
try {
    while ($null -ne ($record = $reader.ReadEvent())) {
        try { Read-ScanEvent $record }
        finally { $record.Dispose() }
    }
} finally { $reader.Dispose() }

function Get-ScanCounts([long]$process) {
    $rows = @($packets | Where-Object { $_.pid -eq $process })
    $qualified = @($rows | Where-Object {
        !$_.ambiguous -and $_.plane -and $_.vidpn -eq $_.flip_source -and
        ($_.mmio -or ($_.independent -and $_.independent_source -eq $_.vidpn))
    })
    $scans = @($qualified | Where-Object { $_.whole -gt 0 })
    [ordered]@{
        submissions = $rows.Count
        mmio = @($rows | Where-Object mmio).Count
        independent = @($rows | Where-Object independent).Count
        ambiguous = @($rows | Where-Object ambiguous).Count
        plane_matches = $qualified.Count
        sync_matches = @($qualified | Where-Object sync).Count
        whole_refreshes = $scans.Count
        whole_refreshes_in_capture = @($scans | Where-Object { $_.whole -ge $capture.start_qpc -and $_.whole -lt $capture.end_qpc }).Count
    }
}
$sourceSequences = [Collections.Generic.HashSet[long]]::new()
$carrierSequences = [Collections.Generic.HashSet[long]]::new()
foreach ($p in $packets) {
    if ($p.pid -eq $session.source_pid) { [void]$sourceSequences.Add($p.sequence) }
    else { [void]$carrierSequences.Add($p.sequence) }
}
$sourceSequences.IntersectWith($carrierSequences)
[ordered]@{
    schema = 'nr-nexus-scan-ownership/1'
    etl_sha256 = $trace.etl_sha256
    source = Get-ScanCounts $session.source_pid
    carrier = Get-ScanCounts $session.processor_pid
    reused_sequences = $sourceSequences.Count
    replay_outcomes = [ordered]@{
        shown = @($wire -cmatch '^NPM1 P \d+ \d+ S ').Count
        discarded = @($wire -cmatch '^NPM1 P \d+ \d+ D ').Count
        unknown = @($wire -cmatch '^NPM1 P \d+ \d+ U ').Count
    }
} | ConvertTo-Json -Depth 3
