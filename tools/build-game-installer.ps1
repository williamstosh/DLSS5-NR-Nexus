[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$OutputDirectory,
    [ValidatePattern('^[a-f0-9]{40}$')][string]$SourceCommit,
    [string]$ConfigPython,
    [ValidatePattern('^\d+\.\d+\.\d+$')][string]$TestVersion
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
$source = Join-Path $root 'distribution/installer'
$output = [IO.Path]::GetFullPath($OutputDirectory)
$version = & (Join-Path $PSScriptRoot 'check-version.ps1')
if ($TestVersion) {
    if ($SourceCommit -or $ConfigPython -or !$output.StartsWith((Join-Path $root 'tmp/nnm')+'\',[StringComparison]::OrdinalIgnoreCase)) {
        throw 'A simulated Manager version is only allowed in a contained local update test build.'
    }
    $version.Version = $TestVersion
    $version.NumericFileVersion = $TestVersion+'.0'
}
$revision = (& git --no-optional-locks -C $root rev-parse HEAD).Trim()
if ($LASTEXITCODE -ne 0) { throw 'Cannot identify installer source commit.' }
$sources = @(Get-ChildItem -LiteralPath $source -Recurse -File -Filter '*.cs' | Sort-Object Name)
if (-not $sources.Count) { throw 'No game installer C# sources found.' }
$compatibility = Join-Path $source 'data/Compatibility.ini'
if (-not (Test-Path -LiteralPath $compatibility -PathType Leaf)) { throw 'Missing installer compatibility facts.' }
$compatibilityHash = (Get-FileHash -LiteralPath $compatibility -Algorithm SHA256).Hash
$compatibilitySource = [IO.File]::ReadAllText((Join-Path $source 'Discovery.cs'))
if ([regex]::Match($compatibilitySource, 'CompatibilityHash\s*=\s*"([A-F0-9]{64})"').Groups[1].Value -cne $compatibilityHash) {
    throw 'The compatibility facts differ from the pin compiled into the installer.'
}
$officialSource = [IO.File]::ReadAllText((Join-Path $source 'OfficialSetup.cs'))
$officialVersion = [regex]::Match($officialSource, 'const string Version = "([^"]+)"').Groups[1].Value
$officialSha = [regex]::Match($officialSource, 'const string ExpectedSha256 = "([A-F0-9]{64})"').Groups[1].Value
$officialUrl = [regex]::Match($officialSource, 'const string DownloadUrl = "([^"]+)"').Groups[1].Value
$hostTag = (Get-Content -LiteralPath (Join-Path $root 'host/reshade-build.lock.json') -Raw | ConvertFrom-Json).source.tag
if (-not $officialVersion -or "v$officialVersion" -cne $hostTag -or -not $officialSha -or
    $officialUrl -cne "https://reshade.me/downloads/ReShade_Setup_$($officialVersion)_Addon.exe") {
    throw 'Update the official Full Add-on Setup pin alongside the ReShade source lock.'
}
if ($SourceCommit) {
    if ($revision -cne $SourceCommit) { throw 'Installer source commit differs from package source.' }
    $changes = @(& git --no-optional-locks -C $root status --porcelain --untracked-files=all -- 'distribution/installer' 'distribution/bridge' 'distribution/vulkan' 'database/scene-feed.json' 'ui/lang' 'docs/images/logo-mark.svg' 'version.h' 'brand.h' 'host/reshade-build.lock.json' 'host/reshade-official.lock.json' 'tools/build-game-installer.ps1' 'tools/export-installer-config.py')
    if ($LASTEXITCODE -ne 0 -or $changes.Count) { throw 'Freeze installer source and compatibility facts before packaging.' }
}
$compiler = Join-Path $env:WINDIR 'Microsoft.NET/Framework64/v4.0.30319/csc.exe'
if (-not (Test-Path -LiteralPath $compiler -PathType Leaf)) { throw 'The Windows .NET Framework x64 C# compiler is required.' }

[void][IO.Directory]::CreateDirectory($output)
$exe = Join-Path $output 'NR-Nexus-Manager.exe'
if ([IO.File]::Exists($exe)) { throw "Installer build target already exists: $exe" }
$icon = Join-Path $output ('logo-'+[guid]::NewGuid().ToString('N')+'.ico')
$metadata = Join-Path $output ("metadata-" + [guid]::NewGuid().ToString('N') + '.cs')
$brand = Get-Content -LiteralPath (Join-Path $root 'brand.h') -Raw
$name = [regex]::Match($brand, '(?m)^#define NR_NEXUS_NAME "([^"]+)"').Groups[1].Value
if (-not $name) { throw 'Missing shared product name.' }
$attributes = @"
using System.Reflection;
[assembly: AssemblyTitle("$name Manager")]
[assembly: AssemblyProduct("$name Manager")]
[assembly: AssemblyDescription("$name Manager")]
[assembly: AssemblyCompany("$name project")]
[assembly: AssemblyVersion("$($version.NumericFileVersion)")]
[assembly: AssemblyFileVersion("$($version.NumericFileVersion)")]
[assembly: AssemblyInformationalVersion("$($version.Version)")]
[assembly: AssemblyMetadata("SourceCommit", "$revision")]
"@
# Keep compiler scratch data with this invocation; do not change system settings.
$oldTemp = @($env:TEMP, $env:TMP, $env:TMPDIR)
$env:TEMP = $env:TMP = $env:TMPDIR = $output
$generatedContract = $null
try {
    # Release compilation embeds the actual frozen runtime contract and the known
    # historical v2.3.0 contract, rather than relying on a stale checked-in table.
    # Local preview builds can opt into the same generator with -ConfigPython.
    if ($SourceCommit -or $ConfigPython) {
        if (!$ConfigPython) {
            $uv = Get-Command uv -ErrorAction SilentlyContinue
            if ($uv) {
                $pythonVersion=(Get-Content -LiteralPath (Join-Path $root 'host/reshade-build.lock.json') -Raw | ConvertFrom-Json).toolchain.python
                $ConfigPython = (& $uv.Source python find $pythonVersion --managed-python | Select-Object -Last 1)
                if ($LASTEXITCODE -ne 0) { throw 'Pinned Python is not prepared for the Manager configuration exporter.' }
            } else {
                $localPython = Join-Path $root '.local/game-compare-venv/Scripts/python.exe'
                if (Test-Path -LiteralPath $localPython -PathType Leaf) { $ConfigPython = $localPython }
            }
        }
        if (!$ConfigPython -or !(Test-Path -LiteralPath $ConfigPython -PathType Leaf)) {
            throw 'Supply a prepared Python executable for the versioned Manager configuration exporter.'
        }
        $generatedContract = Join-Path $output ('contract-' + [guid]::NewGuid().ToString('N') + '.cs')
        $exportArguments = @('-B',(Join-Path $root 'tools/export-installer-config.py'),'--ref',$revision,'--version',$version.Version,'--cs-out',$generatedContract)
        if ($version.Version -ne '2.3.0') { $exportArguments += '--include-v230' }
        & $ConfigPython @exportArguments
        if ($LASTEXITCODE -ne 0 -or !(Test-Path -LiteralPath $generatedContract -PathType Leaf)) { throw 'Manager configuration contract generation failed.' }
        $sources = @($sources | Where-Object Name -ne 'NnmGeneratedContract.cs') + @(Get-Item -LiteralPath $generatedContract)
    }
    [IO.File]::WriteAllText($metadata, $attributes, [Text.UTF8Encoding]::new($true))
    Add-Type -AssemblyName System.Drawing
    $svg = [xml](Get-Content -LiteralPath (Join-Path $root 'docs/images/logo-mark.svg') -Raw)
    $paths = @($svg.SelectNodes("//*[local-name()='path']") | ForEach-Object {
        $points = [Collections.Generic.List[Drawing.PointF]]::new()
        $x = 0; $y = 0
        foreach($command in [regex]::Matches($_.d,'([MLHVZ])([0-9 ]*)')){
            $values=@($command.Groups[2].Value.Trim().Split(' ',[StringSplitOptions]::RemoveEmptyEntries))
            switch($command.Groups[1].Value){
                'M' {$x=[single]$values[0];$y=[single]$values[1]}
                'L' {$x=[single]$values[0];$y=[single]$values[1]}
                'H' {$x=[single]$values[0]}
                'V' {$y=[single]$values[0]}
                'Z' {continue}
            }
            $points.Add([Drawing.PointF]::new($x,$y))
        }
        if($points.Count -lt 3){throw 'Unexpected logo path geometry.'}
        ,($points.ToArray())
    })
    if($paths.Count -ne 3){throw 'Unexpected logo mark.'}
    $pngs = foreach($size in @(16,24,32,48,64,128,256)){
        $bmp=[Drawing.Bitmap]::new($size,$size,[Drawing.Imaging.PixelFormat]::Format32bppArgb)
        $graphics=[Drawing.Graphics]::FromImage($bmp)
        $memory=[IO.MemoryStream]::new()
        try {
            $graphics.Clear([Drawing.Color]::FromArgb(255,16,21,26))
            $graphics.SmoothingMode=[Drawing.Drawing2D.SmoothingMode]::AntiAlias
            $graphics.ScaleTransform($size/240.0,$size/240.0)
            foreach($polygon in $paths){$graphics.FillPolygon([Drawing.Brushes]::White,[Drawing.PointF[]]$polygon)}
            $bmp.Save($memory,[Drawing.Imaging.ImageFormat]::Png)
            [pscustomobject]@{Size=$size;Bytes=$memory.ToArray()}
        }finally{$memory.Dispose();$graphics.Dispose();$bmp.Dispose()}
    }
    $stream=[IO.File]::Create($icon);$writer=[IO.BinaryWriter]::new($stream)
    try{
        $writer.Write([uint16]0);$writer.Write([uint16]1);$writer.Write([uint16]$pngs.Count)
        $offset=6+16*$pngs.Count
        foreach($png in $pngs){
            $dim=[byte]($png.Size%256);$writer.Write($dim);$writer.Write($dim);$writer.Write([byte]0);$writer.Write([byte]0)
            $writer.Write([uint16]1);$writer.Write([uint16]32);$writer.Write([uint32]$png.Bytes.Length);$writer.Write([uint32]$offset)
            $offset+=$png.Bytes.Length
        }
        foreach($png in $pngs){$writer.Write([byte[]]$png.Bytes)}
    } finally{$writer.Dispose()}
    $compilerArguments = @('/nologo', '/target:winexe', '/platform:x64', '/optimize+', '/langversion:5',
        '/codepage:65001', '/main:NexusSetup.NnmEntry', ('/out:' + $exe), ('/win32icon:'+$icon), ('/win32manifest:'+(Join-Path $source 'data/Nnm.manifest')),
        '/reference:System.Windows.Forms.dll', '/reference:System.Drawing.dll',
        '/reference:System.Web.Extensions.dll', '/reference:System.Xml.Linq.dll',
        '/reference:System.Xaml.dll', '/reference:System.IO.Compression.dll', '/reference:System.IO.Compression.FileSystem.dll',
        '/reference:System.Net.Http.dll')
    $wpf=Join-Path $env:WINDIR 'Microsoft.NET/Framework64/v4.0.30319/WPF'
    foreach($assemblyName in 'WindowsBase.dll','PresentationCore.dll','PresentationFramework.dll','UIAutomationTypes.dll','UIAutomationProvider.dll','UIAutomationClient.dll'){
        $file=Join-Path $wpf $assemblyName
        if(!(Test-Path -LiteralPath $file)){throw "Missing .NET Framework WPF assembly: $assemblyName"}
        $compilerArguments+=('/reference:'+$file)
    }
    $resources=[ordered]@{
        'NNM.Strings'='distribution/installer/data/NnmStrings.tsv'
        'NNM.Database'='database/scene-feed.json'
        'NNM.Engine.Bridge/Manage.ps1'='distribution/bridge/Manage.ps1'
        'NNM.Engine.Bridge/Inspect.ps1'='distribution/bridge/Inspect.ps1'
        'NNM.Engine.Vulkan/Manage.ps1'='distribution/vulkan/Manage.ps1'
        'NNM.Engine.Vulkan/GameFiles.ps1'='distribution/vulkan/GameFiles.ps1'
        'NNM.Engine.Vulkan/Layer.ps1'='distribution/vulkan/Layer.ps1'
        'NNM.Engine.Vulkan/FindLayer.ps1'='distribution/vulkan/FindLayer.ps1'
        'NNM.Engine.Vulkan/Compatibility.ini'='distribution/installer/data/Compatibility.ini'
        'NNM.Engine.Bridge/reshade-official.lock.json'='host/reshade-official.lock.json'
    }
    foreach($language in Get-ChildItem -LiteralPath (Join-Path $root 'ui/lang') -Filter '*.hpp' -File){
        $resources['NNM.Lang.'+$language.BaseName]='ui/lang/'+$language.Name
    }
    foreach($entry in $resources.GetEnumerator()){
        $file=Join-Path $root $entry.Value
        if(!(Test-Path -LiteralPath $file)){throw "Missing Manager resource: $($entry.Value)"}
        $compilerArguments+=('/resource:'+$file+','+$entry.Key)
    }
    $messages = @(& $compiler @compilerArguments @($sources.FullName) $metadata 2>&1)
    if ($LASTEXITCODE -ne 0) { throw ('Installer compilation failed: ' + ($messages -join [Environment]::NewLine)) }
    $bytes = [IO.File]::ReadAllBytes($exe)
    $offset = [BitConverter]::ToInt32($bytes, 0x3c)
    $fileVersion = [Diagnostics.FileVersionInfo]::GetVersionInfo($exe)
    if ([BitConverter]::ToUInt32($bytes, $offset) -ne 0x4550 -or
        [BitConverter]::ToUInt16($bytes, $offset + 4) -ne 0x8664 -or
        [BitConverter]::ToUInt16($bytes, $offset + 24) -ne 0x20b -or
        [BitConverter]::ToUInt16($bytes, $offset + 92) -ne 2 -or
        $fileVersion.FileVersion -cne $version.NumericFileVersion -or
        $fileVersion.ProductVersion -cne $version.Version -or $fileVersion.ProductName -cne "$name Manager") {
        throw "Installer PE/version mismatch: machine=$([BitConverter]::ToUInt16($bytes,$offset+4)) format=$([BitConverter]::ToUInt16($bytes,$offset+24)) subsystem=$([BitConverter]::ToUInt16($bytes,$offset+92)) file=$($fileVersion.FileVersion) product=$($fileVersion.ProductVersion) name=$($fileVersion.ProductName); expected $($version.NumericFileVersion) / $($version.Version) / $name Manager."
    }
    [pscustomobject]@{
        Path = $exe
        Version = $version.Version
        Source = $revision
        Sha256 = (Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash
        CompatibilityPath = $compatibility
        CompatibilitySha256 = $compatibilityHash
        OfficialSetupVersion = $officialVersion
        OfficialSetupSha256 = $officialSha
        OfficialSetupUrl = $officialUrl
    }
} catch {
    if ([IO.File]::Exists($exe)) { [IO.File]::Delete($exe) }
    throw
} finally {
    if ([IO.File]::Exists($metadata)) { [IO.File]::Delete($metadata) }
    if ([IO.File]::Exists($icon)) { [IO.File]::Delete($icon) }
    if ($generatedContract -and [IO.File]::Exists($generatedContract)) { [IO.File]::Delete($generatedContract) }
    $env:TEMP = $oldTemp[0]
    $env:TMP = $oldTemp[1]
    $env:TMPDIR = $oldTemp[2]
}
