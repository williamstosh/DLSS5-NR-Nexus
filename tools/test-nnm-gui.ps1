#Requires -Version 7.1
<#
.SYNOPSIS
Exercises the Manager UI against an isolated game fixture.
.PARAMETER PreviewPipelineVersion
For Preview only, select the exact v5 contract embedded in this Manager.
Use a fresh offline sandbox with no pending settings or local catalog.
Register both verified PowerShell and ReShade inputs with Add-TestReadOnlyInputLink
under OfflineAssets and keep the fixture active until the Manager exits.
The probe checks six Slots, expands ten settings groups and records their
screenshots, UI Automation fields and selections in the run's result.json.
The planning catalog is removed on exit. No game installation is performed.
.PARAMETER ExpectSceneRefinements
For a pipeline containing the two optional Scene Feed refinements, also verify
both visible unchecked checkboxes and the checked discovery checkbox.
Use only with PreviewPipelineVersion; historical contracts remain supported.
.EXAMPLE
./tools/test-nnm-gui.ps1 -Manager $manager -GameExe "$root/game/NexusPreviewFixture.exe" -TestStoreRoot $root -OfflineAssets "$root/offline" -ProfileRoot "$root/slots" -Action Preview -Api D3D12 -PreviewPipelineVersion $version
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Manager,
    [Parameter(Mandatory)][string]$GameExe,
    [Parameter(Mandatory)][string]$TestStoreRoot,
    [Parameter(Mandatory)][string]$OfflineAssets,
    [string]$CacheRoot,
    [Parameter(Mandatory)][ValidateSet('Install','Uninstall','Launch','Configure','Preview','FailFeedback')][string]$Action,
    [ValidatePattern('^\d+\.\d+\.\d+(?:-[A-Za-z0-9.-]+)?$')][string]$PreviewPipelineVersion,
    [switch]$ExpectSceneRefinements,
    [switch]$TestPrivateVulkan, [switch]$ProtectedGame, [string]$SettingsPath, [string]$ExpectSettingsPath, [string]$PresetId, [string]$ProfileRoot,
    [ValidateSet('Auto','D3D9','D3D10','D3D11','D3D12','OpenGL','Vulkan')][string]$Api='Auto'
)
$ErrorActionPreference='Stop'
if($ExpectSceneRefinements -and !$PreviewPipelineVersion){throw 'Scene refinement preview requires PreviewPipelineVersion.'}
if($PreviewPipelineVersion -and ($Action -ne 'Preview' -or $ProtectedGame -or $TestPrivateVulkan -or $SettingsPath -or $ExpectSettingsPath -or $PresetId)){
    throw 'Pipeline preview only accepts a disposable offline Preview fixture, without edits.'
}
[Console]::OutputEncoding=[Text.UTF8Encoding]::new($false);$OutputEncoding=[Console]::OutputEncoding
$repo=Split-Path $PSScriptRoot -Parent;Set-Location $repo
$task=[IO.Path]::GetFullPath($TestStoreRoot).TrimEnd('\')
$exe=[IO.Path]::GetFullPath($GameExe)
$offline=[IO.Path]::GetFullPath($OfflineAssets)
$manager=[IO.Path]::GetFullPath($Manager)
if($task -notlike 'D:\*' -or (!$ProtectedGame -and !$exe.StartsWith($task+'\',[StringComparison]::OrdinalIgnoreCase)) -or
 !$offline.StartsWith($task+'\',[StringComparison]::OrdinalIgnoreCase) -or
 !(Test-Path -LiteralPath $exe -PathType Leaf) -or !(Test-Path -LiteralPath $manager -PathType Leaf)){throw 'Expected contained D: fixture and assets.'}
$game=Split-Path $exe -Parent;$Case=[IO.Path]::GetFileNameWithoutExtension($exe)
$run=Join-Path $task ('gui-'+$Case+'-'+$Action+'-'+[guid]::NewGuid().ToString('N'))
[void][IO.Directory]::CreateDirectory($run);$env:TEMP=$env:TMP=$env:TMPDIR=$run
$state=if($CacheRoot){[IO.Path]::GetFullPath($CacheRoot)}else{Join-Path $task 'gui-test-cache'};if(!$state.StartsWith($task+'\',[StringComparison]::OrdinalIgnoreCase)){throw 'Cache must be within sandbox.'};$store=$task
[void][IO.Directory]::CreateDirectory($state);'en'|Set-Content -LiteralPath (Join-Path $state 'language.txt')
$asset=[pscustomobject]@{Path=$manager;Sha256=(Get-FileHash -LiteralPath $manager).Hash}
function OtherGame {
   @(Get-Process | Where-Object {$_.ProcessName -match '^(Stray|Stray-Win64-Shipping|TOMB2|LFS|NR-Nexus-Carrier|nexus-carrier|TBC-Win64-Shipping|vkQuake|bg3|bg3_dx11|MafiaDefinitiveEdition|JustCause2|Doom3|Xonotic|source_app)$'} | Where-Object {try{!$_.Path.StartsWith($game+'\',[StringComparison]::OrdinalIgnoreCase)}catch{$true}})
}
if(OtherGame){throw 'other real-machine task active'}
Add-Type -AssemblyName UIAutomationClient,UIAutomationTypes,System.Drawing,PresentationCore
Add-Type @"
using System;using System.Runtime.InteropServices;
public static class NnmClick { [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow(); [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr hwnd,out uint processId); [DllImport("user32.dll",CharSet=CharSet.Unicode)] public static extern int GetClassName(IntPtr hwnd,System.Text.StringBuilder text,int max); [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr hwnd,uint msg,IntPtr wParam,IntPtr lParam);}
"@
$timer=[Diagnostics.Stopwatch]::StartNew()
$publishedCatalog=$null
try {
if($PreviewPipelineVersion){
    # Keep the fixture's registered offline inputs visible to the private runtime.
    # Publish a complete planning catalog without overwriting existing metadata.
    . (Join-Path $PSScriptRoot 'project-paths.ps1')
    $destination=Resolve-NexusProjectPath -Root $task -Path (Join-Path $offline 'nnm-local-release.json')
    $staged=Join-Path $run 'preview-catalog.json'
    $catalog=@{version=$PreviewPipelineVersion;previewRun=[IO.Path]::GetFileName($run)}
    foreach($key in 'full','core','manifest','bridge'){
        $catalog[$key]=@{name="preview-only-$key.zip";sha256=('0'*64);bytes=1}
    }
    $catalog | ConvertTo-Json | Set-Content -LiteralPath $staged -Encoding utf8
    $catalogHash=(Get-FileHash -LiteralPath $staged -Algorithm SHA256).Hash
    [IO.File]::Move($staged,$destination)
    $publishedCatalog=$destination
}
$launchArgs=@('--state-root',('"{0}"' -f $state),'--test-store',('"{0}"'-f$store),'--offline-assets',('"{0}"'-f$offline),'--private-runtime','--game',('"{0}"'-f$exe))
if($ProtectedGame){
 if($TestPrivateVulkan){throw 'Private layer fixture cannot use a player game.'}
 $launchArgs=@('--state-root',('"{0}"' -f $state),'--offline-assets',('"{0}"'-f$offline),'--private-runtime','--game',('"{0}"'-f$exe))
}
if($TestPrivateVulkan){$launchArgs+='--test-private-vulkan'}
if($ProfileRoot){$profile=[IO.Path]::GetFullPath($ProfileRoot);if(!$profile.StartsWith($task+'\',[StringComparison]::OrdinalIgnoreCase)){throw 'Profile test root must stay within sandbox.'};[void][IO.Directory]::CreateDirectory($profile);$launchArgs+=@('--profile-root',('"{0}"'-f$profile))}
$p=Start-Process -FilePath $asset.Path -ArgumentList $launchArgs -PassThru
$record=[ordered]@{case=$Case;action=$Action;manager=$asset.Path;sha256=$asset.Sha256;game=$exe;pid=$p.Id;started=$p.StartTime.ToString('o');run=$run}
$record|ConvertTo-Json | Set-Content -LiteralPath (Join-Path $run 'identity.json')
function Element { $p.Refresh();if($p.HasExited -or $p.Path-ne$asset.Path){throw 'NNM identity lost'};[IntPtr]$handle=$p.MainWindowHandle;if($handle-ne[IntPtr]::Zero){try{[Windows.Automation.AutomationElement]::FromHandle($handle)}catch{}} }
function Find($root,[string]$id){$root.FindFirst([Windows.Automation.TreeScope]::Descendants,[Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::AutomationIdProperty,$id))}
function FindName($root,[string]$name){$root.FindFirst([Windows.Automation.TreeScope]::Descendants,[Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::NameProperty,$name))}
function Invoke($el){if(!$el-or$el.Current.ProcessId-ne$p.Id-or!$el.Current.IsEnabled){throw 'GUI element absent or not owned'};try{$el.GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke()}catch{$h=[IntPtr]$el.Current.NativeWindowHandle;$class=[Text.StringBuilder]::new(64);[void][NnmClick]::GetClassName($h,$class,64);if($class.ToString()-ne'Button'-or![NnmClick]::PostMessage($h,0xf5,[IntPtr]::Zero,[IntPtr]::Zero)){throw}}}
function Dump($w,$name){$w.FindAll([Windows.Automation.TreeScope]::Descendants,[Windows.Automation.Condition]::TrueCondition)|ForEach-Object{try{[pscustomobject]@{Name=$_.Current.Name;Id=$_.Current.AutomationId;Type=$_.Current.ControlType.ProgrammaticName;Enabled=$_.Current.IsEnabled;Bounds=@{X=$_.Current.BoundingRectangle.X;Y=$_.Current.BoundingRectangle.Y;Width=$_.Current.BoundingRectangle.Width;Height=$_.Current.BoundingRectangle.Height}}}catch{}}|ConvertTo-Json -Depth 3|Set-Content -LiteralPath (Join-Path $run $name) -Encoding UTF8}
function Snap($w,$name){if(OtherGame){return};[uint32]$foregroundPid=0;[void][NnmClick]::GetWindowThreadProcessId([NnmClick]::GetForegroundWindow(),[ref]$foregroundPid);if($foregroundPid-ne$p.Id){return};$rect=$w.Current.BoundingRectangle;if($rect.Width-le0){return};$b=[Drawing.Bitmap]::new([int]$rect.Width,[int]$rect.Height);$g=[Drawing.Graphics]::FromImage($b);$g.CopyFromScreen([int]$rect.X,[int]$rect.Y,0,0,$b.Size);$b.Save((Join-Path $run $name));$g.Dispose();$b.Dispose()}
function WaitButton([string]$id,[string]$name,[int]$seconds){
 $until=[DateTime]::UtcNow.AddSeconds($seconds)
 do {if(OtherGame){throw 'other game started before confirmation'};$w=Element;if($w){$errorText=@($w.FindAll([Windows.Automation.TreeScope]::Descendants,[Windows.Automation.Condition]::TrueCondition)|Where-Object {$_.Current.Name.StartsWith("Error:")}|Select-Object -First 1);if($errorText){throw $errorText[0].Current.Name};$b=Find $w $id;if($b-and$b.Current.IsEnabled-and($name-eq''-or$b.Current.Name-eq$name)){return $b}};Start-Sleep -Milliseconds 250}while([DateTime]::UtcNow-lt$until)
 throw "GUI not ready: $id $name"
}
function Dialog {
 $w=Element;$nested=$w.FindFirst([Windows.Automation.TreeScope]::Descendants,[Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::ControlTypeProperty,[Windows.Automation.ControlType]::Window))
 if($nested){return $nested}
 $children=[Windows.Automation.AutomationElement]::RootElement.FindAll([Windows.Automation.TreeScope]::Children,[Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::ProcessIdProperty,[int]$p.Id))
 @($children|Where-Object {$_.Current.NativeWindowHandle-ne$w.Current.NativeWindowHandle})|Select-Object -First 1
}
function Confirm{
 $until=[DateTime]::UtcNow.AddSeconds(5)
 do{$d=Dialog;if($d){$ok=Find $d '1';if(!$ok){$ok=FindName $d 'OK'};if(!$ok){$ok=FindName $d '确定'};if($ok){Dump $d 'confirm-tree.json';Snap $d 'confirm.png';Invoke $ok;return}};Start-Sleep -Milliseconds 200}while([DateTime]::UtcNow-lt$until)
 throw 'Confirmation dialog did not expose OK'
}
function SetCombo($c,[string]$text){
 $c.GetCurrentPattern([Windows.Automation.ExpandCollapsePattern]::Pattern).Expand();Start-Sleep -Milliseconds 200
 $item=@($c.FindAll([Windows.Automation.TreeScope]::Descendants,[Windows.Automation.Condition]::TrueCondition)|Where-Object {($_.Current.Name-eq$text-or$_.Current.Name -match (', '+[regex]::Escape($text)+'\]$'))-and$_.GetSupportedPatterns().ProgrammaticName-contains'SelectionItemPatternIdentifiers.Pattern'})|Select-Object -First 1
 if(!$item){$w=Element;$item=@($w.FindAll([Windows.Automation.TreeScope]::Descendants,[Windows.Automation.Condition]::TrueCondition)|Where-Object {($_.Current.Name-eq$text-or$_.Current.Name -match (', '+[regex]::Escape($text)+'\]$'))-and$_.GetSupportedPatterns().ProgrammaticName-contains'SelectionItemPatternIdentifiers.Pattern'})|Select-Object -First 1}
 if(!$item){throw "Combo option absent: $text"}
 $item.GetCurrentPattern([Windows.Automation.SelectionItemPattern]::Pattern).Select()
 try{$c.GetCurrentPattern([Windows.Automation.ExpandCollapsePattern]::Pattern).Collapse()}catch{}
}
function ConfigDialog {
  $w=Element;if($w -and (Find $w 'SaveGameSettings')){return $w}
  $d=Dialog;if($d -and (Find $d 'SaveGameSettings')){return $d}
}
function ExpandGroup($d,[string]$group){
  $groupElement=@($d.FindAll([Windows.Automation.TreeScope]::Descendants,[Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::NameProperty,$group))|Where-Object {$_.GetSupportedPatterns().ProgrammaticName -contains 'ExpandCollapsePatternIdentifiers.Pattern'})|Select-Object -First 1
  if(!$groupElement){throw "Missing config group $group"}
  $groupElement.GetCurrentPattern([Windows.Automation.ExpandCollapsePattern]::Pattern).Expand()
  Start-Sleep -Milliseconds 150
  return $groupElement
}
function Assert-PipelinePreviewValues($items,[System.Collections.IDictionary]$expected,[string]$controlType){
    foreach($id in $expected.Keys){
        $matches=@($items | Where-Object id -ceq $id)
        if($matches.Count -ne 1){throw "Missing or duplicate preview field: $id"}
        $item=$matches[0]
        if($controlType -and $item.controlType -cne $controlType){
            throw "Unexpected control type for ${id}: $($item.controlType)"
        }
        if($item.value -cne $expected[$id]){
            throw "Unexpected new-draft value for ${id}: $($item.value)"
        }
    }
}
function Save-PipelinePreview($dialog){
    $expected=[ordered]@{
        'Quality'=@('NRUnifiedDLSSSR','NRDLSSSRMode','NRDLSSSRPreset')
        'Scene data'=@('NRSceneFeed')
        'Frame generation'=@('NRIndependentFG','NRIndependentFGBackend','NRDLSSMFGModel','NRDLSSMFGMultiplier',
            'NRDLSSMFGDynamic','NRDLSSMFGDynamicMaximum','NRDLSSMFGDynamicTarget','NRStreamlineLimiter','NRStreamlineLimitFps')
        'FG input (advanced)'=@('NRFrameGenerationInput')
        'Motion estimation'=@('NRMotionEstimator','NRAmdAnalysisSize')
        'Depth and motion · Advanced'=@('NRDepthMode','NRMVecScaleX','NRMVecScaleY','NRPresentMVecUnits')
        'Model'=@('NRIntensity','NRPreset','NRPass2Preset')
        'Hook'=@('NRHookPoint','NRAutoFgFallback','NRPass2Stage','NRPass3Stage','NRPass4Stage')
        'Resolution'=@('NRResolutionScale','NRPass2ResolutionMode','NRPass2ResolutionScale')
        'General'=@('NeuralUplift')
    }
    if($ExpectSceneRefinements){
        $expected['Scene data']+=@('NRScenePictureLayers','NRSceneInterfaceStands')
    }
    $tree=Get-Content -LiteralPath (Join-Path $run 'config-preview.json') -Raw | ConvertFrom-Json
    if(!($tree.Name -like "$PreviewPipelineVersion · Pending*") -or !(Find $dialog 'ImportCustomSlot') -or !(Find $dialog 'ExportCustomSlot')){
        throw 'Expected a v5 pipeline contract and a new offline draft. Check the catalog and embedded version.'
    }
    foreach($id in 'official_lite','official_balanced','official_max','custom_slot_1','custom_slot_2','custom_slot_3'){
        if(!(Find $dialog "Preset_$id")){throw "Missing preset: $id"}
    }
    $pane=$dialog.FindFirst([Windows.Automation.TreeScope]::Descendants,[Windows.Automation.PropertyCondition]::new(
        [Windows.Automation.AutomationElement]::ControlTypeProperty,[Windows.Automation.ControlType]::Pane))
    if(!$pane -or $pane.Current.ProcessId -ne $p.Id){throw 'Settings scroll viewer missing'}
    $scroll=$pane.GetCurrentPattern([Windows.Automation.ScrollPattern]::Pattern)
    $record.pipelineVersion=$PreviewPipelineVersion
    $record.groups=[ordered]@{}
    foreach($name in $expected.Keys){
        if((OtherGame) -or !(Element) -or $dialog.Current.ProcessId -ne $p.Id){throw 'Unsafe preview context'}
        $group=ExpandGroup $dialog $name
        if($name -eq 'Frame generation' -and (Find $group 'NRFrameGenerationInput')){throw 'FG entry duplicated in the main group'}
        if($name -eq 'Motion estimation' -and (!(FindName $group 'AMD FidelityFX') -or !(FindName $group 'NVIDIA Optical Flow'))){
            throw 'Missing motion provider headings'
        }
        if($name -in 'Model','Hook','Resolution'){
            $label=@{Model='NR model';Hook='Hook stage';Resolution='Resolution scale'}[$name]
            foreach($pass in 2..4){
                if(!(FindName $group "Pass $pass · $label")){throw "Missing Pass $pass label in $name"}
            }
        }
        $ids=$expected[$name]
        $first=Find $group $ids[0]
        if(!$first){throw "Missing preview field: $($ids[0])"}
        $viewport=$pane.Current.BoundingRectangle
        if($scroll.Current.VerticallyScrollable){
            $range=$viewport.Height*(100/$scroll.Current.VerticalViewSize-1)
            $offset=if($name -eq 'Frame generation'){0.10}else{0.18}
            $target=$scroll.Current.VerticalScrollPercent+100*($first.Current.BoundingRectangle.Top-$viewport.Top-$viewport.Height*$offset)/$range
            $scroll.SetScrollPercent(-1.0,[Math]::Clamp([double]$target,0.0,100.0))
            Start-Sleep -Milliseconds 200
        }
        $file='config-'+$name.ToLowerInvariant().Replace(' ','-')
        Dump $group "$file.json"
        if([NnmClick]::GetForegroundWindow() -ne [IntPtr]$dialog.Current.NativeWindowHandle){throw 'Settings dialog lost focus'}
        Snap $dialog "$file.png"
        if(!(Test-Path -LiteralPath (Join-Path $run "$file.png"))){throw "Missing preview image for $name"}
        $record.groups[$name]=foreach($id in $ids){
            $field=Find $group $id
            if(!$field -or $field.Current.ProcessId -ne $p.Id -or $field.Current.IsOffscreen -or
                !$viewport.Contains($field.Current.BoundingRectangle)){throw "Preview field not visible: $id"}
            $value=switch($field.Current.ControlType.ProgrammaticName){
                'ControlType.CheckBox' {$field.GetCurrentPattern([Windows.Automation.TogglePattern]::Pattern).Current.ToggleState.ToString()}
                'ControlType.ComboBox' {($field.GetCurrentPattern([Windows.Automation.SelectionPattern]::Pattern).Current.GetSelection() | Select-Object -First 1).Current.Name}
                default {$field.GetCurrentPattern([Windows.Automation.ValuePattern]::Pattern).Current.Value}
            }
            [pscustomobject]@{id=$id;name=$field.Current.Name;value=$value;enabled=$field.Current.IsEnabled;controlType=$field.Current.ControlType.ProgrammaticName}
        }
        $group.GetCurrentPattern([Windows.Automation.ExpandCollapsePattern]::Pattern).Collapse()
    }
    $draftFg=@{NRFrameGenerationInput='Auto';NRIndependentFGBackend='NVIDIA Streamline';NRDLSSMFGModel='XeSS-FG'
        NRDLSSMFGMultiplier='3x';NRDLSSMFGDynamic='On';NRDLSSMFGDynamicMaximum='Auto';NRDLSSMFGDynamicTarget='0'
        NRStreamlineLimiter='NVIDIA Reflex';NRStreamlineLimitFps='0';NRPresentMVecUnits='Auto'}
    Assert-PipelinePreviewValues (@($record.groups['Frame generation'])+@($record.groups['FG input (advanced)'])+
        @($record.groups['Depth and motion · Advanced'])) $draftFg
    if($ExpectSceneRefinements){
        Assert-PipelinePreviewValues $record.groups['Scene data'] @{
            NRSceneFeed='On'; NRScenePictureLayers='Off'; NRSceneInterfaceStands='Off'
        } 'ControlType.CheckBox'
        $record.sceneRefinementsChecked=$true
    }
}
try{
 if($Action-eq'FailFeedback'){
   if($ProtectedGame){throw 'Failure injection requires isolated disposable game fixture.'}
   # The missing private runtime fails before any game mutation. No install click is possible.
   $until=[DateTime]::UtcNow.AddSeconds(45);do{if(OtherGame){throw 'Other game started'};$w=Element;$b=if($w){Find $w 'FailureFeedback'};if($b-and$b.Current.IsEnabled){break};Start-Sleep -Milliseconds 250}while([DateTime]::UtcNow-lt$until)
   if(!$b){throw 'Real installation failure feedback did not appear'}
   Dump $w 'error-tree.json';Invoke $b
   $until=[DateTime]::UtcNow.AddSeconds(10);do{$d=Dialog;if(!$d-or!(Find $d 'CopyFeedback')){Start-Sleep -Milliseconds 250}}while((!$d-or!(Find $d 'CopyFeedback'))-and[DateTime]::UtcNow-lt$until)
   if(!$d){throw 'Failure feedback dialog missing'}
   $preview=Find $d 'FeedbackPreview';if(!$preview){$preview=$d.FindFirst([Windows.Automation.TreeScope]::Descendants,[Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::ControlTypeProperty,[Windows.Automation.ControlType]::Edit))}
   $pattern=$preview.GetCurrentPattern([Windows.Automation.ValuePattern]::Pattern);$original=$pattern.Current.Value
   if($original-notmatch'Missing verified offline asset|Offline archive digest'){throw 'Actual asset failure not found in report'}
   $pattern.SetValue($original+" `nSynthetic path C:\Users\NnmFixture\secret.txt")
   $prior=[Windows.Clipboard]::GetDataObject()
   try{Invoke (Find $d 'CopyFeedback');Start-Sleep -Milliseconds 300;$copied=[Windows.Clipboard]::GetText();if($copied-match'NnmFixture'-or$copied-notmatch'Missing verified offline asset|Offline archive digest'){throw 'Unexpected redacted clipboard'};$copied|Set-Content -LiteralPath (Join-Path $run 'redacted.txt') -Encoding UTF8}
   finally{if($prior){[Windows.Clipboard]::SetDataObject($prior,$true)}else{[Windows.Clipboard]::Clear()}}
   Dump $d 'feedback-tree.json';Snap $d 'feedback.png';Invoke (Find $d 'CloseFeedback')
   $record.result='FeedbackCopied';$record.elapsedMilliseconds=$timer.ElapsedMilliseconds;return
 }
 if($Action-eq'Preview'){
   [void](WaitButton 'InstallNexus' '' 60);$w=Element;Dump $w 'before-tree.json';Snap $w 'before.png'
   Invoke (WaitButton 'GameSettings' '' 15)
   $until=[DateTime]::UtcNow.AddSeconds(15);do{$d=ConfigDialog;if(!$d){Start-Sleep -Milliseconds 250}}while(!$d-and[DateTime]::UtcNow-lt$until)
   if(!$d){throw 'Configuration preview did not load'}
   Dump $d 'config-preview.json';Snap $d 'config-preview.png'
   if($PreviewPipelineVersion){Save-PipelinePreview $d}
   Invoke (Find $d 'CloseGameSettings')
   $record.result='Previewed';$record.elapsedMilliseconds=$timer.ElapsedMilliseconds;return
 }
 if($Action-eq'Configure'){
   if($SettingsPath){$settingsPathResolved=[IO.Path]::GetFullPath($SettingsPath);if(!$settingsPathResolved.StartsWith($task+'\',[StringComparison]::OrdinalIgnoreCase)){throw 'Configuration fixture must stay in D sandbox.'};$edits=Get-Content -LiteralPath $settingsPathResolved -Raw|ConvertFrom-Json}else{$edits=@()}
   [void](WaitButton 'InstallNexus' 'Launch' 90);Invoke (WaitButton 'GameSettings' '' 20)
   $until=[DateTime]::UtcNow.AddSeconds(15);do{$d=ConfigDialog;if(!$d){Start-Sleep -Milliseconds 250}}while(!$d-and[DateTime]::UtcNow-lt$until)
   if(!$d){throw 'Configuration dialog did not load'}
   Dump $d 'config-before.json';Snap $d 'config-before.png'
   if($ExpectSettingsPath){
     $expectPath=[IO.Path]::GetFullPath($ExpectSettingsPath);if(!$expectPath.StartsWith($task+'\',[StringComparison]::OrdinalIgnoreCase)){throw 'Expected config fixture must stay in D sandbox.'}
     $expectedSettings=Get-Content -LiteralPath $expectPath -Raw|ConvertFrom-Json;$record.observed=@()
     foreach($expectedSetting in $expectedSettings){
       $control=Find $d $expectedSetting.key;if(!$control){[void](ExpandGroup $d $expectedSetting.group);$control=Find $d $expectedSetting.key}
       if(!$control){throw "Missing observed field $($expectedSetting.key)"}
       $type=$control.Current.ControlType.ProgrammaticName
       $actual=if($type-eq'ControlType.CheckBox'){if($control.GetCurrentPattern([Windows.Automation.TogglePattern]::Pattern).Current.ToggleState.ToString()-eq'On'){'1'}else{'0'}}
       elseif($type-eq'ControlType.ComboBox'){($control.GetCurrentPattern([Windows.Automation.SelectionPattern]::Pattern).Current.GetSelection()|Select-Object -First 1).Current.Name}
       else{$control.GetCurrentPattern([Windows.Automation.ValuePattern]::Pattern).Current.Value}
       $wanted=if($expectedSetting.choice){[string]$expectedSetting.choice}else{[string]$expectedSetting.value}
       if($actual-ne$wanted -and $actual-notmatch(', '+[regex]::Escape($wanted)+'\]$')){throw "Runtime roundtrip mismatch $($expectedSetting.key): expected $wanted, actual $actual"}
       $record.observed+=@{key=$expectedSetting.key;expected=$wanted;actual=$actual}
     }
   }
   if($PresetId){Invoke (Find $d ('Preset_'+$PresetId))}
   $record.edits=@()
   foreach($edit in $edits){
     if(OtherGame){throw 'Other game started; do not edit further settings'}
     $control=Find $d $edit.key;$groupElement=$null
     if(!$control){$groupElement=ExpandGroup $d $edit.group;$control=Find $d $edit.key}
     if(!$control -or !$control.Current.IsEnabled){throw "Unavailable field $($edit.key)"}
     $type=$control.Current.ControlType.ProgrammaticName
     if($type-eq'ControlType.ComboBox'){SetCombo $control $edit.choice}
     elseif($type-eq'ControlType.CheckBox'){$toggle=$control.GetCurrentPattern([Windows.Automation.TogglePattern]::Pattern);$desired=if($edit.value-eq'1'){'On'}else{'Off'};if($toggle.Current.ToggleState.ToString()-ne$desired){$toggle.Toggle()}}
     else{$control.GetCurrentPattern([Windows.Automation.ValuePattern]::Pattern).SetValue([string]$edit.value)}
     $record.edits+=@{key=$edit.key;value=$edit.value;controlType=$type}
   }
   Dump $d 'config-edited.json';Snap $d 'config-edited.png';Invoke (Find $d 'SaveGameSettings')
   $until=[DateTime]::UtcNow.AddSeconds(10);do{$d=ConfigDialog;if($d){$saved=@($d.FindAll([Windows.Automation.TreeScope]::Descendants,[Windows.Automation.Condition]::TrueCondition)|Where-Object {$_.Current.Name.StartsWith('Saved')-or$_.Current.Name.StartsWith('Pending')})|Select-Object -First 1;if($saved){break}};Start-Sleep -Milliseconds 250}while([DateTime]::UtcNow-lt$until)
   if(!$saved){Dump $d 'config-save-error.json';throw 'Settings save did not report Saved or Pending'}
   $record.result=$saved.Current.Name;$record.elapsedMilliseconds=$timer.ElapsedMilliseconds;Dump $d 'config-saved.json';Snap $d 'config-saved.png';Invoke (Find $d 'CloseGameSettings');return
 }
 # Explicit native renderer selection is needed for the delayed-import fixture and
 # Stray; use the same Advanced UI players use, rather than injecting a script API.
 if($Api -ne 'Auto' -and $Action-eq'Install'){
   $advanced=WaitButton 'AdvancedRoute' '' 90;Invoke $advanced;Start-Sleep -Milliseconds 700
   $d=Dialog;if(!$d){throw 'advanced dialog missing'}
   $apiControl=Find $d 'ApiChoice';SetCombo $apiControl $Api;Invoke (Find $d 'ConfirmAdvanced')
 }
 $id=if($Action-eq'Uninstall'){'UninstallNexus'}else{'InstallNexus'}
 $button=WaitButton $id $Action 90
 $w=Element;Dump $w 'before-tree.json';Snap $w 'before.png';$record.readyMilliseconds=$timer.ElapsedMilliseconds
 Invoke $button
 if($Action-ne'Launch'){Confirm}
 $record.confirmed=$Action-ne'Launch'
 # Keep the GUI installation transaction running safely in the background if the
 # independent Scene Feed task starts. No input or screenshot against its window.
 $until=[DateTime]::UtcNow.AddSeconds(100)
 do{
  $w=Element;$b=Find $w 'InstallNexus'
  if(OtherGame){try{$w.GetCurrentPattern([Windows.Automation.WindowPattern]::Pattern).SetWindowVisualState([Windows.Automation.WindowVisualState]::Minimized)}catch{}}
  if($Action-eq'Launch'){ $gameProcess=@(Get-Process -Name ([IO.Path]::GetFileNameWithoutExtension($exe)) -ErrorAction SilentlyContinue|Where-Object {try{$_.Path -eq $exe}catch{$false}}); if($gameProcess.Count-eq1){$record.result='Launched';$record.launchedPid=$gameProcess[0].Id;$record.launchedAt=$gameProcess[0].StartTime.ToString('o');break} }
  $expected=if($Action-eq'Install'){'Launch'}elseif($Action-eq'Uninstall'){'Install'}else{'Launch'}
  if($Action-ne'Launch'-and$b-and$b.Current.IsEnabled-and$b.Current.Name-eq$expected){$record.result=$expected;break}
  if($Action-eq'Uninstall'-and$b-and$b.Current.Name-eq'Install'){ $removed=FindName $w 'Not installed'; $remove=Find $w 'UninstallNexus'; if($removed-and$remove-and!$remove.Current.IsEnabled){$record.result='Install';$record.rendererChoiceRequired=!$b.Current.IsEnabled;break}}
  Start-Sleep -Milliseconds 400
 }while([DateTime]::UtcNow-lt$until)
 $w=Element;Dump $w 'after-tree.json';if($Action-ne'Launch'){Snap $w 'after.png'}
 if(!$record.result){throw 'GUI operation did not reach expected status'}
 $record.elapsedMilliseconds=$timer.ElapsedMilliseconds;$record.workingSet=$p.WorkingSet64
}finally{
 if(!$p.HasExited){
   $p.Refresh();if($p.Path-eq$asset.Path){
     if($Action-eq'Configure'-or$Action-eq'Preview'){try{$d=ConfigDialog;if($d){$b=Find $d 'CloseGameSettings';if($b-and$b.Current.IsEnabled){Invoke $b}}}catch{}}
     try{$w=Element;$close=if($w){Find $w 'CloseWindow'};if($close-and$close.Current.IsEnabled){Invoke $close}else{[void]$p.CloseMainWindow()}}catch{[void]$p.CloseMainWindow()}
     [void]$p.WaitForExit(5000)
   }
 }
 $record.managerExited=$p.HasExited
 $record|ConvertTo-Json -Depth 5|Set-Content -LiteralPath (Join-Path $run 'result.json') -Encoding UTF8
}
$record|ConvertTo-Json
} finally {
    if($publishedCatalog){
        $path=Resolve-NexusProjectPath -Root $task -Path $publishedCatalog
        if((Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash -ne $catalogHash){
            throw 'Preview catalog changed during this run. Left the file untouched.'
        }
        [IO.File]::Delete($path)
    }
}
