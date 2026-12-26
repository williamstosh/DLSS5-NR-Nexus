# 仅供本地回归入口使用；不安装插件、不启动游戏。
function Initialize-TestBuild {
    param([string]$VcVars64)
    # Child suites share this process. Re-running vcvars without its private
    # markers appends the same paths and can exceed cmd.exe's 8191-char limit.
    if (-not $VcVars64 -and $env:VCToolsInstallDir -match '[\\/]14\.44\.' -and
        ([string]$env:WindowsSDKVersion).TrimEnd('\') -eq '10.0.26100.0' -and $env:INCLUDE -and $env:LIB) {
        $taskCompiler = Get-Command cl.exe -CommandType Application -ErrorAction SilentlyContinue
        $taskExpectedCompiler = Join-Path $env:VCToolsInstallDir 'bin/Hostx64/x64/cl.exe'
        if ($taskCompiler -and $taskCompiler.Path.Equals($taskExpectedCompiler, [StringComparison]::OrdinalIgnoreCase)) {
            return
        }
    }
    if (-not $VcVars64) {
        $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
        $installation = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($LASTEXITCODE -ne 0 -or -not $installation) { throw 'MSVC discovery failed.' }
        $VcVars64 = Join-Path ($installation | Select-Object -First 1) 'VC/Auxiliary/Build/vcvars64.bat'
    }
    $names = @('PATH', 'INCLUDE', 'LIB', 'LIBPATH', 'WindowsSdkDir', 'WindowsSDKVersion', 'VCToolsInstallDir')
    $environment = & $env:ComSpec /d /v:on /c "call `"$VcVars64`" 10.0.26100.0 -vcvars_ver=14.44 >nul && for %V in ($($names -join ' ')) do @echo %V=!%V!"
    if ($LASTEXITCODE -ne 0) { throw 'MSVC 14.44 / Windows SDK 10.0.26100.0 required.' }
    foreach ($entry in $environment) {
        if ($entry -match '^([^=]+)=(.*)$' -and $matches[1] -in $names) {
            [Environment]::SetEnvironmentVariable($matches[1], $matches[2], 'Process')
        }
    }
    if ($env:VCToolsInstallDir -notmatch '[\\/]14\.44\.' -or $env:WindowsSDKVersion.TrimEnd('\') -ne '10.0.26100.0') {
        throw 'Unexpected compiler/SDK selected; require MSVC 14.44 and SDK 26100.'
    }
}

function Get-TestOutputBudget {
    if ([string]::IsNullOrWhiteSpace($env:NR_NEXUS_TEST_BUDGET_BYTES)) { return [long](10GB) }
    [long]$budget = 0
    if (-not [long]::TryParse($env:NR_NEXUS_TEST_BUDGET_BYTES, [Globalization.NumberStyles]::Integer,
            [Globalization.CultureInfo]::InvariantCulture, [ref]$budget) -or $budget -lt 0) {
        throw 'NR_NEXUS_TEST_BUDGET_BYTES must be a non-negative integer.'
    }
    return $budget
}

function Test-TestOutputOwnerActive {
    param([int]$OwnerPid, $State, [string]$Directory)
    if ($OwnerPid -eq $PID) { return $true }
    if ($OwnerPid -gt 0) {
        $owner = $null
        try { $owner = [Diagnostics.Process]::GetProcessById($OwnerPid) }
        catch [ArgumentException] {}
        if ($owner) {
            try { if (-not $owner.HasExited) { return $true } } finally { $owner.Dispose() }
        }
    }
    if ($State -and $State['fixtureExecutable'] -and $Directory) {
        $exe = [IO.Path]::GetFullPath((Join-Path $Directory ([string]$State['fixtureExecutable'])))
        if ($exe.StartsWith($Directory + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
            $name = [IO.Path]::GetFileNameWithoutExtension($exe)
            foreach ($child in (Get-Process -Name $name -ErrorAction SilentlyContinue)) {
                if ($child.Path -ieq $exe) { return $true }
            }
        }
    }
    return $false
}

function Register-TestFixtureExecutable {
    param([string]$Directory, [string]$Executable)
    $owned = [IO.Path]::GetFullPath($Directory)
    $exe = [IO.Path]::GetFullPath($Executable)
    $state = $global:NexusTestOutputs[$owned]
    Assert-TestArtifactPath $exe
    if (-not $state -or $state.status -ne 'Running' -or
        -not $exe.StartsWith($owned + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase) -or
        [IO.Path]::GetExtension($exe) -ine '.exe') { throw 'Fixture executable must belong to the active test output.' }
    if (Test-TestOutputOwnerActive 0 $state $owned) {
        throw 'Cannot replace the registered executable while a fixture still owns the test directory.'
    }
    $state['fixtureExecutable'] = [IO.Path]::GetRelativePath($owned, $exe)
    $state | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $owned 'artifact-lifecycle.json') -Encoding utf8
}

function Remove-TestRegisteredDisposables {
    param([string]$Directory, $State)
    $directoryPath = [IO.Path]::GetFullPath($Directory)
    $records = if (($State.PSObject.Properties.Name -contains 'disposables') -or
        ($State -is [Collections.IDictionary] -and $State.Contains('disposables'))) {
        @($State.disposables)
    } elseif (($State.PSObject.Properties.Name -contains 'intermediates') -or
        ($State -is [Collections.IDictionary] -and $State.Contains('intermediates'))) {
        @($State.intermediates | ForEach-Object { @{ path=[IO.Path]::GetRelativePath($directoryPath, $_); kind='compiler-intermediate' } })
    } else { @() }
    foreach ($record in $records) {
        if (@($State['retainedPaths'] | Where-Object { $_ -and ($record.path -eq $_ -or
            $record.path.Replace('\','/').StartsWith(([string]$_).Replace('\','/').TrimEnd('/') + '/', [StringComparison]::OrdinalIgnoreCase)) }).Count) { continue }
        $path = [IO.Path]::GetFullPath((Join-Path $directoryPath ([string]$record.path)))
        try {
            Assert-TestArtifactPath $path
            if (-not $path.StartsWith($directoryPath + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
                throw 'Disposable path escaped its owned output directory.'
            }
            if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { continue }
            $item = Get-Item -LiteralPath $path -Force
            Remove-TestRegisteredFile $directoryPath $State $item $record
            $State.cleanup += @{ path=[IO.Path]::GetRelativePath($directoryPath,$path); bytes=$(if ($record.kind -eq 'read-only-input-link') { 0 } else { $item.Length }); kind=$record.kind }
        } catch {
            $State.cleanupErrors += @{ path=$path; error=$_.Exception.Message }
            Write-Warning "Intermediate cleanup stopped: $path : $($_.Exception.Message)"
        }
    }
    $remaining = @($records | Where-Object {
        $candidate = Join-Path $directoryPath ([string]$_.path)
        Test-Path -LiteralPath $candidate -PathType Leaf
    })
    if ($State -is [Collections.IDictionary]) { $State['disposables'] = $remaining }
    else { $State.disposables = $remaining }
}

function Compress-TestOutput {
    param([string]$Directory, [Collections.IDictionary]$State)
    # Compact an owned run, keeping evidence and reusable inputs at their original
    # paths. This is deliberately independent of the disposable-file inventory.
    Assert-TestArtifactPath $Directory
    if ($State['keepRawArtifacts'] -or $State['artifactKind'] -eq 'protected-game-capture' -or
        (Test-Path -LiteralPath (Join-Path $Directory 'build-manifest.json'))) { return }
    $items = @(Get-ChildItem -LiteralPath $Directory -Recurse -Force -ErrorAction Stop)
    foreach ($item in $items) { Assert-TestArtifactPath $item.FullName }
    if (-not $State.Contains('disposables')) { $State['disposables'] = @() }
    $captureRoots = @($items | Where-Object { $_.Name -eq 'captures.json' } | ForEach-Object { $_.DirectoryName })
    $keep = @($State['retainedPaths'])
    foreach ($marker in @($items | Where-Object { $_.Name -eq 'artifact-lifecycle.json' })) {
        $nested = Get-Content -LiteralPath $marker.FullName -Raw | ConvertFrom-Json -AsHashtable
        if ($nested.schema -ne 'nr-nexus-test-output/1' -or $nested['keepRawArtifacts'] -or
            $nested['artifactKind'] -eq 'protected-game-capture' -or (Test-TestOutputOwnerActive ([int]$nested.ownerPid) $nested $marker.DirectoryName)) { return }
        foreach ($record in @($nested['disposables'])) {
            if ($record.path -and $record.kind -eq 'read-only-input-link') {
                $keep += [IO.Path]::GetRelativePath($Directory, (Join-Path $marker.DirectoryName $record.path))
            }
        }
        foreach ($path in @($nested['retainedPaths'])) {
            if ($path) { $keep += [IO.Path]::GetRelativePath($Directory, (Join-Path $marker.DirectoryName $path)) }
        }
        if (Test-Path -LiteralPath (Join-Path $marker.DirectoryName 'build-manifest.json')) {
            $keep += [IO.Path]::GetRelativePath($Directory, $marker.DirectoryName)
        }
    }
    foreach ($failure in @($items | Where-Object { $_.Name -eq 'failure.json' })) {
        $keep += [IO.Path]::GetRelativePath($Directory, $failure.FullName)
        $capture = Get-Content -LiteralPath $failure.FullName -Raw | ConvertFrom-Json -AsHashtable
        if ($capture['atlas_file']) { $keep += [IO.Path]::GetRelativePath($Directory, (Join-Path $failure.DirectoryName $capture.atlas_file)) }
        $keep += [IO.Path]::GetRelativePath($Directory, [IO.Path]::ChangeExtension($failure.FullName, '.rgba'))
    }
    foreach ($item in @($items | Where-Object { -not $_.PSIsContainer })) {
        $relative = [IO.Path]::GetRelativePath($Directory, $item.FullName).Replace('\','/')
        $explicit = @($keep | Where-Object {
            $_ -and ($relative -eq ([string]$_).Replace('\','/').TrimEnd('/') -or
                $relative.StartsWith(([string]$_).Replace('\','/').TrimEnd('/') + '/', [StringComparison]::OrdinalIgnoreCase))
        }).Count -gt 0
        if ($explicit -or $relative -match '(^|/)(inputs|runner|source|failure-sample|backup|protected)/') { continue }
        $mesh = $item.Extension -in @('.json','.rgba') -and $item.DirectoryName -in $captureRoots
        if (-not $mesh -and $item.Extension -in @('.json','.jsonl','.log','.txt','.md','.csv','.ini','.xml','.settings','.py','.ps1','.cpp','.h','.hpp')) { continue }
        if ($item.Name -eq 'artifact-lifecycle.json' -or @($State['disposables'] | Where-Object { $_.path -and ([string]$_.path).Replace('\','/') -ieq $relative }).Count) { continue }
        $State['disposables'] = @($State['disposables']) + @{ path=$relative; kind='budget-intermediate' }
    }
    Remove-TestRegisteredDisposables $Directory $State
}

function Invoke-TestOutputMaintenance {
    param([string]$Root, [long]$CapacityBudgetBytes = $(Get-TestOutputBudget))
    $rootPath = [IO.Path]::GetFullPath($Root)
    if (-not (Test-Path -LiteralPath $rootPath -PathType Container)) { return }
    Assert-TestArtifactPath $rootPath
    $markers = @(Get-ChildItem -LiteralPath $rootPath -Filter 'artifact-lifecycle.json' -File -Recurse -Force -ErrorAction SilentlyContinue)
    $ancestorMarkers = @()
    $ancestor = [IO.Path]::GetDirectoryName($rootPath)
    $repo = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
    while ($ancestor -and $ancestor.StartsWith($repo + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
        $ancestorMarker = Join-Path $ancestor 'artifact-lifecycle.json'
        if (Test-Path -LiteralPath $ancestorMarker) { $ancestorMarkers += Get-Item -LiteralPath $ancestorMarker }
        $ancestor = [IO.Path]::GetDirectoryName($ancestor)
    }
    $protected = @(@($markers) + @($ancestorMarkers) | ForEach-Object {
        $candidate = $_
        try {
            Assert-TestArtifactPath $_.FullName
            $metadata = Get-Content -LiteralPath $_.FullName -Raw | ConvertFrom-Json -AsHashtable
            # Only the game controller can release its registered capture after restoration.
            if ($metadata.schema -ne 'nr-nexus-test-output/1' -or $metadata['keepRawArtifacts'] -or
                $metadata['artifactKind'] -eq 'protected-game-capture' -or (Test-TestOutputOwnerActive ([int]$metadata.ownerPid) $metadata $_.DirectoryName)) { $_.DirectoryName }
        } catch { $candidate.DirectoryName }
    })
    $states = @()
    foreach ($markerFile in $markers) {
        try {
            Assert-TestArtifactPath $markerFile.FullName
            $state = Get-Content -LiteralPath $markerFile.FullName -Raw | ConvertFrom-Json -AsHashtable
            if ($state.schema -ne 'nr-nexus-test-output/1') { continue }
            $directory = $markerFile.DirectoryName
            if (@($protected | Where-Object { $_ -and ($directory -eq $_ -or
                $directory.StartsWith($_ + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase) -or
                $_.StartsWith($directory + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) }).Count) { continue }
            $ownerActive = Test-TestOutputOwnerActive ([int]$state.ownerPid) $state $directory
            if ($state.status -eq 'Running') {
                if ($ownerActive) { continue }
                $state.status = 'Failed'
                $state.orphanedUtc = [DateTime]::UtcNow.ToString('o')
                $state.failureReason = 'owner process no longer exists'
            } elseif ($ownerActive) { continue }
            if (-not $state['keepRawArtifacts']) {
                Remove-TestRegisteredDisposables $markerFile.DirectoryName $state
            }
            $state.lastMaintenanceUtc = [DateTime]::UtcNow.ToString('o')
            $state | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $markerFile.FullName -Encoding utf8
            if (-not $state['keepRawArtifacts'] -and $state.status -in @('Passed','Failed')) {
                $states += [pscustomobject]@{ Marker=$markerFile; State=$state; SortKey=[string]$state.startedUtc }
            }
        } catch {
            Write-Warning "Test output maintenance skipped $($markerFile.FullName): $($_.Exception.Message)"
        }
    }
    if ($CapacityBudgetBytes -le 0) { return }
    [long]$bytes = 0
    foreach ($item in Get-ChildItem -LiteralPath $rootPath -File -Recurse -Force -ErrorAction SilentlyContinue) {
        if (-not ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) { $bytes += $item.Length }
    }
    if ($bytes -le $CapacityBudgetBytes) { return }
    foreach ($entry in @($states | Sort-Object SortKey)) {
        if ($bytes -le $CapacityBudgetBytes) { break }
        try {
            $directory = $entry.Marker.DirectoryName
            if (@($protected | Where-Object { $_ -and $directory.StartsWith($_ + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase) }).Count) { continue }
            $state = Get-Content -LiteralPath $entry.Marker.FullName -Raw | ConvertFrom-Json -AsHashtable
            if ($state['keepRawArtifacts'] -or (Test-TestOutputOwnerActive ([int]$state.ownerPid) $state $directory)) { continue }
            $before = (Get-TestOutputSize $entry.Marker.DirectoryName).bytes
            Compress-TestOutput $entry.Marker.DirectoryName $state
            $state.budgetCleanupUtc = [DateTime]::UtcNow.ToString('o')
            $state.retained = Get-TestOutputSize $entry.Marker.DirectoryName
            $state | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $entry.Marker.FullName -Encoding utf8
            $bytes -= $before - $state.retained.bytes
        } catch {
            Write-Warning "Budget cleanup skipped $($entry.Marker.DirectoryName): $($_.Exception.Message)"
        }
    }
}

function Invoke-TestWorkspaceMaintenance {
    param([string]$RepositoryRoot = (Join-Path $PSScriptRoot '..'), [long]$CapacityBudgetBytes = $(Get-TestOutputBudget))
    $roots = @('tmp','artifacts') | ForEach-Object { Join-Path $RepositoryRoot $_ }
    $sizes = @($roots | ForEach-Object { if (Test-Path -LiteralPath $_) { (Get-TestOutputSize $_).bytes } else { 0L } })
    for ($index = 0; $index -lt $roots.Count; $index++) {
        [long]$total = ($sizes | Measure-Object -Sum).Sum
        $capacity = if ($CapacityBudgetBytes -gt 0 -and $total -gt $CapacityBudgetBytes) {
            [Math]::Max(1L, $CapacityBudgetBytes - ($total - $sizes[$index]))
        } else { 0L }
        Invoke-TestOutputMaintenance -Root $roots[$index] -CapacityBudgetBytes $capacity
        $sizes[$index] = if (Test-Path -LiteralPath $roots[$index]) { (Get-TestOutputSize $roots[$index]).bytes } else { 0L }
    }
    [long]$remaining = ($sizes | Measure-Object -Sum).Sum
    if ($CapacityBudgetBytes -gt 0 -and $remaining -gt $CapacityBudgetBytes) {
        Write-Warning "Test outputs remain above the shared budget: $remaining / $CapacityBudgetBytes bytes; active runs, recovery backups, retained evidence and unmanaged directories are protected."
    }
}

function Initialize-TestOutput {
    param([string]$Path, [switch]$PreparedOutput, [ValidateSet('Standard','Full','Acceptance')][string]$RetentionMode = $(if ($env:NR_NEXUS_TEST_RETENTION) { $env:NR_NEXUS_TEST_RETENTION } else { 'Standard' }))
    $RetentionMode = @('Standard','Full','Acceptance') | Where-Object { $_ -ieq $RetentionMode } | Select-Object -First 1
    $root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
    . (Join-Path $root 'tools/project-paths.ps1')
    $resolved = Resolve-NexusProjectPath -Root $root -Path $Path
    $allowed = @('tmp', 'artifacts') | Where-Object {
        $resolved.StartsWith((Join-Path $root $_) + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)
    }
    if (-not $allowed) { throw 'Test output must be below this repository tmp/ or artifacts/.' }
    Assert-TestArtifactPath $resolved
    if ((Test-Path -LiteralPath (Join-Path $resolved 'artifact-lifecycle.json')) -or
        (-not $PreparedOutput -and (Test-Path -LiteralPath $resolved) -and (Get-ChildItem -LiteralPath $resolved -Force | Select-Object -First 1))) {
        throw "Test output directory is not empty: $resolved; use a new output directory"
    }
    [void][IO.Directory]::CreateDirectory($resolved)
    if (-not (Get-Variable -Name NexusTestOutputs -Scope Global -ErrorAction SilentlyContinue)) {
        $global:NexusTestOutputs = @{}
    }
    $keepRawArtifacts = $env:NR_NEXUS_TEST_KEEP_RAW -eq '1'
    $state = [ordered]@{ schema='nr-nexus-test-output/1'; runId=[guid]::NewGuid().ToString('N')
        ownerPid=$PID; mode=$RetentionMode; status='Running'; startedUtc=[DateTime]::UtcNow.ToString('o')
        keepRawArtifacts=$keepRawArtifacts; entry=$MyInvocation.ScriptName; sourceCommit=(& git --no-optional-locks -C $root rev-parse HEAD)
        budgetBytes=(Get-TestOutputBudget); retainedPaths=@(); disposables=@(); cleanup=@(); cleanupErrors=@() }
    $global:NexusTestOutputs[$resolved] = $state
    $state | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $resolved 'artifact-lifecycle.json') -Encoding utf8
    return $resolved
}

function Assert-TestArtifactPath {
    param([string]$Path)
    $root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
    $current = [IO.Path]::GetFullPath($Path)
    if ($current -ne $root -and -not $current.StartsWith($root + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
        throw 'Artifact path escapes repository.'
    }
    while ($current) {
        if (Test-Path -LiteralPath $current) {
            if ((Get-Item -LiteralPath $current -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) {
                throw "Artifact path crosses reparse point: $current"
            }
        }
        if ($current -eq $root) { break }
        $current = [IO.Path]::GetDirectoryName($current)
    }
}

function Register-TestCompilerOutput {
    param([string]$Directory, [string[]]$ObjectPath, [string]$ExecutablePath)
    $directoryPath = [IO.Path]::GetFullPath($Directory)
    $state = $global:NexusTestOutputs[$directoryPath]
    if (-not $state -or $state.status -ne 'Running') { throw 'Compiler output requires an active owned test directory.' }
    $paths = @($ObjectPath)
    if ($ExecutablePath) { $paths += @([IO.Path]::ChangeExtension($ExecutablePath, '.lib'), [IO.Path]::ChangeExtension($ExecutablePath, '.exp')) }
    foreach ($path in $paths) {
        $absolute = [IO.Path]::GetFullPath($path)
        Assert-TestArtifactPath $absolute
        if (-not $absolute.StartsWith($directoryPath + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase) -or
            [IO.Path]::GetExtension($absolute) -notin @('.obj','.lib','.exp') -or (Test-Path -LiteralPath $absolute)) {
            throw "Compiler intermediate is not a new owned path: $absolute"
        }
        Register-TestDisposable -Directory $directoryPath -Path $absolute -Kind 'compiler-intermediate'
    }
}

function Get-TestTemporalRuntimeInputs {
    param([string]$Root, [string]$BuildProject)
    . (Join-Path $Root 'tools/project-paths.ps1')
    $buildRoot = Split-Path -Parent ([IO.Path]::GetFullPath($BuildProject))
    if (-not (Test-Path -LiteralPath (Join-Path $buildRoot '.nr-nexus-test-build') -PathType Leaf)) {
        Get-ChildItem -LiteralPath (Join-Path $buildRoot 'Release/NR-Nexus') -File -ErrorAction Stop | Where-Object Name -ine 'nvngx_dlss.dll' | ForEach-Object {
            [pscustomobject]@{ source=$_.FullName; relative=('NR-Nexus/' + $_.Name); sha256=$null }
        }
        return
    }
    $companion = Resolve-NexusProjectPath -Root $Root -Path (Join-Path $buildRoot 'NR-Nexus/Release/nexus-temporal.dll')
    if (-not (Test-Path -LiteralPath $companion -PathType Leaf)) { throw 'Test build temporal companion is missing.' }
    [pscustomobject]@{ source=$companion; relative='NR-Nexus/nexus-temporal.dll'; sha256=$null }
    $lock = Get-Content -LiteralPath (Join-Path $Root 'host/temporal-lock.json') -Raw | ConvertFrom-Json
    $depot = Join-Path $Root '.local/temporal'
    foreach ($entry in $lock.redistributables) {
        # Native fixtures inject their own explicitly identified SR input.
        if ($entry.package -ceq 'NR-Nexus/nvngx_dlss.dll') { continue }
        if ($entry.package -notmatch '^NR-Nexus/[a-zA-Z0-9_.-]+$' -or $entry.sha256 -notmatch '^[A-Fa-f0-9]{64}$') {
            throw 'Invalid locked temporal fixture entry.'
        }
        $source = Resolve-NexusProjectPath -Root $depot -Path $entry.source
        [pscustomobject]@{ source=$source; relative=$entry.package; sha256=$entry.sha256 }
    }
}

# These environment variables designate the shared test runtime depots, not a game directory.
function Get-TestSharedNgxDepot {
    param([switch]$SuperResolution)
    if (-not $SuperResolution) { return $env:NR_NEXUS_NGX_RUNTIME_DIR }
    if ($env:NR_NEXUS_NGX_SR_RUNTIME_DIR) { return $env:NR_NEXUS_NGX_SR_RUNTIME_DIR }
    if ($env:NR_NEXUS_NGX_RUNTIME_DIR) {
        $nr = [IO.Path]::GetFullPath($env:NR_NEXUS_NGX_RUNTIME_DIR).TrimEnd('\','/')
        if ([IO.Path]::GetFileName($nr) -ieq 'DLSS-NR') {
            return Join-Path ([IO.Path]::GetDirectoryName($nr)) 'DLSS'
        }
    }
}

# ReadOnly is shared by every name of an NTFS file. Never clear that attribute,
# even temporarily. Load the native helper only for inputs carrying this bit.
function Initialize-TestReadOnlyLinkType {
    if ('NexusTestReadOnlyLink' -as [type]) { return }
    Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using Microsoft.Win32.SafeHandles;

public static class NexusTestReadOnlyLink {
    [StructLayout(LayoutKind.Sequential)]
    struct FileInfo {
        public uint Attributes;
        public System.Runtime.InteropServices.ComTypes.FILETIME Creation, Access, Write;
        public uint Volume, SizeHigh, SizeLow, Links, IndexHigh, IndexLow;
    }
    [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
    static extern SafeFileHandle CreateFileW(string name, uint access, uint share, IntPtr security,
        uint disposition, uint flags, IntPtr template);
    [DllImport("kernel32.dll", SetLastError=true)]
    static extern bool GetFileInformationByHandle(SafeFileHandle file, out FileInfo info);
    [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
    static extern uint GetFinalPathNameByHandleW(SafeFileHandle file, StringBuilder path, uint size, uint flags);
    [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
    static extern bool GetVolumeInformationByHandleW(SafeFileHandle file, IntPtr name, uint size, IntPtr serial,
        IntPtr maxComponent, IntPtr flags, StringBuilder fileSystem, uint capacity);
    [DllImport("kernel32.dll", SetLastError=true)]
    static extern bool SetFileInformationByHandle(SafeFileHandle file, int kind, ref uint flags, uint size);

    static SafeFileHandle Open(string path, bool exclusive) {
        const uint DELETE = 0x10000, GENERIC_READ = 0x80000000, OPEN_REPARSE_POINT = 0x200000;
        // A metadata-only source handle can coexist with an exclusive data handle.
        var handle = CreateFileW(path, exclusive ? DELETE | GENERIC_READ : 0u, exclusive ? 0u : 7u,
            IntPtr.Zero, 3, OPEN_REPARSE_POINT, IntPtr.Zero);
        if (handle.IsInvalid) throw new Win32Exception(Marshal.GetLastWin32Error());
        return handle;
    }
    static string Check(SafeFileHandle handle, string path, uint minimumLinks) {
        if (!GetFileInformationByHandle(handle, out var info)) throw new Win32Exception(Marshal.GetLastWin32Error());
        // BY_HANDLE_FILE_INFORMATION's 64-bit file index suffices on NTFS,
        // but is not guaranteed unique on filesystems with wider identifiers.
        var fs = new StringBuilder(32);
        if (!GetVolumeInformationByHandleW(handle, IntPtr.Zero, 0, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero,
                fs, (uint)fs.Capacity) || fs.ToString() != "NTFS")
            throw new IOException("Expected a local NTFS fixture.");
        var name = new StringBuilder(path.Length + 5);
        var length = GetFinalPathNameByHandleW(handle, name, (uint)name.Capacity, 0);
        if (length == 0 || length >= name.Capacity || path.IndexOf(':', 2) >= 0 ||
            !String.Equals(name.ToString(), @"\\?\" + path, StringComparison.OrdinalIgnoreCase) ||
            (info.Attributes & (uint)(FileAttributes.ReadOnly | FileAttributes.Directory | FileAttributes.ReparsePoint)) != 1 ||
            info.Links < minimumLinks || (info.IndexHigh | info.IndexLow) == 0)
            throw new IOException("Unconfirmed read-only fixture path, type or link count.");
        return $"{info.Volume:X8}-{info.IndexHigh:X8}{info.IndexLow:X8}";
    }
    public static string Identify(string source) {
        using var handle = Open(source, false);
        return Check(handle, source, 1);
    }
    public static void Unlink(string target, string source, string expected) {
        using var link = Open(target, true);
        using var original = Open(source, false);
        if (String.Equals(target, source, StringComparison.OrdinalIgnoreCase) ||
            Check(link, target, 2) != expected || Check(original, source, 2) != expected)
            throw new IOException("Read-only fixture source or link identity changed.");
        const int FileDispositionInfoEx = 21;
        const uint DELETE = 1, IGNORE_READONLY_ATTRIBUTE = 0x10;
        uint flags = DELETE | IGNORE_READONLY_ATTRIBUTE;
        if (!SetFileInformationByHandle(link, FileDispositionInfoEx, ref flags, sizeof(uint)))
            throw new Win32Exception(Marshal.GetLastWin32Error());
    }
}
'@
}

function Resolve-TestReadOnlyInputSource([string]$Source) {
    $root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
    . (Join-Path $root 'tools/project-paths.ps1')
    $path = Resolve-NexusProjectPath -Root $root -Path $Source
    if ([IO.Path]::GetRelativePath($root, $path) -notmatch '^(\.local|build|tmp|artifacts)[\\/]') {
        throw 'Not a project fixture source.'
    }
    Initialize-TestReadOnlyLinkType
    return $path
}

function Get-TestReadOnlyInputIdentity([string]$Source) {
    $root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
    $path = Resolve-TestReadOnlyInputSource $Source
    return @{ source=[IO.Path]::GetRelativePath($root, $path); fileId=[NexusTestReadOnlyLink]::Identify($path) }
}

function Remove-TestRegisteredFile([string]$Directory, $State, $Item, $Record) {
    if ($Item.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw 'Reparse disposable refused.' }
    if ($Record.kind -eq 'read-only-input-link' -and $Item.LinkType -ne 'HardLink') {
        throw 'Non-link occupant at registered fixture input retained.'
    }
    $hasIdentity = $Record -is [Collections.IDictionary] -and $Record.Contains('inputIdentity')
    if (($Item.Attributes -band [IO.FileAttributes]::ReadOnly) -or $hasIdentity) {
        $root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
        if ($Record.kind -cne 'read-only-input-link' -or !$hasIdentity -or
            $State.disposables -notcontains $Record -or
            [IO.Path]::GetRelativePath($root,$Item.FullName) -notmatch '^(tmp|artifacts)[\\/]' -or
            [IO.Path]::GetRelativePath($Directory,$Item.FullName) -ine $Record.path.Replace('/','\')) {
            throw 'Read-only disposable retained.'
        }
        $identity = $Record.inputIdentity
        $source = Resolve-TestReadOnlyInputSource $identity.source
        [NexusTestReadOnlyLink]::Unlink($Item.FullName, $source, $identity.fileId)
        if (Test-Path -LiteralPath $Item.FullName) { throw 'Read-only link still present.' }
        return
    }
    $stream = [IO.File]::Open($Item.FullName, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::None)
    $stream.Dispose()
    Remove-Item -LiteralPath $Item.FullName -ErrorAction Stop
}

# Stage fixture assets that a loader must discover beside the test executable.
# Only project-owned inputs are supported, never a player's installed file.
function Add-TestReadOnlyInputLink {
    param([Parameter(Mandatory)][string]$Directory,
          [Parameter(Mandatory)][string]$Source,
          [Parameter(Mandatory)][string]$Destination,
          [string]$SharedFixtureRoot)
    $root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
    . (Join-Path $root 'tools/project-paths.ps1')
    $owned = [IO.Path]::GetFullPath($Directory)
    $sourcePath = [IO.Path]::GetFullPath($Source, $root)
    $link = Resolve-NexusProjectPath -Root $root -Path $Destination
    $projectInput = [IO.Path]::GetRelativePath($root, $sourcePath) -match '^(\.local|build|tmp|artifacts)[\\/]'
    if ($projectInput) {
        $sourcePath = Resolve-NexusProjectPath -Root $root -Path $sourcePath
    } elseif ($SharedFixtureRoot -and [IO.Path]::IsPathFullyQualified($SharedFixtureRoot) -and
              [IO.Path]::GetPathRoot($SharedFixtureRoot) -ieq [IO.Path]::GetPathRoot($link)) {
        $sourcePath = Resolve-NexusProjectPath -Root $SharedFixtureRoot -Path $sourcePath
    } else {
        throw "Provide a project-owned fixture input or a configured read-only Runtime depot, not an installed asset: $sourcePath"
    }
    if (-not $link.StartsWith($owned + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase) -or
        -not (Test-Path -LiteralPath $sourcePath -PathType Leaf) -or (Test-Path -LiteralPath $link)) {
        throw "Fixture input missing, destination occupied or destination out of scope: $sourcePath -> $link"
    }
    # Register first so partial staging and interrupted runs can be recovered.
    $identity = if ($projectInput -and ([IO.File]::GetAttributes($sourcePath) -band [IO.FileAttributes]::ReadOnly)) {
        Get-TestReadOnlyInputIdentity $sourcePath
    }
    Register-TestDisposable -Directory $owned -Path $link -Kind 'read-only-input-link' -InputIdentity $identity
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($link))
    New-Item -ItemType HardLink -Path $link -Target $sourcePath -ErrorAction Stop | Out-Null
}

function Remove-TestReadOnlyInputLink {
    param([string]$Directory, [string]$Path)
    $owned = [IO.Path]::GetFullPath($Directory)
    $state = $global:NexusTestOutputs[$owned]
    if ($state -and (Test-TestOutputOwnerActive 0 $state $owned)) { return }
    Assert-TestArtifactPath $Path
    $relative = [IO.Path]::GetRelativePath($owned, $Path)
    $records = @($state.disposables | Where-Object { $_.kind -eq 'read-only-input-link' -and $_.path -ieq $relative })
    if ($records.Count -eq 1 -and (Test-Path -LiteralPath $Path -PathType Leaf)) {
        Remove-TestRegisteredFile $owned $state (Get-Item -LiteralPath $Path -Force) $records[0]
    }
}

function Register-TestDisposable {
    param([string]$Directory, [string]$Path, [string]$Kind = 'intermediate', [hashtable]$InputIdentity)
    $directoryPath = [IO.Path]::GetFullPath($Directory)
    $state = $global:NexusTestOutputs[$directoryPath]
    if (-not $state -or $state.status -ne 'Running') { throw 'Disposable requires an active owned test directory.' }
    $absolute = [IO.Path]::GetFullPath($Path)
    Assert-TestArtifactPath $absolute
    if (-not $absolute.StartsWith($directoryPath + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase) -or
        $absolute -eq (Join-Path $directoryPath 'artifact-lifecycle.json')) {
        throw "Disposable path escaped owner: $absolute"
    }
    $relative = [IO.Path]::GetRelativePath($directoryPath, $absolute)
    if (-not (@($state.disposables | Where-Object { $_.path -eq $relative }).Count)) {
        $record = @{ path=$relative; kind=$Kind }
        if ($InputIdentity) { $record.inputIdentity = $InputIdentity }
        $state.disposables += $record
    }
    $state | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $directoryPath 'artifact-lifecycle.json') -Encoding utf8
}

function Get-TestOutputSize {
    param([string]$Directory)
    $pending = [Collections.Generic.Stack[string]]::new()
    $pending.Push($Directory)
    $count = 0
    [long]$bytes = 0
    while ($pending.Count -gt 0) {
        $directoryPath = $pending.Pop()
        try { $items = [IO.DirectoryInfo]::new($directoryPath).EnumerateFileSystemInfos() }
        catch [IO.DirectoryNotFoundException] { continue }
        catch [IO.FileNotFoundException] { continue }
        try {
            foreach ($item in $items) {
                try {
                    if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { continue }
                    if ($item -is [IO.DirectoryInfo]) { $pending.Push($item.FullName) }
                    elseif ($item.Name -ne 'artifact-lifecycle.json') { $bytes += $item.Length; $count++ }
                } catch [IO.DirectoryNotFoundException] { continue }
                  catch [IO.FileNotFoundException] { continue }
            }
        } catch [IO.DirectoryNotFoundException] { continue }
          catch [IO.FileNotFoundException] { continue }
    }
    return @{files=$count;bytes=$bytes;excludes='artifact-lifecycle.json and reparse targets'}
}

function Complete-TestOutput {
    param([string]$Directory, [ValidateSet('Passed','Failed')][string]$Outcome = 'Passed')
    $directoryPath = [IO.Path]::GetFullPath($Directory)
    if (-not (Get-Variable -Name NexusTestOutputs -Scope Global -ErrorAction SilentlyContinue) -or
        -not $global:NexusTestOutputs.ContainsKey($directoryPath)) { return }
    $state = $global:NexusTestOutputs[$directoryPath]
    if ($state.status -ne 'Running') { return }
    if (Test-TestOutputOwnerActive 0 $state $directoryPath) { return }
    Assert-TestArtifactPath $directoryPath
    $marker = Get-Content -LiteralPath (Join-Path $directoryPath 'artifact-lifecycle.json') -Raw | ConvertFrom-Json
    if ($marker.runId -ne $state.runId -or $marker.ownerPid -ne $PID -or $marker.mode -ne $state.mode) {
        throw 'Test output ownership changed; cleanup refused.'
    }
    $state['generated'] = Get-TestOutputSize $directoryPath
    $state.status = $Outcome
    if (-not $state.keepRawArtifacts) { Remove-TestRegisteredDisposables $directoryPath $state }
    $state['retained'] = Get-TestOutputSize $directoryPath
    $state['finishedUtc'] = [DateTime]::UtcNow.ToString('o')
    $state | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $directoryPath 'artifact-lifecycle.json') -Encoding utf8
}

function Get-TestProjectInputs {
    param([string]$BuildProject, [string]$SourceRoot, [string]$HostRoot, [string]$ShaderIncludeDirectory)
    [xml]$project = Get-Content -LiteralPath $BuildProject -Raw
    $ns = [Xml.XmlNamespaceManager]::new($project.NameTable)
    $ns.AddNamespace('msb', $project.DocumentElement.NamespaceURI)
    $release = $project.SelectNodes('//msb:ItemDefinitionGroup', $ns) |
        Where-Object { $_.Condition -eq "'`$(Configuration)|`$(Platform)'=='Release|x64'" } | Select-Object -First 1
    if (-not $release) { throw 'Release|x64 build inputs missing.' }
    # 插件根和本次生成 shader 优先；宿主根只提供共享工具与依赖。
    $includes = @($SourceRoot, $ShaderIncludeDirectory, "$HostRoot/src", "$HostRoot/src/addons/dlss5")
    $includes += @($release.ClCompile.AdditionalIncludeDirectories -split ';' | Where-Object { $_ -and $_ -notmatch '^%\(' })
    foreach ($match in [regex]::Matches($release.ClCompile.AdditionalOptions, '/external:I\s+"([^"]+)"')) {
        $includes += $match.Groups[1].Value
    }
    foreach ($include in $includes) {
        if ($include.Contains('$(')) { throw "Unresolved build macro: $include" }
        if (-not (Test-Path -LiteralPath $include -PathType Container)) { throw "Missing include: $include" }
    }
    if (-not (Test-Path -LiteralPath "$ShaderIncludeDirectory/embed/shaders.h")) { throw 'New generated shaders missing.' }
    $libraries = @($release.Link.AdditionalDependencies -split ';' | Where-Object { $_ -and $_ -notmatch '^%\(' })
    return @{ Includes = $includes; Libraries = $libraries }
}

function Invoke-TestProcess {
    param([string]$Executable, [string]$Directory, [string]$Name, [string[]]$Arguments = @(),
        [ValidateRange(1,3640000)][int]$TimeoutMilliseconds = 45000,
        [switch]$DeferFailureCleanup, [hashtable]$Environment, [scriptblock]$WhileRunning,
        [int]$ExpectedExitCode = 0)
    $start = @{ FilePath=$Executable; WorkingDirectory=$Directory; WindowStyle='Hidden'; PassThru=$true
        RedirectStandardOutput=(Join-Path $Directory "$Name.stdout.log"); RedirectStandardError=(Join-Path $Directory "$Name.stderr.log") }
    $owner = $null
    if ($Arguments.Count) { $start.ArgumentList = $Arguments }
    if (Get-Variable -Name NexusTestOutputs -Scope Global -ErrorAction SilentlyContinue) {
        $owner = $global:NexusTestOutputs.Keys | Where-Object {
            $Directory -eq $_ -or $Directory.StartsWith($_ + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)
        } | Sort-Object Length -Descending | Select-Object -First 1
        if ($owner) { $start.Environment = @{ NR_NEXUS_TEST_RETENTION=$global:NexusTestOutputs[$owner].mode } }
    }
    if ($Environment) {
        if (-not $start.ContainsKey('Environment')) { $start.Environment = @{} }
        $start.Environment += $Environment
    }
    if ($owner -and [IO.Path]::GetFullPath($Executable).StartsWith(
            $owner + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
        Register-TestFixtureExecutable -Directory $owner -Executable $Executable
    }
    $process = Start-Process @start
    $null = $process.Handle
    $observerError = $null
    if ($WhileRunning) {
        $elapsed = [Diagnostics.Stopwatch]::StartNew()
        try { & $WhileRunning $process } catch { $observerError = $_ }
        # A failed observer must not outlive the fixture or release its inputs.
        $TimeoutMilliseconds = [Math]::Max(1L, $TimeoutMilliseconds - $elapsed.ElapsedMilliseconds)
    }
    if (-not $process.WaitForExit($TimeoutMilliseconds)) {
        $process.Kill(); $process.WaitForExit()
        if ($owner -and -not $DeferFailureCleanup) { Complete-TestOutput $owner -Outcome Failed }
        throw "Test timeout: $Name"
    }
    $process.WaitForExit()
    Get-Content -LiteralPath $start.RedirectStandardOutput
    Get-Content -LiteralPath $start.RedirectStandardError
    if ($observerError) { throw $observerError }
    if ($null -eq $process.ExitCode -or $process.ExitCode -ne $ExpectedExitCode) {
        if ($owner -and -not $DeferFailureCleanup) { Complete-TestOutput $owner -Outcome Failed }
        throw "Test failed: $Name exit=$($process.ExitCode)"
    }
}
