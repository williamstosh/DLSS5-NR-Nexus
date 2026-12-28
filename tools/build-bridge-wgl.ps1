[CmdletBinding()]
param(
    [string]$BuildDirectory,
    [ValidateSet('Debug', 'Release', 'RelWithDebInfo')][string]$Configuration = 'Release',
    [switch]$DevControl,
    [switch]$AsFiles
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $PSScriptRoot 'project-paths.ps1')
$build = Resolve-NexusBuildDirectory -Root $root -Path $BuildDirectory -DevControl:$DevControl
$target = Resolve-NexusProjectPath $root (Join-Path $build "$Configuration/bridge")
$source = Join-Path $root 'bridge/wgl_host'
$info = & (Join-Path $PSScriptRoot 'check-version.ps1')
$tuple = $info.NumericFileVersion.Replace('.', ',')
$vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs -or $LASTEXITCODE) { throw 'MSVC x86/x64 C++ tools are required for the WGL proxy.' }

# Generate callable stubs from the public ABI of the installed Windows SDK.
# Every generated function is type-checked against its SDK declaration.
function New-WglExports([string]$Directory, [string]$Arch) {
    $um = Join-Path $env:WindowsSdkDir "Include/$env:WindowsSDKVersion/um"
    $gl = Get-Content -Raw -LiteralPath (Join-Path $um 'gl/gl.h')
    $gdi = Get-Content -Raw -LiteralPath (Join-Path $um 'wingdi.h')
    $prototypes = [ordered]@{}
    foreach ($line in [regex]::Matches($gl, '(?m)^WINGDIAPI (.+?) APIENTRY (gl[A-Z]\w+) \(([\w, *]+)\);')) {
        $types = @()
        if ($line.Groups[3].Value -ne 'void') {
            $types = @($line.Groups[3].Value.Split(',') | ForEach-Object { ($_ -replace '\w+$','').Trim() })
        }
        $prototypes.Add($line.Groups[2].Value, @($line.Groups[1].Value) + $types)
    }
    if ($prototypes.Count -ne 336) { throw 'Unexpected Windows SDK GL 1.1 ABI.' }
    foreach ($line in [regex]::Matches($gdi, '(?m)^WINGDIAPI\s+(\w+)\s+WINAPI\s+(wgl[A-Z]\w+)\(([\w, *\r\n]+)\);')) {
        $types = @()
        if ($line.Groups[3].Value -ne 'VOID') {
            $types = @($line.Groups[3].Value.Split(',') | ForEach-Object { $_.Trim() })
        }
        $prototypes.Add($line.Groups[2].Value, @($line.Groups[1].Value) + $types)
    }
    $prototypes.Add('wglChoosePixelFormat', @('int','HDC','const PIXELFORMATDESCRIPTOR*'))
    $prototypes.Add('wglDescribePixelFormat', @('int','HDC','int','UINT','LPPIXELFORMATDESCRIPTOR'))
    $prototypes.Add('wglGetPixelFormat', @('int','HDC'))
    $prototypes.Add('wglSetPixelFormat', @('BOOL','HDC','int','const PIXELFORMATDESCRIPTOR*'))
    $prototypes.Add('wglSwapBuffers', @('BOOL','HDC'))
    if ($prototypes.Count -ne 360) { throw 'Unexpected Windows SDK WGL ABI.' }
    $exports = [Collections.Generic.List[string]]::new()
    $exports.Add('EXPORTS')
    $wrappers = foreach ($name in $prototypes.Keys) {
        $result, $arguments = $prototypes[$name]
        $parameters = @()
        $invoke = 'target'
        $bytes = 0
        foreach ($type in $arguments) {
            $variable = 'p' + $parameters.Count
            $parameters += "$type $variable"
            $invoke += ", $variable"
            $bytes += if ($type -in 'GLdouble','GLclampd') { 8 } else { 4 }
        }
        $entry = "Proxy_$name"
        if ($Arch -eq 'x86') { $exports.Add("  $name=_$entry@$bytes") }
        else { $exports.Add("  $name=$entry") }
        $declaration = 'extern "C" ' + $result + ' WINAPI ' + $entry + '(' + ($parameters -join ', ') + ')'
        $signature = if ($name -in 'wglChoosePixelFormat','wglDescribePixelFormat','wglGetPixelFormat','wglSetPixelFormat','wglSwapBuffers') {
            $name.Substring(3)
        } else { $name }
        $declaration + ';'
        'static_assert(std::is_same_v<decltype(&' + $entry + '), decltype(&' + $signature + ')>);'
        if ($name -notin 'wglChoosePixelFormat','wglGetProcAddress','wglSwapBuffers') {
            $declaration + ' {'
            '  static const auto target = Resolve<decltype(&' + $entry + ')>("' + $name + '");'
            '  return Forward(' + $invoke + ');'
            '}'
        }
    }
    if ($Arch -eq 'x86') {
        $exports.Add('  NexusWglControlV1=_NexusWglControlV1@12')
        $exports.Add('  NexusWglDelegateV1=_NexusWglDelegateV1@8')
        $exports.Add('  NexusWglExclusiveV1=_NexusWglExclusiveV1@4')
    } else {
        $exports.Add('  NexusWglControlV1')
        $exports.Add('  NexusWglDelegateV1')
        $exports.Add('  NexusWglExclusiveV1')
    }
    $exports | Set-Content -LiteralPath (Join-Path $Directory 'wgl.def') -Encoding ascii
    $wrappers | Set-Content -LiteralPath (Join-Path $Directory 'wgl_exports.inc') -Encoding ascii
}

