[CmdletBinding()]
param(
    [string]$OutputRoot,
    [string]$Snapshot,
    [string]$Manager,
    [string]$SyntheticProposal
)

$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
if (!$OutputRoot) { $OutputRoot = Join-Path $repo 'tmp/nnm' }
$out = Join-Path ([IO.Path]::GetFullPath($OutputRoot)) ('database-' + [guid]::NewGuid().ToString('N'))
if (!$out.StartsWith((Join-Path $repo 'tmp') + '\', [StringComparison]::OrdinalIgnoreCase)) {
    throw 'Use a project tmp directory for the Manager database fixture.'
}
[void][IO.Directory]::CreateDirectory($out)
$old = @($env:TEMP, $env:TMP, $env:TMPDIR)
try {
    $env:TEMP = $env:TMP = $env:TMPDIR = $out
    $source = Join-Path $repo 'distribution/installer'
    if (!$Snapshot) { $Snapshot = Join-Path $repo 'database/scene-feed.json' }
    $snapshot = (Resolve-Path -LiteralPath $Snapshot).Path
    $compiler = Join-Path $env:WINDIR 'Microsoft.NET/Framework64/v4.0.30319/csc.exe'
    $wpf = Join-Path (Split-Path $compiler) 'WPF'
    $exe = Join-Path $out 'database-tests.exe'
    $arguments = @('/nologo','/platform:x64','/target:exe','/langversion:5','/codepage:65001',
        '/main:NexusSetup.NnmDatabaseTests',('/out:' + $exe),'/r:System.Web.Extensions.dll',
        '/r:System.Windows.Forms.dll','/r:System.Drawing.dll','/r:System.Xml.Linq.dll','/r:System.Xaml.dll',
        '/r:System.IO.Compression.dll','/r:System.IO.Compression.FileSystem.dll','/r:System.Net.Http.dll',
        ('/resource:' + $snapshot + ',NNM.Database'),('/resource:' + $source + '/data/NnmStrings.tsv,NNM.Strings'))
    foreach ($name in 'WindowsBase','PresentationCore','PresentationFramework','UIAutomationTypes','UIAutomationProvider','UIAutomationClient') {
        $arguments += '/r:' + (Join-Path $wpf ($name + '.dll'))
    }
    foreach ($lang in Get-ChildItem -LiteralPath (Join-Path $repo 'ui/lang') -Filter '*.hpp' -File) {
        $arguments += '/resource:' + $lang.FullName + ',NNM.Lang.' + $lang.BaseName
    }
    $sources = (Get-ChildItem -LiteralPath $source -Filter '*.cs' -File -Recurse | Sort-Object Name).FullName
    & $compiler @arguments @sources (Join-Path $repo 'tests/nnm_database_tests.cs')
    if ($LASTEXITCODE) { throw 'Manager database fixture compilation failed.' }
    $inputs = @($out, $snapshot)
    if ($Manager) { $inputs += @('--manager', (Resolve-Path -LiteralPath $Manager).Path) }
    if ($SyntheticProposal) { $inputs += @('--proposal', (Resolve-Path -LiteralPath $SyntheticProposal).Path) }
    & $exe @inputs | Tee-Object -FilePath (Join-Path $out 'result.log')
    if ($LASTEXITCODE) { throw "Manager database tests failed. See $out" }
    Write-Output $out
} finally {
    $env:TEMP = $old[0]
    $env:TMP = $old[1]
    $env:TMPDIR = $old[2]
}
