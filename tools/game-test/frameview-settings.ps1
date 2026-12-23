# Pure transformations of FrameView's [Setting] document. Keep untouched lines/encoding intact.
function Get-FvFields([string]$Text) {
    if (@([regex]::Matches($Text,'(?m)^\uFEFF?\[[^\r\n]+?\]\r?$')).Count -ne 1 -or
        $Text -cnotmatch '(?m)^\uFEFF?\[Setting\]\r?$') { throw 'Unexpected FrameView INI sections.' }
    $fields = [ordered]@{}
    foreach ($m in [regex]::Matches($Text,'(?m)^([A-Za-z0-9_]+)=([^\r\n]*)')) {
        $key = $m.Groups[1].Value
        if ($fields.Contains($key)) { throw "Duplicate FrameView key: $key" }
        $fields[$key] = $m.Groups[2].Value
    }
    foreach ($key in 'BenchmarkDirectory','OverlayBlackBackground') {
        if (!$fields.Contains($key)) { throw "Missing FrameView key: $key" }
    }
    return $fields
}

function Edit-FvField([string]$Text,[string]$Key,[AllowNull()]$Value) {
    $pattern = [regex]::new('(?m)^'+[regex]::Escape($Key)+'=[^\r\n]*(?:\r\n|\n|$)')
    $m = $pattern.Match($Text)
    if ($null -eq $Value) {
        if ($m.Success) { return $Text.Remove($m.Index,$m.Length) }
        return $Text
    }
    if ($Value -match '[\r\n]') { throw 'Invalid INI value.' }
    $line = "$Key=$Value"
    if ($m.Success) {
        $end = $m.Value.Substring($m.Value.TrimEnd([char[]]"`r`n").Length)
        return $Text.Remove($m.Index,$m.Length).Insert($m.Index,$line+$end)
    }
    $nl = if ($Text.Contains("`r`n")) {"`r`n"} else {"`n"}
    if (!$Text.EndsWith("`n")) { $Text += $nl }
    return $Text + $line + $nl
}

function Restore-FvText([string]$Original,[string]$Applied,[string]$BeforeClose,[string]$AfterClose) {
    $o = Get-FvFields $Original; $a = Get-FvFields $Applied
    $pre = Get-FvFields $BeforeClose; $post = Get-FvFields $AfterClose
    if ($pre.BenchmarkDirectory -ine $a.BenchmarkDirectory -or $post.BenchmarkDirectory -ine $a.BenchmarkDirectory) {
        throw 'Benchmark directory changed externally; leave current configuration intact.'
    }
    $text = $AfterClose
    # The GUI can serialize stale in-memory settings on exit. Restore a newer on-disk user value if the GUI
    # simply reverted it to our applied snapshot. Save both versions and stop on genuinely competing edits.
    foreach ($key in @(($pre.Keys + $a.Keys) | Sort-Object -Unique)) {
        if ($key -in 'BenchmarkDirectory','OverlayBlackBackground') { continue }
        if ($pre[$key] -cne $a[$key] -and $pre[$key] -cne $post[$key]) {
            if ($post[$key] -cne $a[$key]) { throw "Competing edits to $key; compare saved snapshots." }
            $text = Edit-FvField $text $key $pre[$key]
        }
    }
    $overlay = $post.OverlayBlackBackground
    if ($pre.OverlayBlackBackground -ceq 'True' -and $overlay -ceq 'False') {
        $overlay = 'True' # Observed GUI close rewrite; keep user's last pre-close value.
    } elseif ($o.OverlayBlackBackground -ceq 'True' -and $a.OverlayBlackBackground -ceq 'False' -and
              $pre.OverlayBlackBackground -ceq 'False' -and $overlay -ceq 'False') {
        $overlay = 'True' # Reverse the same rewrite made by our first close.
    }
    $text = Edit-FvField $text 'OverlayBlackBackground' $overlay
    return Edit-FvField $text 'BenchmarkDirectory' $o.BenchmarkDirectory
}
