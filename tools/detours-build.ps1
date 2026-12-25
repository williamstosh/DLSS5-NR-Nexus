# Detours' host CMake target tracks only detours.cpp, not the complete input
# graph. Establish its shared library and headers before configuring CMake.
function Invoke-NexusDetoursBuild {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory)][string]$Root,
        [Parameter(Mandatory)][string]$SourceDirectory,
        [Parameter(Mandatory)][string]$VcVarsAll
    )

    . (Join-Path $PSScriptRoot 'project-paths.ps1')
    $source = Resolve-NexusProjectPath -Root $Root -Path $SourceDirectory
    $detours = Split-Path -Parent $source
    $receiptPath = Resolve-NexusProjectPath -Root $Root -Path (Join-Path $source 'obj.X64/nexus-build.json')
    $outputPaths = @('lib.X64/detours.lib', 'lib.X64/detours.pdb', 'include/detours.h', 'include/detver.h') |
        ForEach-Object { Resolve-NexusProjectPath -Root $Root -Path (Join-Path $detours $_) }
    $temp = Resolve-NexusBuildTemp -Root $Root -Preferred $env:TMPDIR
    [void][IO.Directory]::CreateDirectory($temp)
    $oldTemp = @($env:TEMP, $env:TMP, $env:TMPDIR)
    try {
        $env:TEMP = $env:TMP = $env:TMPDIR = $temp
        $vcArgs = 'amd64 10.0.26100.0 -vcvars_ver=14.44'
        $environment = [Collections.Generic.Dictionary[string,string]]::new([StringComparer]::OrdinalIgnoreCase)
        $settings = & $env:ComSpec /d /c "call `"$VcVarsAll`" $vcArgs >nul && set"
        if ($LASTEXITCODE -ne 0) { throw "Detours toolchain initialization failed: $LASTEXITCODE" }
        foreach ($setting in $settings) {
            if ($setting -match '^([^=]+)=(.*)$') { $environment[$Matches[1]] = $Matches[2] }
        }
        if ($environment['VSCMD_ARG_TGT_ARCH'] -ne 'x64' -or $environment['DETOURS_CONFIG']) {
            throw 'Detours requires the pinned x64 release library configuration.'
        }

        function Get-DetoursFileIdentity([string[]]$Paths) {
            @(foreach ($file in ($Paths | Sort-Object -Unique)) {
                [pscustomobject]@{ path = $file; sha256 = (Get-FileHash -LiteralPath $file -Algorithm SHA256 -ErrorAction Stop).Hash }
            })
        }
        function Resolve-DetoursTool([string]$Name) {
            foreach ($directory in @($source) + ($environment['PATH'] -split ';')) {
                if (-not $directory) { continue }
                $file = Join-Path $directory.Trim('"') $Name
                if (Test-Path -LiteralPath $file -PathType Leaf) { return (Get-Item -LiteralPath $file).FullName }
            }
            throw "Detours tool not found: $Name"
        }
        $nmake = Resolve-DetoursTool 'nmake.exe'
        $compiler = Resolve-DetoursTool 'cl.exe'
        $compilerDirectory = Split-Path -Parent $compiler
        $toolFiles = @($VcVarsAll, $nmake, $compiler, (Resolve-DetoursTool 'link.exe'))
        $toolFiles += @('c1xx.dll', 'c2.dll', 'mspdbcore.dll', 'mspdbsrv.exe') | ForEach-Object { Join-Path $compilerDirectory $_ }
        $sourceFiles = @(Get-ChildItem -LiteralPath $source -File | Where-Object {
            $_.Name -ieq 'Makefile' -or $_.Extension -in @('.cpp', '.c', '.h', '.hpp', '.inl', '.inc', '.mak')
        } | ForEach-Object FullName) + @(Join-Path $detours 'system.mak')
        $options = [ordered]@{}
        foreach ($name in ($environment.Keys | Sort-Object)) {
            if ($name -match '^(DETOURS_.*|VSCMD_ARG_.*|VCTools.*|WindowsSDK.*|UniversalCRTSdkDir|UCRTVersion|INCLUDE|LIB|LIBPATH|CL|_CL_|LINK|_LINK_|CC|CFLAGS|LIBFLAGS|MAKEFLAGS|NMAKE|ARCH|PROCESSOR_ARCHITECTURE|PROCESSOR_ARCHITEW6432)$') {
                $options[$name] = $environment[$name]
            }
        }
        $identity = [ordered]@{
            schema = 1
            vcvars = $vcArgs
            arguments = @('/nologo', '/A', 'ARCH=X64')
            tools = @(Get-DetoursFileIdentity $toolFiles)
            inputs = @(Get-DetoursFileIdentity $sourceFiles)
            options = $options
        } | ConvertTo-Json -Depth 6 -Compress

        $reason = 'missing build receipt'
        if (Test-Path -LiteralPath $receiptPath -PathType Leaf) {
            try {
                $receipt = Get-Content -LiteralPath $receiptPath -Raw | ConvertFrom-Json
                if ($receipt.identity -cne $identity) { $reason = 'changed source, build parameters or toolchain' }
                elseif (-not $receipt.dependencies) { $reason = 'missing compiler dependency records' }
                elseif ((ConvertTo-Json @(Get-DetoursFileIdentity $outputPaths) -Compress) -cne (ConvertTo-Json @($receipt.outputs) -Compress)) {
                    $reason = 'changed generated library, PDB or headers'
                } elseif ((ConvertTo-Json @(Get-DetoursFileIdentity @($receipt.dependencies.path)) -Compress) -cne (ConvertTo-Json @($receipt.dependencies) -Compress)) {
                    $reason = 'changed compiler dependency'
                } else {
                    # A timestamp-only edit must not cause the host's separate
                    # CMake nmake rule to replace an otherwise verified archive.
                    $library = Get-Item -LiteralPath $outputPaths[0]
                    $cmakeInput = Get-Item -LiteralPath (Join-Path $source 'detours.cpp')
                    if ($library.LastWriteTimeUtc -lt $cmakeInput.LastWriteTimeUtc) {
                        $library.LastWriteTimeUtc = $cmakeInput.LastWriteTimeUtc
                    }
                    Write-Host 'Detours: reused verified library and generated headers.'
                    return [pscustomobject]@{ Rebuilt = $false; Reason = 'verified'; LibrarySha256 = $receipt.outputs.Where({ $_.path -eq $outputPaths[0] })[0].sha256 }
                }
            } catch { $reason = 'missing or invalid recorded input/output' }
        }

        Write-Host "Detours: rebuilding ($reason)."
        if (Test-Path -LiteralPath $receiptPath) { Remove-Item -LiteralPath $receiptPath }
        # MSVC provides the actual transitive include graph. Keep only its file
        # identities after a successful compilation, not a copy of the SDK.
        $dependencyDirectory = Resolve-NexusProjectPath -Root $Root -Path (Join-Path $temp ('detours-dependencies-' + [guid]::NewGuid().ToString('N')))
        [void][IO.Directory]::CreateDirectory($dependencyDirectory)
        $environment['CL'] = ($environment['CL'] + ' /sourceDependencies "' + $dependencyDirectory + '"').Trim()
        # A forced rebuild owns the shared compiler PDB as well as the archive.
        if (Test-Path -LiteralPath $outputPaths[1]) { Remove-Item -LiteralPath $outputPaths[1] }
        $start = [Diagnostics.ProcessStartInfo]::new($nmake)
        $start.UseShellExecute = $false
        $start.WorkingDirectory = $source
        foreach ($argument in @('/nologo', '/A', 'ARCH=X64')) { $start.ArgumentList.Add($argument) }
        $start.Environment.Clear()
        foreach ($entry in $environment.GetEnumerator()) { $start.Environment[$entry.Key] = $entry.Value }
        $process = [Diagnostics.Process]::Start($start)
        try { $process.WaitForExit(); $exitCode = $process.ExitCode } finally { $process.Dispose() }
        if ($exitCode -ne 0) { throw "Pinned Detours rebuild failed: $exitCode" }
        $dependencyRecords = @(Get-ChildItem -LiteralPath $dependencyDirectory -File -Filter '*.json' | ForEach-Object {
            (Get-Content -LiteralPath $_.FullName -Raw | ConvertFrom-Json).Data
        })
        $compiledSources = @($dependencyRecords.Source | Sort-Object -Unique)
        $expectedSources = @(Get-ChildItem -LiteralPath $source -File -Filter '*.cpp' | Where-Object Name -ne 'uimports.cpp' | ForEach-Object FullName | Sort-Object)
        if (Compare-Object $expectedSources $compiledSources) { throw 'Missing MSVC dependency records for Detours compilation.' }
        $dependencies = @(Get-DetoursFileIdentity @($dependencyRecords.Includes | Sort-Object -Unique))
        if (-not $dependencies) { throw 'MSVC did not report Detours header dependencies.' }
        $outputs = @(Get-DetoursFileIdentity $outputPaths)
        foreach ($header in @('detours.h', 'detver.h')) {
            if ((Get-FileHash -LiteralPath (Join-Path $source $header)).Hash -cne (Get-FileHash -LiteralPath (Join-Path $detours "include/$header")).Hash) {
                throw "Detours generated header differs from its source: $header"
            }
        }
        [IO.File]::WriteAllText($receiptPath, ([ordered]@{ identity = $identity; dependencies = $dependencies; outputs = $outputs } | ConvertTo-Json -Depth 6))
        Get-ChildItem -LiteralPath $dependencyDirectory -File -Filter '*.json' | Remove-Item
        Remove-Item -LiteralPath $dependencyDirectory
        return [pscustomobject]@{ Rebuilt = $true; Reason = $reason; LibrarySha256 = $outputs.Where({ $_.path -eq $outputPaths[0] })[0].sha256 }
    } finally {
        $env:TEMP, $env:TMP, $env:TMPDIR = $oldTemp
    }
}
