# CPU-only. Point SourceDirectory at a read-only extracted ReShade 6.9.1 or bridge HDR v2 stage.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$SourceDirectory)

$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
. (Join-Path $repo 'tests/test-support.ps1')
$origin = (Resolve-Path -LiteralPath $SourceDirectory).Path
$revision = (Get-Content -LiteralPath (Join-Path $repo 'host/reshade-build.lock.json') -Raw | ConvertFrom-Json).source.revision
$adapt = Join-Path $repo 'tools/reshade-package/apply-bridge-fullscreen.ps1'
$output = Initialize-TestOutput (Join-Path $repo "tmp/cross-api/fs/$([guid]::NewGuid().ToString('N'))")
$run = Join-Path $output "runs/$([datetime]::UtcNow.ToString('yyyyMMdd-HHmmss-fff'))"
$stage = Join-Path $run 'source/source'
$inputs = @('dxgi/dxgi.cpp', 'dxgi/dxgi_swapchain.cpp', 'dxgi/dxgi_swapchain.hpp',
    'd3d9/d3d9.cpp', 'd3d9/d3d9_device.cpp', 'd3d9/d3d9_swapchain.cpp', 'd3d9/d3d9_swapchain.hpp')
$outcome = 'Failed'
$saved = @{}
foreach ($name in 'PATH','INCLUDE','LIB','LIBPATH','WindowsSdkDir','WindowsSDKVersion','VCToolsInstallDir','TEMP','TMP','TMPDIR') {
    $saved[$name] = [Environment]::GetEnvironmentVariable($name)
}
try {
    $pristine = (Get-FileHash -LiteralPath (Join-Path $origin 'source/dxgi/dxgi_swapchain.cpp')).Hash -ceq 'B19C22715595B2F6063CFC78785441B1F94C1FFBFB16DF2EF81A00ED3247973E'
    $writable = @($inputs | ForEach-Object { "source/$_" })
    if ($pristine) { $writable += @('source/vulkan/vulkan.cpp', 'deps/glad.vcxproj') }
    foreach ($name in $writable) {
        $path = Join-Path $run "source/$name"
        [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($path))
        Register-TestDisposable $output $path 'writable-test-input'
        [IO.File]::WriteAllBytes($path, [IO.File]::ReadAllBytes((Join-Path $origin $name)))
    }
    Register-TestDisposable $output (Join-Path $stage 'nexus_virtual_fullscreen.hpp') 'writable-test-input'
    $blocked = $false
    try { & $adapt -RunDirectory $run -Revision 'wrong' } catch { $blocked = $true }
    if (!$blocked) { throw 'Wrong revision accepted.' }
    if ($pristine) {
        $blocked = $false
        try { & $adapt -RunDirectory $run -Revision $revision } catch { $blocked = $true }
        if (!$blocked) { throw 'Missing prerequisite HDR adaptation accepted.' }
        $hdr = & (Join-Path $repo 'tools/reshade-package/apply-bridge-hdr.ps1') -RunDirectory $run -Revision $revision
        $hdr | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $output 'hdr.json')
    }
    $patch = & $adapt -RunDirectory $run -Revision $revision
    $patch | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $output 'patch.json')
    if ($patch.rule -cne 'bridge-fullscreen/3' -or $patch.files.Count -ne 8) { throw 'Bad patch receipt.' }
    foreach ($entry in $patch.files) {
        if ((Get-FileHash -LiteralPath (Join-Path $run "source/$($entry.file)")).Hash -cne $entry.afterSha256) { throw 'Invalid resulting hash.' }
        if (!$entry.beforeSha256) { continue }
        $before = (Get-FileHash -LiteralPath (Join-Path $origin $entry.file)).Hash
        if ($pristine -and $entry.file -eq $hdr.file) {
            if ($before -cne $hdr.beforeSha256) { throw 'Changed HDR origin.' }
            $before = $hdr.afterSha256
        }
        if ($before -cne $entry.beforeSha256) { throw 'Changed origin.' }
    }
    $blocked = $false
    try { & $adapt -RunDirectory $run -Revision $revision } catch { $blocked = $true }
    if (!$blocked) { throw 'Duplicate adaptation accepted.' }
    Write-Output 'PASS pinned stage, duplicate and stale revision rejection.'
    # Compile the transformed methods against CPU doubles without linking any graphics runtime.
    $mock = Join-Path $stage 'fullscreen_methods.inc'
    Register-TestDisposable $output $mock 'writable-test-input'
    $dxgi = [IO.File]::ReadAllText((Join-Path $stage 'dxgi/dxgi.cpp'))
    $exports = [regex]::Match($dxgi, '(?ms)^#ifdef _M_IX86\n#pragma comment\(linker, "/EXPORT:ReShadeNexusVirtualFullscreenV1=.*?^#undef NR_FULLSCREEN_API')
    if (!$exports.Success) { throw 'Missing x86 export table.' }
    $methods = @($exports.Value)
    foreach ($api in 'dxgi','d3d9') {
        $source = [IO.File]::ReadAllText((Join-Path $stage "$api/$($api)_swapchain.cpp"))
        $class = if ($api -eq 'dxgi') { 'DXGISwapChain' } else { 'Direct3DSwapChain9' }
        $functions = if ($api -eq 'dxgi') {
            'nexus_confirm_creation','nexus_finish_present','Present','Present1','GetFullscreenState','SetFullscreenState','GetFullscreenDesc','GetDesc','ResizeTarget'
        } else {
            'nexus_confirm_creation','GetPresentParameters','GetDisplayMode','GetDisplayModeEx'
        }
        foreach ($fn in $functions) {
            $matches = [regex]::Matches($source, "(?ms)^(?:HRESULT STDMETHODCALLTYPE|void) $($class)::$fn\(.*?^\}")
            if ($matches.Count -ne 1) { throw "Missing staged method $fn." }
            $methods += $matches[0].Value
        }
    }
    [IO.File]::WriteAllLines($mock, $methods)
    $vswhere = Join-Path ([Environment]::GetEnvironmentVariable('ProgramFiles(x86)')) 'Microsoft Visual Studio/Installer/vswhere.exe'
    $vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    foreach ($arch in 'x86','x64') {
        foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
        $env:TEMP = $env:TMP = $env:TMPDIR = $output
        $vcvars = if ($arch -eq 'x64') { 'vcvars64.bat' } else { 'vcvarsamd64_x86.bat' }
        Initialize-TestBuild (Join-Path $vs "VC/Auxiliary/Build/$vcvars")
        $includes = @("/I$stage", "/I$stage/dxgi", "/I$stage/d3d9", "/I$origin/source/dxgi", "/I$origin/source/d3d9",
            "/I$origin/source", "/I$origin/res", "/I$origin/include", "/I$origin/deps/d3d12/include",
            "/I$origin/deps/d3d12/include/directx", "/I$origin/deps/imgui")
        $obj = Join-Path $output "mock-$arch.obj"
        $exe = Join-Path $output "mock-$arch.exe"
        Register-TestCompilerOutput $output $obj $exe
        Register-TestDisposable $output $exe 'fixture'
        Register-TestFixtureExecutable $output $exe
        & cl.exe /nologo /std:c++17 /utf-8 /EHsc /W3 "/I$stage" /MT /O2 (Join-Path $PSScriptRoot 'reshade_fullscreen.cpp') "/Fo$obj" "/Fe$exe" /link /INCREMENTAL:NO
        if ($LASTEXITCODE) { throw "Mock compilation failed for $arch." }
        & $exe
        if ($LASTEXITCODE) { throw "Mock runtime failed for $arch." }
        Write-Output "PASS staged proxy logic and exported WinAPI names $arch"
        foreach ($name in $inputs -like '*.cpp') {
            $obj = Join-Path $output "$arch-$([IO.Path]::GetFileNameWithoutExtension($name)).obj"
            Register-TestCompilerOutput $output $obj
            & cl.exe /nologo /std:c++17 /utf-8 /EHsc /W3 @includes /DUNICODE /D_UNICODE /DRESHADE_ADDON=2 /DRESHADE_GUI /DRESHADE_API_LIBRARY_EXPORT /D_SILENCE_ALL_CXX17_DEPRECATION_WARNINGS /MT /DNDEBUG /c (Join-Path $stage $name) "/Fo$obj" |
                Tee-Object -FilePath (Join-Path $output "$arch.log") -Append
            if ($LASTEXITCODE) { throw "Staged compilation failed for $name $arch." }
        }
        Write-Output "PASS staged Direct3D $arch"
    }
    $outcome = 'Passed'
} finally {
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
    Complete-TestOutput $output -Outcome $outcome
    Write-Output $output
}
