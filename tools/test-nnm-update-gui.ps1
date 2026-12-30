#Requires -Version 7.1
[CmdletBinding()]
param([Parameter(Mandatory)][string]$OldBuildReceipt,[Parameter(Mandatory)][string]$NewBuildReceipt,[Parameter(Mandatory)][string]$OutputDirectory,[ValidateSet("All","Success","BadDigest","Cancel")][string]$Mode="All")
$ErrorActionPreference='Stop'
$repo=Split-Path $PSScriptRoot -Parent; Set-Location $repo
$base=[IO.Path]::GetFullPath($OutputDirectory)
if(!$base.StartsWith((Join-Path $repo 'tmp/nnm')+'\',[StringComparison]::OrdinalIgnoreCase)-or (Test-Path -LiteralPath $base)){throw 'Use a fresh, contained D: Manager update test directory.'}
[void][IO.Directory]::CreateDirectory($base);$env:TEMP=$env:TMP=$env:TMPDIR=$base
$old=Get-Content -LiteralPath $OldBuildReceipt -Raw|ConvertFrom-Json;$new=Get-Content -LiteralPath $NewBuildReceipt -Raw|ConvertFrom-Json
foreach($asset in @($old,$new)){
 if(!$asset.Path.StartsWith((Join-Path $repo 'tmp/nnm')+'\',[StringComparison]::OrdinalIgnoreCase)-or (Get-FileHash -LiteralPath $asset.Path).Hash-ne$asset.Sha256){throw 'Expected exact contained test Manager binary.'}
}
if($new.Version-notmatch'^\d+\.\d+\.\d+$'){throw 'New fixture must simulate a stable published release.'}
Add-Type -AssemblyName UIAutomationClient,UIAutomationTypes,System.Drawing
Add-Type @"
using System;using System.Runtime.InteropServices;
public static class NnmUpdateGui { [DllImport("user32.dll",CharSet=CharSet.Unicode)] public static extern int GetClassName(IntPtr hwnd,System.Text.StringBuilder text,int max); [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr hwnd,uint msg,IntPtr wParam,IntPtr lParam); [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow(); [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr hwnd,out uint processId);}
"@
function OtherGame {
 return @(Get-Process|Where-Object {$_.ProcessName-match'^(Stray|Stray-Win64-Shipping|TOMB2|LFS|NR-Nexus-Carrier|nexus-carrier|TBC-Win64-Shipping|trine4_game|vkQuake|bg3|bg3_dx11|MafiaDefinitiveEdition|JustCause2|Doom3|Xonotic|source_app)$'})
}
function Find($win,[string]$id){if($win){$win.FindFirst([Windows.Automation.TreeScope]::Descendants,[Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::AutomationIdProperty,$id))}}
function WindowOf($p,[string]$path){
 $p.Refresh();if(!$p.HasExited-and$p.Path-eq$path-and$p.MainWindowHandle-ne[IntPtr]::Zero){[Windows.Automation.AutomationElement]::FromHandle($p.MainWindowHandle)}
}
function Invoke($el,$p){if(!$el-or$el.Current.ProcessId-ne$p.Id-or!$el.Current.IsEnabled){throw 'Missing or unrelated UI control'};try{$el.GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke()}catch{$h=[IntPtr]$el.Current.NativeWindowHandle;$class=[Text.StringBuilder]::new(64);[void][NnmUpdateGui]::GetClassName($h,$class,64);if($class.ToString()-ne"Button"-or![NnmUpdateGui]::PostMessage($h,0xf5,[IntPtr]::Zero,[IntPtr]::Zero)){throw}}}
function DialogOf($p,$path){
 $w=WindowOf $p $path
 if($w){$d=$w.FindFirst([Windows.Automation.TreeScope]::Descendants,[Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::ControlTypeProperty,[Windows.Automation.ControlType]::Window));if($d){return $d}}
 $children=[Windows.Automation.AutomationElement]::RootElement.FindAll([Windows.Automation.TreeScope]::Children,[Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::ProcessIdProperty,[int]$p.Id))
 @($children|Where-Object {!$w-or$_.Current.NativeWindowHandle-ne$w.Current.NativeWindowHandle})|Select-Object -First 1
}
function WaitFor([scriptblock]$predicate,[int]$seconds=30){
 $until=[DateTime]::UtcNow.AddSeconds($seconds)
 do{if(OtherGame){throw 'Other real-machine task active; no more foreground input'};$value=&$predicate;if($value){return $value};Start-Sleep -Milliseconds 200}while([DateTime]::UtcNow-lt$until)
 throw 'Expected GUI state did not appear within timeout'
}
function Snapshot($w,$p,$path){
 if(!$w-or(OtherGame)){return};[uint32]$foreground=0;[void][NnmUpdateGui]::GetWindowThreadProcessId([NnmUpdateGui]::GetForegroundWindow(),[ref]$foreground);if($foreground-ne$p.Id){return}
 $r=$w.Current.BoundingRectangle;if($r.Width-le0-or$r.Height-le0){return}
 $b=[Drawing.Bitmap]::new([int]$r.Width,[int]$r.Height);$g=[Drawing.Graphics]::FromImage($b);try{$g.CopyFromScreen([int]$r.X,[int]$r.Y,0,0,$b.Size);$b.Save($path)}finally{$g.Dispose();$b.Dispose()}
}
function CloseOwned($p,$path){
 if(!$p){return};$p.Refresh();if($p.HasExited){return}
 if($p.Path-ne$path){throw 'Owned process identity changed'}
 $w=WindowOf $p $path;$b=Find $w 'CloseWindow';if($b-and$b.Current.IsEnabled){Invoke $b $p}else{[void]$p.CloseMainWindow()}
 if(!$p.WaitForExit(5000)){throw 'Owned Manager test process did not close normally'}
}
function Approve($p,$path,$case,[bool]$decline=$false){
 $w=WindowOf $p $path;$button=Find $w 'UpdateManager'
 if(!$button-or!$button.Current.IsEnabled){throw 'No update offered'}
 Snapshot $w $p (Join-Path $case 'offered.png')
 Invoke $button $p
 $d=WaitFor { $d=DialogOf $p $path;if($d){$ok=Find $d '1';if(!$ok){$ok=$d.FindFirst([Windows.Automation.TreeScope]::Descendants,[Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::NameProperty,'OK'))};if($ok){return $d}} } 10
 Snapshot $d $p (Join-Path $case 'confirm.png')
 if($decline){
    [uint32]$owner=0;$h=[IntPtr]$d.Current.NativeWindowHandle;[void][NnmUpdateGui]::GetWindowThreadProcessId($h,[ref]$owner)
    if($owner-ne$p.Id-or![NnmUpdateGui]::PostMessage($h,0x10,[IntPtr]::Zero,[IntPtr]::Zero)){throw 'Unable to decline own confirmation'}
    return
 }
 $ok=Find $d '1';if(!$ok){$ok=$d.FindFirst([Windows.Automation.TreeScope]::Descendants,[Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::NameProperty,'OK'))}
 Invoke $ok $p
}
$releaseFile="NR-Nexus-Manager-v$($new.Version)-$($new.Source.Substring(0,8)).exe"
$results=@()
foreach($caseMode in @(if($Mode-in @('All','Success')){'success'};if($Mode-in @('All','BadDigest')){'bad-digest'};if($Mode-in @('All','Cancel')){'cancel'})){
 $case=Join-Path $base $caseMode;$state=Join-Path $case 'state';$offline=Join-Path $case 'offline';$portable=Join-Path $case 'portable';$store=Join-Path $case 'store'
 foreach($dir in $state,$offline,$portable,$store){[void][IO.Directory]::CreateDirectory($dir)}
 $target=Join-Path $portable 'NR-Nexus-Manager.exe';Copy-Item -LiteralPath $old.Path -Destination $target
 $incoming=Join-Path $offline $releaseFile
 Copy-Item -LiteralPath $(if($caseMode-eq'bad-digest'){$old.Path}else{$new.Path}) -Destination $incoming
 @{tag_name="v$($new.Version)";draft=$false;prerelease=$false;assets=@(@{name=$releaseFile;state='uploaded';size=(Get-Item -LiteralPath $new.Path).Length;digest='sha256:'+$new.Sha256.ToLowerInvariant();browser_download_url="https://github.com/williamstosh/DLSS5-NR-Nexus/releases/download/v$($new.Version)/$releaseFile"})}|ConvertTo-Json -Depth 5|Set-Content -LiteralPath (Join-Path $offline 'nnm-manager-release.json') -Encoding UTF8
 'en'|Set-Content -LiteralPath (Join-Path $state 'language.txt')
 'existing local settings never overwritten by self-update'|Set-Content -LiteralPath (Join-Path $state 'settings-marker.txt')
 $sentinel=(Get-FileHash -LiteralPath (Join-Path $state 'settings-marker.txt')).Hash
 if(OtherGame){throw 'Other task active before Manager startup'}
 $p=$null;$restarted=$null
 try{
   $p=Start-Process -FilePath $target -ArgumentList @('--state-root',('"{0}"'-f$state),'--test-store',('"{0}"'-f$store),'--offline-assets',('"{0}"'-f$offline),'--private-runtime') -PassThru
   $button=WaitFor {$w=WindowOf $p $target;$b=Find $w 'UpdateManager';if($b-and$b.Current.IsEnabled){$b}} 35
   Approve $p $target $case ($caseMode-eq'cancel')
   if($caseMode-eq'cancel'){
      [void](WaitFor {$w=WindowOf $p $target;$b=Find $w 'UpdateManager';if($b-and$b.Current.IsEnabled){$b}} 10)
      if((Get-FileHash -LiteralPath $target).Hash-ne$old.Sha256-or$p.HasExited-or@(Get-ChildItem -LiteralPath $portable -Force|Where Name -like '.nnm-update-*').Count){throw 'Cancelled Manager update changed files or started a helper'}
      $results+=@{case=$caseMode;oldPid=$p.Id;targetHash=$old.Sha256;version=$old.Version;configurationUnchanged=((Get-FileHash -LiteralPath (Join-Path $state 'settings-marker.txt')).Hash-eq$sentinel)}
   }elseif($caseMode-eq'bad-digest'){
      $d=WaitFor {$d=DialogOf $p $target;if($d-and$d.Current.Name-eq'Manager update failed'){$d}} 15
      $texts=@($d.FindAll([Windows.Automation.TreeScope]::Descendants,[Windows.Automation.Condition]::TrueCondition)|ForEach-Object {$_.Current.Name}) -join ' '
      if($texts-notmatch'digest or size mismatch'){throw "Wrong failure: $texts"}
      Snapshot $d $p (Join-Path $case 'digest-failed.png')
      [uint32]$owner=0;$h=[IntPtr]$d.Current.NativeWindowHandle;[void][NnmUpdateGui]::GetWindowThreadProcessId($h,[ref]$owner);if($owner-ne$p.Id-or![NnmUpdateGui]::PostMessage($h,0x10,[IntPtr]::Zero,[IntPtr]::Zero)){throw 'Unable to close own failure notice'};[void](WaitFor {$w=WindowOf $p $target;$b=Find $w 'UpdateManager';if($b-and$b.Current.IsEnabled){$b}} 10)
      if((Get-FileHash -LiteralPath $target).Hash-ne$old.Sha256-or$p.HasExited){throw 'Failed download changed or stopped the old Manager'}
      $results+=@{case=$caseMode;oldPid=$p.Id;targetHash=$old.Sha256;version=$old.Version;configurationUnchanged=((Get-FileHash -LiteralPath (Join-Path $state 'settings-marker.txt')).Hash-eq$sentinel);error=$texts}
   }else{
      if(!$p.WaitForExit(15000)){throw 'Old Manager did not close after approval'}
      $restarted=WaitFor {@(Get-Process -Name NR-Nexus-Manager -ErrorAction SilentlyContinue|Where-Object {try{$_.Path-eq$target-and$_.Id-ne$p.Id-and$_.MainWindowHandle-ne[IntPtr]::Zero}catch{$false}})|Select-Object -First 1} 25
      $w=WindowOf $restarted $target
      if((Get-FileHash -LiteralPath $target).Hash-ne$new.Sha256-or[Diagnostics.FileVersionInfo]::GetVersionInfo($target).ProductVersion-ne$new.Version){throw 'New Manager does not match verified release'}
      Start-Sleep -Seconds 2
      $w=WindowOf $restarted $target;$again=Find $w 'UpdateManager';if($again-and!$again.Current.IsOffscreen){throw 'Same Manager release is offered again'}
      Snapshot $w $restarted (Join-Path $case 'restarted.png')
      $results+=@{case=$caseMode;oldPid=$p.Id;newPid=$restarted.Id;targetHash=$new.Sha256;version=$new.Version;configurationUnchanged=((Get-FileHash -LiteralPath (Join-Path $state 'settings-marker.txt')).Hash-eq$sentinel);sameVersionNoOffer=$true}
   }
 } finally {
   if($restarted){CloseOwned $restarted $target}
   if($p){CloseOwned $p $target}
 }
}
if(@($results|Where-Object {!$_.configurationUnchanged}).Count){throw 'Manager configuration changed during self-update'}
$results|ConvertTo-Json -Depth 5|Tee-Object -FilePath (Join-Path $base 'result.json')
