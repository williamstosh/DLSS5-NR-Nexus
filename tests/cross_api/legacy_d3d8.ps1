<# Compile an isolated D3D8 source fixture. Only the three declaration headers
   are fetched, on first use. The renderer and translator are not build inputs. #>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateSet('x86','x64')][string]$Architecture,
    [string]$OutputDirectory,
    [switch]$LargeAddressAware,
    [switch]$HeadersOnly
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '../test-support.ps1')
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
$fixture = Join-Path $root 'tmp/cross-api/fixture'

function Get-Direct3D8Headers {
    # Mingw-w64 v13.0.0, Jason Edmeades, LGPL-2.1-or-later as stated in
    # each original file. Unmodified, local test inputs only. Do not package.
    $headers = [ordered]@{
        'd3d8.h' = 'E93563A03F30A83DAE6AFE20AD0061558F6A56FE7D101B3D883749B47D1EDEEF'
        'd3d8types.h' = '6443383135F69C8199F4C9C1B81717B94ADE16AE625F760F198D7C49D864353D'
        'd3d8caps.h' = '242B785317AECE7FE477E82FA4DCD293A7F482452E04256CD0082B08703351A2'
    }
    $base = 'https://raw.githubusercontent.com/mingw-w64/mingw-w64/v13.0.0/mingw-w64-headers/include'
    $path = Join-Path $fixture 'd3d8-headers-mingw-w64-v13.0.0'
    Assert-TestArtifactPath $path
    if (!(Test-Path -LiteralPath $path)) {
        $sources = @{}
        foreach ($name in $headers.Keys) {
            $response = Invoke-WebRequest -Uri "$base/$name" -TimeoutSec 30 -MaximumRedirection 0
            $bytes = $response.RawContentStream.ToArray()
            if ([Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($bytes)) -ne $headers[$name]) {
                throw "Unexpected D3D8 test header content for $name."
            }
            $sources[$name] = $bytes
        }
        $outcome = 'Failed'
        $cache = Initialize-TestOutput $path
        try {
            foreach ($name in $headers.Keys) {
                [IO.File]::WriteAllBytes((Join-Path $cache $name), $sources[$name])
            }
            $outcome = 'Passed'
        } finally {
            Complete-TestOutput $cache -Outcome $outcome
        }
    }
    foreach ($name in $headers.Keys) {
        $file = Join-Path $path $name
        Assert-TestArtifactPath $file
        if ((Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash -ne $headers[$name]) {
            throw "D3D8 header identity mismatch for $name."
        }
    }
    return $path
}

$headers = Get-Direct3D8Headers
if ($HeadersOnly) { return $headers }
if (!$OutputDirectory) {
    $target = if ($Architecture -eq 'x86' -and $LargeAddressAware) { 'x86laa' } else { $Architecture }
    $OutputDirectory = Join-Path $fixture "d3d8-v1$target"
}
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs -or $LASTEXITCODE) { throw 'Missing x86/x64 C++ toolchain.' }
$vcvars = if ($Architecture -eq 'x64') { 'vcvars64.bat' } else { 'vcvarsamd64_x86.bat' }
$saved = @{}
foreach ($name in 'PATH','INCLUDE','LIB','LIBPATH','WindowsSdkDir','WindowsSDKVersion','VCToolsInstallDir','TEMP','TMP','TMPDIR') {
    $saved[$name] = [Environment]::GetEnvironmentVariable($name)
}
$outcome = 'Failed'
$output = Initialize-TestOutput $OutputDirectory
try {
    $env:TEMP = $env:TMP = $env:TMPDIR = $output
    Initialize-TestBuild (Join-Path $vs "VC/Auxiliary/Build/$vcvars")
    $exe = Join-Path $output 'source_app.exe'
    $obj = Join-Path $output 'source_app.obj'
    Register-TestCompilerOutput $output $obj $exe
    $laa = if ($Architecture -eq 'x86' -and !$LargeAddressAware) { '/LARGEADDRESSAWARE:NO' } else { '/LARGEADDRESSAWARE' }
    $arguments = @(
        '/nologo','/std:c++20','/EHsc','/W4','/WX','/utf-8','/O2','/MT','/DNOMINMAX','/DWIN32_LEAN_AND_MEAN',
        "/external:I$headers", '/external:W0', (Join-Path $PSScriptRoot 'legacy_d3d8.cpp'), "/Fo$obj", "/Fe$exe",
        '/link','/INCREMENTAL:NO',$laa,'user32.lib','gdi32.lib'
    )
    & cl.exe @arguments | Out-Host
    if ($LASTEXITCODE) { throw "D3D8 fixture compilation failed for $Architecture." }
    $outcome = 'Passed'
    $exe
} finally {
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
    Complete-TestOutput $output -Outcome $outcome
}
