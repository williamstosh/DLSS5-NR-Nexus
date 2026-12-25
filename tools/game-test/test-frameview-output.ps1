# Non-interactive tests: no installed application, process or configuration is opened.
#requires -Version 7.0
$ErrorActionPreference='Stop'
. "$PSScriptRoot/frameview-settings.ps1"
$base="[Setting]`r`nBenchmarkDirectory=C:\Bench`r`nOverlayBlackBackground=True`r`nK=old`r`nQ=z`r`n"
$applied=$base.Replace('C:\Bench','D:\test').Replace('Background=True','Background=False')
function Equal([string]$Expected,[string]$Result) {if ($Expected -cne $Result) {throw "Expected [$Expected]; got [$Result]"}}
Equal $base (Restore-FvText $base $applied $applied $applied)
$external=$applied.Replace('K=old','K=changed')
Equal ($base.Replace('K=old','K=changed')) (Restore-FvText $base $applied $external $applied)
Equal ($base.Replace('K=old','K=changed')) (Restore-FvText $base $applied $external $external)
Equal ($base.Replace('Q=z','Q=gui')) (Restore-FvText $base $applied $applied ($applied.Replace('Q=z','Q=gui')))
Equal ($base.Replace("Q=z`r`n",'')) (Restore-FvText $base $applied ($applied.Replace("Q=z`r`n",'')) $applied)
Equal ($base+"External=updated`r`n") (Restore-FvText $base $applied ($applied+"External=updated`r`n") $applied)
$originalFalse=$base.Replace('Background=True','Background=False')
Equal ($base) (Restore-FvText $originalFalse $applied ($applied.Replace('Background=False','Background=True')) $applied)
Equal ($base.Replace("`r`n","`n")) (Restore-FvText ($base.Replace("`r`n","`n")) ($applied.Replace("`r`n","`n")) ($applied.Replace("`r`n","`n")) ($applied.Replace("`r`n","`n")))
Equal ([char]0xfeff+$base) (Restore-FvText ([char]0xfeff+$base) ([char]0xfeff+$applied) ([char]0xfeff+$applied) ([char]0xfeff+$applied))
foreach ($case in @(
    {Restore-FvText $base $applied $external ($external.Replace('K=changed','K=gui'))},
    {Restore-FvText $base $applied ($applied.Replace('D:\test','C:\other')) $applied},
    {Restore-FvText $base $applied $applied ($applied+"K=duplicate`r`n")},
    {Restore-FvText $base $applied $applied ($applied.Replace('D:\test','C:\other'))}
)) {
    $bad=$false
    try {& $case|Out-Null} catch {$bad=$true}
    if (!$bad) {throw 'Expected rejection.'}
}
$errors=$null;$tokens=$null
$ast=[Management.Automation.Language.Parser]::ParseFile("$PSScriptRoot/frameview-output.ps1",[ref]$tokens,[ref]$errors)
if ($errors.Count) {throw $errors[0]}
$commands=@($ast.FindAll({param($n)$n -is [Management.Automation.Language.CommandAst]},$true)|ForEach-Object GetCommandName)
if (@($commands|Where-Object {$_ -in 'Stop-Process','Stop-Service','Restart-Service'}).Count) {throw 'FrameView output test must not call process or service termination commands.'}
'Passed: settings round-trip, close rewrite, external edits, conflicts, BOM/LF, scripts parsed; GUI not run.'
