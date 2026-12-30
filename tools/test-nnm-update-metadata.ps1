# Run with the installed Windows .NET Framework host (powershell.exe -STA).
param([Parameter(Mandatory)][string]$Manager,[Parameter(Mandatory)][string]$OutputDirectory,[switch]$RealLatest)
$ErrorActionPreference='Stop'
$repo=Split-Path $PSScriptRoot -Parent;Set-Location $repo
$out=[IO.Path]::GetFullPath($OutputDirectory)
if(!$out.StartsWith((Join-Path $repo 'tmp/nnm')+'\',[StringComparison]::OrdinalIgnoreCase)){throw 'Expected D: Manager test output.'}
[void][IO.Directory]::CreateDirectory($out);$env:TEMP=$env:TMP=$env:TMPDIR=$out
Add-Type -AssemblyName System.Web.Extensions,PresentationCore,WindowsBase
$assembly=[Reflection.Assembly]::LoadFrom([IO.Path]::GetFullPath($Manager))
$type=$assembly.GetType('NexusSetup.NnmAssets')
$select=$type.GetMethod('SelectManagerUpdate',[Reflection.BindingFlags]'Static,NonPublic')
$json=New-Object System.Web.Script.Serialization.JavaScriptSerializer
$results=@()
function Check([string]$name,[bool]$passed){if(!$passed){throw "FAIL $name"}; $script:results+=@{name=$name;passed=$true};Write-Host "PASS $name"}
function Release([string]$version,$asset,$draft=$false,$pre=$false){$json.DeserializeObject((@{tag_name="v$version";draft=$draft;prerelease=$pre;assets=@($asset)}|ConvertTo-Json -Depth 5))}
function ChooseManager($data,[string]$current){$select.Invoke($null,[object[]]@($data.PSObject.BaseObject,$current))}
$version='2.4.0';$name="NR-Nexus-Manager-v$version-aabbccdd.exe"
$asset=@{name=$name;state='uploaded';size=12345;digest='sha256:'+('a'*64);browser_download_url="https://github.com/williamstosh/DLSS5-NR-Nexus/releases/download/v$version/$name"}
$result=ChooseManager (Release $version $asset) '2.4.0-dev.1'
Check 'prerelease to matching stable' ($null-ne$result)
Check 'stable older than official newer' ($null-ne(ChooseManager (Release $version $asset) '2.3.0'))
Check 'same stable no update' ($null-eq(ChooseManager (Release $version $asset) '2.4.0'))
Check 'no downgrade' ($null-eq(ChooseManager (Release $version $asset) '2.5.0'))
Check 'draft ignored' ($null-eq(ChooseManager (Release $version $asset $true $false) '2.3.0'))
Check 'prerelease ignored' ($null-eq(ChooseManager (Release $version $asset $false $true) '2.3.0'))
Check 'missing asset' ($null-eq(ChooseManager (Release $version @()) '2.3.0'))
$a=$asset.Clone();$a.name='unrelated.exe';Check 'unrelated EXE ignored' ($null-eq(ChooseManager (Release $version $a) '2.3.0'))
$a=$asset.Clone();$a.state='new';Check 'incomplete upload ignored' ($null-eq(ChooseManager (Release $version $a) '2.3.0'))
$a=$asset.Clone();$a.digest='';$rejected=$false;try{[void](ChooseManager (Release $version $a) '2.3.0')}catch{$rejected=$true};Check 'missing SHA-256 rejected' $rejected
$a=$asset.Clone();$a.browser_download_url='https://example.invalid/Manager.exe';$rejected=$false;try{[void](ChooseManager (Release $version $a) '2.3.0')}catch{$rejected=$true};Check 'foreign release URL rejected' $rejected
$rejected=$false;try{[void](ChooseManager (Release $version @($asset,$asset)) '2.3.0')}catch{$rejected=$true};Check 'ambiguous matching assets rejected' $rejected
$lang=$assembly.GetType('NexusSetup.NnmLanguage')
foreach($code in @('en','de','fr','es','it','pt-BR','ru','bg','sl','tr','th','ja','ko','zh-Hans','zh-Hant')){
 $obj=$lang.GetConstructors()[0].Invoke([object[]]@([string]$code))
 foreach($key in @('Update Manager','Manager update available','Download the verified Manager update and restart?','Check for Manager updates','No newer Manager version','Manager update check failed','Manager update failed')){
   $localized=$lang.GetMethod('T').Invoke($obj,[object[]]@([string]$key))
   if([String]::IsNullOrWhiteSpace($localized)-or($code-ne'en'-and$localized-eq$key)){throw "Missing Manager update translation: $code / $key"}
 }
 Check "update UI translation $code" $true
}
if($RealLatest){
 try{
  $ctor=$type.GetConstructors([Reflection.BindingFlags]'Instance,NonPublic')[0]
  $provider=$ctor.Invoke([object[]]@([string]$out,$null,[bool]$false))
  $method=$type.GetMethod('ManagerUpdate',[Reflection.BindingFlags]'Instance,NonPublic')
  $result=$method.Invoke($provider,[object[]]@([string]'2.4.0',[Threading.CancellationToken]::None))
  $results+=@{name='live official latest';passed=$true;managerUpdateAvailable=($null-ne$result)}
 }catch{$results+=@{name='live official latest';passed=$false;error=$_.Exception.Message}}
}
$results|ConvertTo-Json -Depth 4|Set-Content -LiteralPath (Join-Path $out 'result.json') -Encoding UTF8
