#requires -Version 7.0
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateSet('Prepare','Restore')][string]$Action,
    [Parameter(Mandatory)][string]$SessionDirectory,
    [string]$OutputDirectory,
    [int]$ClientPid,
    [long]$ClientCreated,
    [switch]$IdleConfirmed
)
$ErrorActionPreference='Stop'
$repo=[IO.Path]::GetFullPath("$PSScriptRoot\..\..")
$tmp=Join-Path $repo 'tmp'
function Assert-Plain([string]$Path) {
    $part=$Path
    while ($part) {
        if (([IO.File]::GetAttributes($part) -band [IO.FileAttributes]::ReparsePoint) -ne 0) {throw "Redirected path: $part"}
        $part=[IO.Path]::GetDirectoryName($part)
    }
}
function Get-TaskFolder([string]$Path) {
    if (![IO.Path]::IsPathFullyQualified($Path)) {throw 'Supply an absolute project tmp directory.'}
    $full=[IO.Path]::TrimEndingDirectorySeparator([IO.Path]::GetFullPath($Path))
    if (!$full.StartsWith("$tmp\",[StringComparison]::OrdinalIgnoreCase) -or [IO.Path]::GetPathRoot($full) -ine 'D:\' -or
        ![IO.Directory]::Exists($full)) {throw 'Create a dedicated D: project tmp directory first.'}
    Assert-Plain $full
    return $full
}
$session=Get-TaskFolder $SessionDirectory
$env:TEMP=$env:TMP=$env:TMPDIR=$session
if (!$IdleConfirmed) {throw 'First verify that no benchmark/game capture owns FrameView.'}
if ($Action -eq 'Prepare') {
    $dest=Get-TaskFolder $OutputDirectory
    if ($ClientPid -le 0 -or $ClientCreated -le 0 -or $dest -ieq $session) {throw 'Need original GUI PID, creation FILETIME, and separate output folder.'}
}
$exe=Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'NVIDIA Corporation\FrameView\FrameView_x64.exe'
$ini=Join-Path ([IO.Path]::GetDirectoryName($exe)) 'Settings.ini'
$pwsh=Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'PowerShell\7\pwsh.exe'
if ([Environment]::ProcessPath -ine $pwsh) {throw 'Invoke the installed 64-bit PowerShell 7 pwsh.exe.'}
function Assert-Publisher([string]$Path,[string]$Publisher) {
    Assert-Plain $Path
    $sig=Get-AuthenticodeSignature -LiteralPath $Path
    if ($sig.Status -ne 'Valid' -or $sig.SignerCertificate.GetNameInfo('SimpleName',$false) -ine $Publisher) {
        throw "Unexpected signature: $Path"
    }
}
Assert-Publisher $pwsh 'Microsoft Corporation'
$module=Join-Path $PSScriptRoot 'frameview-settings.ps1'
Assert-Plain $PSCommandPath; Assert-Plain $module
$isAdmin=[Security.Principal.WindowsPrincipal]::new([Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)
if (!$isAdmin) {
    # Keep reviewed scripts read-only across the standard UAC prompt; game runner stays unelevated.
    $locks=@()
    try {
        foreach ($f in $PSCommandPath,$module) { $locks += [IO.File]::Open($f,'Open','Read','Read') }
        $arguments=@('-NoLogo','-NoProfile','-NonInteractive','-File',('"'+$PSCommandPath+'"'),'-Action',$Action,
                     '-SessionDirectory',('"'+$session+'"'),'-IdleConfirmed')
        if ($Action -eq 'Prepare') {$arguments+=@('-OutputDirectory',('"'+$dest+'"'),'-ClientPid',$ClientPid,'-ClientCreated',$ClientCreated)}
        $p=Start-Process -FilePath $pwsh -ArgumentList $arguments -Verb RunAs -WorkingDirectory $session -WindowStyle Hidden -Wait -PassThru
        try { if ($p.ExitCode -ne 0) {throw "FrameView directory operation failed ($($p.ExitCode)); see session receipts."} } finally {$p.Dispose()}
    } finally {foreach ($handle in $locks) {$handle.Dispose()}}
    return
}
. $module
Assert-Publisher $exe 'NVIDIA Corporation'; Assert-Plain $ini
Add-Type -AssemblyName UIAutomationClient,UIAutomationTypes
# Query only: never give focus to unrelated apps or send synthetic input.
Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class FvDesktop {
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] public static extern bool IsIconic(IntPtr h);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h,out uint p);
    [DllImport("advapi32.dll")] public static extern bool OpenProcessToken(IntPtr h,uint access,out IntPtr tok);
    [DllImport("advapi32.dll")] public static extern bool GetTokenInformation(IntPtr tok,int kind,out uint value,int size,out int written);
    [DllImport("kernel32.dll")] public static extern bool CloseHandle(IntPtr h);
}
"@
function Get-Elevation($Process) {
    $token=[IntPtr]::Zero
    if (![FvDesktop]::OpenProcessToken($Process.Handle,8,[ref]$token)) {throw 'Cannot verify process token.'}
    try {
        [uint32]$value=0;[int]$written=0
        if (![FvDesktop]::GetTokenInformation($token,20,[ref]$value,4,[ref]$written)) {throw 'Cannot verify process elevation.'}
        return [bool]$value
    } finally {[void][FvDesktop]::CloseHandle($token)}
}
$enc=[Text.UTF8Encoding]::new($false,$true)
function Snapshot([string]$Name,[string]$Text) {
    $file=[IO.File]::Open((Join-Path $session $Name),'CreateNew','Write','Read')
    try { $bytes=$enc.GetBytes($Text);$file.Write($bytes,0,$bytes.Length);$file.Flush($true) } finally {$file.Dispose()}
}
function Read-Snapshot([string]$Name) {
    $path=Join-Path $session $Name
    Assert-Plain $path
    return $enc.GetString([IO.File]::ReadAllBytes($path))
}
function Read-Ini {return $enc.GetString([IO.File]::ReadAllBytes($ini))}
function Write-CheckedIni([string]$Expected,[string]$Changed) {
    $file=[IO.File]::Open($ini,'Open','ReadWrite','None')
    try {
        $bytes=[byte[]]::new($file.Length); $file.ReadExactly($bytes)
        if ($enc.GetString($bytes) -cne $Expected) {throw 'Configuration changed before write; not overwriting.'}
        $bytes=$enc.GetBytes($Changed); $file.Position=0; $file.Write($bytes); $file.SetLength($bytes.Length); $file.Flush($true)
    } finally {$file.Dispose()}
    if ((Read-Ini) -cne $Changed) {throw 'Settings.ini did not read back.'}
}
function Get-OfficialGui {
    $all=@(Get-Process -Name 'FrameView_x64' -ErrorAction SilentlyContinue)
    if ($all.Count -ne 1 -or $all[0].Path -ine $exe) {throw 'Expected exactly one signed FrameView desktop client.'}
    return $all[0]
}
function Read-Gui($Process) {
    $Process.Refresh()
    $main=[Windows.Automation.AutomationElement]::FromHandle($Process.MainWindowHandle)
    if ($main.Current.Name -cne 'FrameView' -or $main.Current.ProcessId -ne $Process.Id -or !$main.Current.IsEnabled) {
        throw 'Expected idle FrameView main window, with no open dialog.'
    }
    $condition=[Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::AutomationIdProperty,'130')
    $edit=$main.FindFirst([Windows.Automation.TreeScope]::Descendants,$condition)
    if (!$edit -or $edit.Current.ClassName -ne 'Edit') {throw 'Cannot read official output directory control.'}
    $path=$edit.Current.Name
    if (!$path) {$path=$edit.GetCurrentPattern([Windows.Automation.ValuePattern]::Pattern).Current.Value}
    return @{window=$main;path=$path}
}
function Close-OfficialGui($Process,[string]$Expected) {
    try { $gui=Read-Gui $Process } catch {
        # Traditional desktop clients can omit child controls while minimized. Unminimize only the already verified window.
        $Process.Refresh()
        if (![FvDesktop]::IsIconic($Process.MainWindowHandle)) {throw}
        $main=[Windows.Automation.AutomationElement]::FromHandle($Process.MainWindowHandle)
        if ($main.Current.ProcessId -ne $Process.Id -or $main.Current.Name -cne 'FrameView' -or !$main.Current.IsEnabled) {throw}
        $main.GetCurrentPattern([Windows.Automation.WindowPattern]::Pattern).SetWindowVisualState([Windows.Automation.WindowVisualState]::Normal)
        $gui=Read-Gui $Process
    }
    if ($gui.path -ine $Expected) {throw 'GUI and on-disk output directory disagree; leaving client open.'}
    $gui.window.GetCurrentPattern([Windows.Automation.WindowPattern]::Pattern).Close()
    if (!$Process.WaitForExit(6000)) {throw 'GUI did not exit normally; no processes terminated.'}
    if (@(Get-Process -Name FrameView_x64 -ErrorAction SilentlyContinue).Count) {throw 'Another desktop client appeared.'}
}
function Get-Actor($Process) {
    return [ordered]@{path=$exe;pid=$Process.Id;created=$Process.StartTime.ToFileTimeUtc();hwnd=$Process.MainWindowHandle.ToInt64()}
}
function Get-Hash([string]$Text) {return [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($enc.GetBytes($Text)))}
function Assert-Idle([string]$Text) {
    $f=Get-FvFields $Text
    if ($f.StopBenchmarkingChecked -ine 'False' -or $f.CaptureOnLaunchDurationInSeconds -ne '0') {throw 'Stop active recording / disable auto-capture first.'}
    $folder=$f.BenchmarkDirectory
    if ($folder -notmatch '^[A-Za-z]:\\' -or ![IO.Directory]::Exists($folder)) {throw 'Expected an existing local benchmark directory.'}
    $view={@(Get-ChildItem -LiteralPath $folder -File -Filter '*.csv'|Sort-Object Name|ForEach-Object {"$($_.Name)|$($_.Length)|$($_.LastWriteTimeUtc.Ticks)"}) -join ';'}
    $before=&$view;Start-Sleep -Milliseconds 400
    if ($before -cne (&$view)) {throw 'CSV files still changing; no GUI operations performed.'}
}
$closedByUs=$false; $new=$null; $closed=$null; $changed=$null
try {
    $prev=Read-Ini; Assert-Idle $prev; $fields=Get-FvFields $prev
    if ($Action -eq 'Prepare') {
        if (@(Get-ChildItem -LiteralPath $session -Force).Count) {throw 'Prepare requires an empty, dedicated session directory.'}
        if (@(Get-ChildItem -LiteralPath $dest -File -Filter '*.csv').Count) {throw 'Prepare requires a clean CSV output directory.'}
        $p=Get-OfficialGui
        if (!(Get-Elevation $p)) {throw 'This utility preserves elevated FrameView GUI sessions only.'}
        if ($p.Id -ne $ClientPid -or $p.StartTime.ToFileTimeUtc() -ne $ClientCreated) {throw 'Original FrameView process changed.'}
        if ($fields.BenchmarkDirectory -ieq $dest) {throw 'Directory already configured; no change needed.'}
        Snapshot 'original.ini' $prev
        Close-OfficialGui $p $fields.BenchmarkDirectory; $closedByUs=$true
        $closed=Read-Ini; Snapshot 'prepare-closed.ini' $closed
        if ((Get-FvFields $closed).BenchmarkDirectory -ine $fields.BenchmarkDirectory) {throw 'Directory changed at close.'}
        $changed=Edit-FvField $closed 'BenchmarkDirectory' $dest
        Snapshot 'applied.ini' $changed
        Snapshot 'plan.json' (@{original=Get-Hash $prev;applied=Get-Hash $changed;destination=$dest}|ConvertTo-Json)
    } else {
        $plan=(Read-Snapshot 'plan.json')|ConvertFrom-Json
        $orig=Read-Snapshot 'original.ini'; $applied=Read-Snapshot 'applied.ini'
        if ((Get-Hash $orig) -ne $plan.original -or (Get-Hash $applied) -ne $plan.applied -or
            $fields.BenchmarkDirectory -ine $plan.destination) {throw 'Backup/ownership differs; no restore.'}
        $actor=(Read-Snapshot 'prepare-started.json')|ConvertFrom-Json
        $p=Get-OfficialGui
        if ($p.Id -ne $actor.pid -or $p.StartTime.ToFileTimeUtc() -ne $actor.created -or $actor.path -ine $exe) {
            throw 'A different FrameView client is now active; do not close it.'
        }
        Snapshot 'restore-before.ini' $prev
        Close-OfficialGui $p $plan.destination; $closedByUs=$true
        $closed=Read-Ini; Snapshot 'restore-closed.ini' $closed
        $changed=Restore-FvText $orig $applied $prev $closed
        $dest=(Get-FvFields $orig).BenchmarkDirectory
    }
    Write-CheckedIni $closed $changed
    if (@(Get-Process -Name FrameView_x64 -ErrorAction SilentlyContinue).Count) {throw 'Another desktop client appeared; not launching a duplicate.'}
    $new=Start-Process -FilePath $exe -WorkingDirectory ([IO.Path]::GetDirectoryName($exe)) -WindowStyle Normal -PassThru
    Snapshot ($Action.ToLowerInvariant()+'-started.json') ((Get-Actor $new)|ConvertTo-Json)
    $ui=$null
    for ($i=0;$i -lt 90;$i++) {
        if ($new.HasExited) {throw 'New FrameView client exited.'}
        try {$ui=Read-Gui $new;if ($ui.path -ieq $dest) {break}} catch {}
        Start-Sleep -Milliseconds 150
    }
    $disk=Read-Ini
    if (!$ui -or $ui.path -ine $dest -or (Get-FvFields $disk).BenchmarkDirectory -ine $dest) {throw 'Reopened GUI and INI did not confirm destination.'}
    if ($Action -eq 'Restore' -and $disk -cne $changed) {throw 'Reopened GUI changed restored settings; compare preserved snapshots.'}
    $focus=$null
    if ($Action -eq 'Prepare') {
        $actor=Get-Actor $new
        $ui.window.GetCurrentPattern([Windows.Automation.WindowPattern]::Pattern).SetWindowVisualState([Windows.Automation.WindowVisualState]::Minimized)
        for ($i=0;$i -lt 25;$i++) {
            Start-Sleep -Milliseconds 100; $h=[FvDesktop]::GetForegroundWindow();[uint32]$ownerId=0
            [void][FvDesktop]::GetWindowThreadProcessId($h,[ref]$ownerId)
            if (!$ownerId -or $ownerId -eq $new.Id -or ![FvDesktop]::IsIconic([IntPtr]$actor.hwnd)) {continue}
            $front=Get-Process -Id $ownerId -ErrorAction SilentlyContinue
            if ($front -and !(Get-Elevation $front) -and [FvDesktop]::GetForegroundWindow() -eq $h) {
                $focus=@{hwnd=$h.ToInt64();pid=$front.Id;elevated=$false;frameview_minimized=$true};break
            }
        }
        if (!$focus) {throw 'FrameView minimized but ordinary foreground not confirmed; do not start the game.'}
    } else { $actor=Get-Actor $new }
    $name=if ($Action -eq 'Prepare') {'ready.json'} else {'restored.json'}
    Snapshot $name (@{verified_idle=$true;ui_destination=$ui.path;client=$actor;foreground=$focus;ini_sha256=Get-Hash $disk}|ConvertTo-Json -Depth 4)
} catch {
    $failure=$_
    $note=$failure.Exception.Message
    if ($closedByUs -and !$new -and $null -ne $closed -and !@(Get-Process -Name FrameView_x64 -ErrorAction SilentlyContinue).Count) {
        # We closed this GUI. If preparation failed before relaunch and the bytes are still ours,
        # roll back our keys only. Never close a replacement GUI or roll back another writer.
        try {
            $current=Read-Ini
            if ($Action -eq 'Prepare' -and ($current -ceq $closed -or ($null -ne $changed -and $current -ceq $changed))) {
                $undo=Restore-FvText $prev $current $current $current
                Write-CheckedIni $current $undo
            }
            if (!@(Get-Process -Name FrameView_x64 -ErrorAction SilentlyContinue).Count) {
                $reopened=Start-Process -FilePath $exe -WorkingDirectory ([IO.Path]::GetDirectoryName($exe)) -WindowStyle Normal -PassThru
                $note+="; GUI reopened PID=$($reopened.Id); readback still required."
            }
        } catch { $note+="; recovery: $($_.Exception.Message)" }
    }
    Snapshot ('error-'+[guid]::NewGuid().ToString('N')+'.txt') $note
    throw $failure
}