[void][IO.Directory]::CreateDirectory($target)
$files = @()
foreach ($arch in 'x86','x64') {
    $intermediate = Resolve-NexusProjectPath $root (Join-Path $build "bridge/$Configuration/wgl-$arch")
    [void][IO.Directory]::CreateDirectory($intermediate)
    $vcvars = Join-Path $vs 'VC/Auxiliary/Build/vcvarsall.bat'
    $toolArch = if ($arch -eq 'x86') { 'amd64_x86' } else { 'amd64' }
    $environment = & $env:ComSpec /d /s /c "call ""$vcvars"" $toolArch 10.0.26100.0 >nul && set"
    if ($LASTEXITCODE) { throw "MSVC environment unavailable for $arch." }
    $saved = @{}
    try {
        foreach ($line in $environment) {
            if ($line -match '^(PATH|LIB|LIBPATH|INCLUDE|VCToolsInstallDir|WindowsSdkDir|WindowsSDKVersion)=(.*)$') {
                $name = $Matches[1]
                $saved[$name] = [Environment]::GetEnvironmentVariable($name)
                [Environment]::SetEnvironmentVariable($name, $Matches[2], 'Process')
            }
        }
        foreach ($name in 'TEMP','TMP','TMPDIR') {
            $saved[$name] = [Environment]::GetEnvironmentVariable($name)
            [Environment]::SetEnvironmentVariable($name, $intermediate, 'Process')
        }
        New-WglExports $intermediate $arch
        $file = if ($arch -eq 'x86') { 'nexus-wgl32.dll' } else { 'nexus-wgl64.dll' }
        $base = Join-Path $intermediate 'wgl'
        $path = Resolve-NexusProjectPath $root (Join-Path $target $file)
        $resource = @('/nologo', "/dVER_FILEVERSION=$tuple", "/fo$base.res")
        if ($arch -eq 'x64') { $resource += '/d_WIN64' }
        if ($Configuration -eq 'Debug') { $resource += '/dRENODX_DLSS5_DEBUG' }
        & rc.exe @resource (Join-Path $source 'version.rc') | Out-Host
        if ($LASTEXITCODE) { throw "Version resource failed for $file." }
        $compile = @('/nologo','/std:c++20','/utf-8','/EHsc','/permissive-','/W4','/WX','/external:W0',
                     '/DUNICODE','/D_UNICODE','/DNOMINMAX','/DWIN32_LEAN_AND_MEAN','/Zc:__cplusplus',
                     "/I$intermediate", "/Fo$base.obj", "/Fe$path")
        if ($Configuration -eq 'Debug') { $compile += @('/Od','/MTd','/DRENODX_DLSS5_DEBUG') }
        else { $compile += @('/O2','/MT','/DNDEBUG') }
        if ($DevControl) { $compile += '/DNR_NEXUS_DEV_CONTROL' }
        $link = @('/DLL','/INCREMENTAL:NO','/OPT:REF','/OPT:ICF',"/IMPLIB:$base.lib",
                  "/DEF:$base.def","$base.res",'user32.lib','gdi32.lib')
        if ($Configuration -ne 'Release') {
            $compile += '/Z7'
            $link += @('/DEBUG',"/PDB:$base.pdb")
        }
        & cl.exe @compile (Join-Path $source 'proxy.cpp') /link @link | Out-Host
        if ($LASTEXITCODE) { throw "WGL build failed for $file." }
        $identity = [Diagnostics.FileVersionInfo]::GetVersionInfo($path)
        if ($identity.OriginalFilename -cne $file -or $identity.ProductVersion -cne $info.Version) {
            throw "WGL PE identity mismatch for $file."
        }
        $files += [ordered]@{ name=$file; sha256=(Get-FileHash -LiteralPath $path).Hash }
    } finally {
        foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
    }
}
if ($AsFiles) { return $files }
[ordered]@{
    schema='nr-nexus-wgl-build/1'; version=$info.Version; configuration=$Configuration
    devControl=[bool]$DevControl; files=$files
} | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $target 'wgl-build.json') -Encoding utf8NoBOM
Write-Host "WGL source companion built in $target"
