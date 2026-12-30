[CmdletBinding()]
param(
    [string]$OutputDirectory = (Join-Path $PSScriptRoot "../../tmp/cross-api/wgl_host/$([guid]::NewGuid().ToString('N'))"),
    [switch]$DevControl,
    [switch]$NativeBootstrap
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '../test-support.ps1')
$vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs -or $LASTEXITCODE) { throw 'Missing x86/x64 C++ toolchain.' }
$saved = @{}
foreach ($name in 'PATH','INCLUDE','LIB','LIBPATH','WindowsSdkDir','WindowsSDKVersion','VCToolsInstallDir','TEMP','TMP','TMPDIR') {
    $saved[$name] = [Environment]::GetEnvironmentVariable($name)
}
$outcome = 'Failed'
$bootstrapFailures = @()
$output = Initialize-TestOutput $OutputDirectory
try {
    # Compile only the standalone DLLs under the test owner. No host, Detours
    # or daily build tree is needed for this ABI and import-boundary fixture.
    $target = Join-Path $output 'Release/bridge'
    foreach ($arch in 'x86','x64') {
        foreach ($file in 'wgl.def','wgl_exports.inc','wgl.obj','wgl.lib','wgl.exp','wgl.res') {
            Register-TestDisposable $output (Join-Path $output "bridge/Release/wgl-$arch/$file") 'compiler-intermediate'
        }
        $name = if ($arch -eq 'x86') { 'nexus-wgl32.dll' } else { 'nexus-wgl64.dll' }
        Register-TestDisposable $output (Join-Path $target $name) 'fixture'
    }
    $files = @(& (Join-Path $PSScriptRoot '../../tools/build-bridge-wgl.ps1') -BuildDirectory $output -DevControl:$DevControl -AsFiles)
    if ($files.Count -ne 2 -or (Test-Path -LiteralPath (Join-Path $target 'wgl-build.json'))) {
        throw 'Bridge registration must return exactly two component records.'
    }
    $files | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $output 'components.json') -Encoding utf8
    foreach ($arch in 'x86','x64') {
        foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
        $env:TEMP = $env:TMP = $env:TMPDIR = $output
        $vcvars = if ($arch -eq 'x64') { 'vcvars64.bat' } else { 'vcvarsamd64_x86.bat' }
        Initialize-TestBuild (Join-Path $vs "VC/Auxiliary/Build/$vcvars")
        $name = if ($arch -eq 'x86') { 'nexus-wgl32.dll' } else { 'nexus-wgl64.dll' }
        $module = Join-Path $target $name
        $hash = (Get-FileHash -LiteralPath $module).Hash
        if (@($files | Where-Object { $_.name -ceq $name -and $_.sha256 -ceq $hash }).Count -ne 1) {
            throw "Incorrect WGL component record for $name."
        }
        $exports = @(& dumpbin.exe /nologo /exports $module | Where-Object { $_ -match '^\s*\d+\s+\w+\s+\w+\s+((?:gl|wgl|NexusWgl)[A-Z]\w+)' } | ForEach-Object { $Matches[1] })
        if ($LASTEXITCODE -or $exports.Count -ne 363 -or @($exports | Sort-Object -Unique -CaseSensitive).Count -ne 363 -or
            $exports -cnotcontains 'NexusWglExclusiveV1') {
            throw "Missing GL/WGL exports for $arch."
        }
        $dependencies = & dumpbin.exe /nologo /dependents $module
        if ($LASTEXITCODE -or ($dependencies -match '^\s*(?:opengl32|dxgi|d3d\d+|vulkan-1|nvngx.*)\.dll')) { throw "Early graphics import for $arch." }
        $dependencies | Set-Content -LiteralPath (Join-Path $output "$arch-imports.txt")
        $exe = Join-Path $target "wgl_host-$arch.exe"
        $obj = Join-Path $output "wgl_host-$arch.obj"
        Register-TestCompilerOutput $output $obj $exe
        Register-TestDisposable $output $exe 'fixture'
        Register-TestFixtureExecutable $output $exe
        $flags = @('/nologo','/std:c++20','/EHsc','/permissive-','/W4','/WX','/utf-8','/O2','/MT','/DNDEBUG',
            '/Zc:__cplusplus','/DUNICODE','/D_UNICODE','/DNOMINMAX','/DWIN32_LEAN_AND_MEAN')
        if ($DevControl) { $flags += '/DNR_NEXUS_DEV_CONTROL' }
        $stub = Join-Path $output "$arch/opengl32.dll"
        $stubObj = Join-Path $output "$arch/opengl32.obj"
        $stubDef = Join-Path $output "$arch/opengl32.def"
        $abi = Join-Path $output "bridge/Release/wgl-$arch"
        [void][IO.Directory]::CreateDirectory((Split-Path -Parent $stub))
        Register-TestCompilerOutput $output $stubObj $stub
        Register-TestDisposable $output $stub 'fixture'
        Register-TestDisposable $output $stubDef 'fixture'
        Get-Content -LiteralPath (Join-Path $abi 'wgl.def') | Where-Object { $_ -cmatch '^EXPORTS|^  gl[A-Z]' } |
            Set-Content -LiteralPath $stubDef -Encoding ascii
        & cl.exe @flags /DNR_TEST_WGL_MODULE "/I$abi" (Join-Path $PSScriptRoot 'wgl_host.cpp') "/Fo$stubObj" "/Fe$stub" /link /DLL /INCREMENTAL:NO "/DEF:$stubDef"
        if ($LASTEXITCODE) { throw "WGL host fixture failed to compile for $arch." }
        & cl.exe @flags (Join-Path $PSScriptRoot 'wgl_host.cpp') "/Fo$obj" "/Fe$exe" /link /INCREMENTAL:NO gdi32.lib user32.lib
        if ($LASTEXITCODE) { throw "WGL ABI fixture failed to compile for $arch." }
        & $exe $module $stub | Tee-Object -FilePath (Join-Path $output "$arch.log")
        if ($LASTEXITCODE) { throw "WGL ABI fixture failed for $arch." }
        if ($NativeBootstrap) {
            $probe = "$arch-native-bootstrap"
            $bits = if ($arch -eq 'x86') { 32 } else { 64 }
            try {
                # Run outside the stub process and keep both architectures'
                # evidence even when one driver or proxy rejects the request.
                $lines = @(Invoke-TestProcess -Executable $exe -Directory $output -Name $probe -DeferFailureCleanup `
                    -Arguments @('--native-bootstrap', ('"' + $module + '"')))
                if ($lines -cnotcontains "PASS NATIVE_GPU WGL bootstrap bits=$bits") {
                    throw "Missing WGL bootstrap receipt for $arch."
                }
                $lines
            } catch {
                $bootstrapFailures += "$arch $($_.Exception.Message)"
                foreach ($log in "$probe.stdout.log","$probe.stderr.log") {
                    $path = Join-Path $output $log
                    if (Test-Path -LiteralPath $path -PathType Leaf) { Get-Content -LiteralPath $path }
                }
            }
        }
    }
    if ($bootstrapFailures.Count) { throw "WGL native bootstrap failed in $output. $($bootstrapFailures -join ', ')" }
    $outcome = 'Passed'
} finally {
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
    Complete-TestOutput $output -Outcome $outcome
}
