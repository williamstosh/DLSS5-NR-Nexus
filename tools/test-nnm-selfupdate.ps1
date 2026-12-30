#Requires -Version 7.1
[CmdletBinding()]
param([string]$OutputDirectory="tmp/nnm/selfupdate/$([guid]::NewGuid().ToString('N'))")
$ErrorActionPreference='Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot '../tests/test-support.ps1')
$output=Initialize-TestOutput $OutputDirectory
$repo=Split-Path -Parent $PSScriptRoot
$env:TEMP=$output;$env:TMP=$output;$env:TMPDIR=$output
$csc=Join-Path $env:WINDIR 'Microsoft.NET/Framework64/v4.0.30319/csc.exe'
$fixture=Join-Path $repo 'tests/nnm_selfupdate_fixture.cs'
$implementation=Join-Path $repo 'distribution/installer/NnmSelfUpdate.cs'
$old=Join-Path $output 'old.exe';$new=Join-Path $output 'new.exe'
function Build-Fixture([string]$path,[string]$version){
    $attributes=Join-Path $output "Version-$version.cs"
    [IO.File]::WriteAllText($attributes,"using System.Reflection; [assembly: AssemblyVersion(""$version.0"")] [assembly: AssemblyFileVersion(""$version.0"")] [assembly: AssemblyInformationalVersion(""$version"")]")
    & $csc /nologo /target:winexe /platform:x64 /main:NexusSetup.UpdateFixture "/out:$path" /r:System.Web.Extensions.dll $fixture $implementation $attributes
    if($LASTEXITCODE){throw 'Fixture compilation failed.'}
}
Build-Fixture $old '1.0.0';Build-Fixture $new '1.1.0'
$oldHash=(Get-FileHash -LiteralPath $old).Hash;$newHash=(Get-FileHash -LiteralPath $new).Hash
$script:checks=0
function Check([bool]$pass,[string]$text){if(!$pass){throw "Failed: $text"};$script:checks++;Write-Host "PASS $text"}
function Run-Case([string]$name,[string]$candidate,[string]$digest,[string]$version,[string]$expectedHash,[string]$expectedVersion,[switch]$LockTarget) {
    $dir=Join-Path $output $name;[void][IO.Directory]::CreateDirectory($dir)
    $target=Join-Path $dir 'NR Nexus Manager.exe';Copy-Item -LiteralPath $old -Destination $target
    $config=Join-Path $dir 'settings.json';[IO.File]::WriteAllText($config,'{"keep":true}')
    $configHash=(Get-FileHash -LiteralPath $config).Hash
    $result=Join-Path $dir 'result.txt'
    $lock=$null
    try{
        if($LockTarget){$lock=[IO.File]::Open($target,[IO.FileMode]::Open,[IO.FileAccess]::Read,[IO.FileShare]::Read)}
        $start=[Diagnostics.ProcessStartInfo]::new($target);$start.UseShellExecute=$false;$start.WorkingDirectory=$dir
        foreach($a in 'update',$result,$candidate,$digest,$version){$start.ArgumentList.Add($a)}
        $process=[Diagnostics.Process]::Start($start)
        try{if(!$process.WaitForExit(30000)){throw 'Original fixture did not finish naturally.'}}finally{$process.Dispose()}
        $deadline=[DateTime]::UtcNow.AddSeconds(70)
        while(!(Test-Path -LiteralPath $result)-and [DateTime]::UtcNow-lt $deadline){Start-Sleep -Milliseconds 100}
        Check (Test-Path -LiteralPath $result) "$name completed"
        $lines=[IO.File]::ReadAllLines($result)
        Check ($lines[0]-eq $expectedVersion) "$name expected running version"
        Check ((Get-FileHash -LiteralPath $target).Hash-eq $expectedHash) "$name expected executable SHA"
        Check ((Get-FileHash -LiteralPath $config).Hash-eq $configHash) "$name retained config"
        if($expectedVersion-ne 'Error'){
            Check ($lines[2]-eq '6' -and $lines[3]-ceq 'space test' -and $lines[4]-ceq 'quote" test' -and $lines[5]-ceq '' -and $lines[6]-ceq 'trail\') "$name preserved restart arguments"
            if($expectedVersion-eq '1.0.0'){Check (![string]::IsNullOrWhiteSpace($lines[1])) "$name reported failure"}
            else{Check ([string]::IsNullOrWhiteSpace($lines[1])) "$name no failure"}
        }
        Check (@(Get-ChildItem -LiteralPath $dir -Directory -Filter '.nnm-update-*').Count-eq 0) "$name removed owned transaction"
    } finally {if($lock){$lock.Dispose()}}
}
Run-Case success $new $newHash '1.1.0' $newHash '1.1.0'
Run-Case invalid-digest $new ('0'*64) '1.1.0' $oldHash 'Error'
Run-Case invalid-version $new $newHash '9.9.9' $oldHash 'Error'
Run-Case locked-target $new $newHash '1.1.0' $oldHash '1.0.0' -LockTarget
# Keep the declared x64 GUI product resources intact, but make the Windows
# loader reject the fixture by invalidating SizeOfImage. No actual code runs.
$broken=Join-Path $output 'broken.exe';$bytes=[IO.File]::ReadAllBytes($new)
$pe=[BitConverter]::ToInt32($bytes,60);[BitConverter]::GetBytes([uint32]0).CopyTo($bytes,$pe+24+56)
[IO.File]::WriteAllBytes($broken,$bytes)
Check ([Diagnostics.FileVersionInfo]::GetVersionInfo($broken).ProductName-eq 'NR Nexus Manager') 'broken fixture retains product metadata'
Run-Case relaunch-rollback $broken (Get-FileHash -LiteralPath $broken).Hash '1.1.0' $oldHash '1.0.0'
[pscustomobject]@{status='Passed';checks=$script:checks;oldSha=$oldHash;newSha=$newHash}|ConvertTo-Json|Set-Content -LiteralPath (Join-Path $output 'result.json')
Write-Host "PASSED $script:checks"
