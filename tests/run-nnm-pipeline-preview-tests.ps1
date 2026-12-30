#Requires -Version 7.1
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$errors = $null
$ast = [Management.Automation.Language.Parser]::ParseFile((Join-Path $repo 'tools/test-nnm-gui.ps1'), [ref]$null, [ref]$errors)
if ($errors.Count) { throw $errors[0] }
$function = $ast.Find({param($node)
    $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -ceq 'Assert-PipelinePreviewValues'
}, $true)
if (!$function) { throw 'Missing preview receipt assertion.' }
. ([scriptblock]::Create($function.Extent.Text))

function Field($id, $value, $type = 'ControlType.CheckBox') {
    [pscustomobject]@{id=$id;value=$value;controlType=$type}
}
$expected = @{NRSceneFeed='On';NRScenePictureLayers='Off';NRSceneInterfaceStands='Off'}
$fields = @(Field NRSceneFeed On; Field NRScenePictureLayers Off; Field NRSceneInterfaceStands Off)
Assert-PipelinePreviewValues $fields $expected 'ControlType.CheckBox'
Assert-PipelinePreviewValues @(Field NRDLSSMFGModel 'XeSS-FG' 'ControlType.ComboBox') @{NRDLSSMFGModel='XeSS-FG'}

foreach ($case in @(
    @{name='missing refinement';items=@($fields[0],$fields[1]);message='Missing or duplicate preview field: NRSceneInterfaceStands'},
    @{name='duplicate refinement';items=@($fields+$fields[1]);message='Missing or duplicate preview field: NRScenePictureLayers'},
    @{name='unexpected enabled default';items=@($fields[0],(Field NRScenePictureLayers On),$fields[2]);message='Unexpected new-draft value for NRScenePictureLayers: On'},
    @{name='wrong control type';items=@($fields[0],$fields[1],(Field NRSceneInterfaceStands Off 'ControlType.ComboBox'));message='Unexpected control type for NRSceneInterfaceStands: ControlType.ComboBox'}
)) {
    try {
        Assert-PipelinePreviewValues $case.items $expected 'ControlType.CheckBox'
    } catch {
        if ($_.Exception.Message -cne $case.message) { throw }
        Write-Host "PASS $($case.name)"
        continue
    }
    throw "Expected rejection: $($case.name)"
}
Write-Host 'PASS pipeline preview values (6 CPU assertions; no Manager, game or UI launched)'
