[CmdletBinding()]
param([string]$OutputDirectory=(Join-Path $PSScriptRoot ('../tmp/tests/frayxel-roi-owner-'+[guid]::NewGuid().ToString('N'))),[string]$VcVars64)
$ErrorActionPreference='Stop'
$root=Split-Path $PSScriptRoot -Parent
. (Join-Path $root 'tests/test-support.ps1')
$dir=Initialize-TestOutput $OutputDirectory
$outcome='Failed'
$old=Get-Location
try {
    $env:TEMP=$env:TMP=$env:TMPDIR=$dir
    Set-Location -LiteralPath $dir
    Initialize-TestBuild $VcVars64
    $src=Join-Path $root 'tests/frayxel_roi_owner_module.cpp'
    foreach($n in 'addon-owner','backend-owner'){
        foreach($ext in 'dll','obj','lib','exp','pdb') { Register-TestDisposable -Directory $dir -Path (Join-Path $dir "$n.$ext") -Kind 'compiler-intermediate' }
        & cl.exe /nologo /std:c++20 /EHsc /MT /W4 /utf-8 /LD /DROI_OWNER_MOCK_DLL $src "/Fo$n.obj" "/Fe$n.dll" /link "/IMPLIB:$n.lib" *> (Join-Path $dir "$n.compile.log")
        if($LASTEXITCODE){throw "Owner DLL build failed: $n"}
    }
    $exe=Join-Path $dir 'owner-test.exe'
    Register-TestCompilerOutput -Directory $dir -ObjectPath (Join-Path $dir 'owner-test.obj') -ExecutablePath $exe
    & cl.exe /nologo /std:c++20 /EHsc /MT /W4 /utf-8 $src /Foowner-test.obj /Feowner-test.exe *> (Join-Path $dir 'owner-test.compile.log')
    if($LASTEXITCODE){throw 'Owner mock test build failed'}
    @{source=(Get-FileHash -LiteralPath $src).Hash;owner=(Get-FileHash -LiteralPath (Join-Path $root 'temporal/frayxel_roi_owner.hpp')).Hash} | ConvertTo-Json | Set-Content (Join-Path $dir 'inputs.json') -Encoding utf8
    Invoke-TestProcess $exe $dir 'frayxel-roi-owner' @((Join-Path $dir 'addon-owner.dll'),(Join-Path $dir 'backend-owner.dll')) -TimeoutMilliseconds 10000
    $outcome='Passed'
} finally {
    Set-Location $old
    Complete-TestOutput $dir -Outcome $outcome
}
