[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateSet('Install','Uninstall','Plan','Apply','List','HostPlan','Status','Recover','LaunchNativeVulkan')][string]$Action,
    [string]$GameExe,
    [ValidateSet('Install','Uninstall')][string]$Operation,
    [ValidateSet('Vulkan','DX')][string]$Mode = 'Vulkan',
    [switch]$Json,
    [string]$ExpectedPlan,
    [switch]$ConfirmSharedPath,
    [switch]$Yes,
    [switch]$UpgradeExisting,
    [switch]$WhatIf,
    [string]$TestStoreRoot,
    [switch]$ManagedNative,
    [string]$PackageRoot,
    [string]$OfficialSetupPath,
    [string]$OfficialInputDirectory,
    [string[]]$GameArguments=@(),
    [int]$TestFailAfter = 0,
    [int]$TestInterruptAfter = 0,
    [switch]$TestPrivateVulkan
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'GameFiles.ps1')
. (Join-Path $PSScriptRoot 'Layer.ps1')
. (Join-Path $PSScriptRoot 'FindLayer.ps1')
if (($TestFailAfter -or $TestInterruptAfter) -and -not $TestStoreRoot) { throw 'Failure injection requires an isolated test store.' }
if ($TestPrivateVulkan -and (!$ManagedNative -or !$TestStoreRoot -or $Mode -ne 'Vulkan')) { throw 'The private Vulkan fixture option requires managed Vulkan and an isolated test store.' }
$packageRoot = if ($PackageRoot) { Get-NexusFullPath $PackageRoot } else { Split-Path -Parent $PSScriptRoot }
$request = $Action
$structured = $Json -or $request -in 'Plan','Apply','List','HostPlan','Status','Recover','LaunchNativeVulkan'
if($ManagedNative){
    . (Join-Path $PSScriptRoot '../Bridge/Inspect.ps1')
} elseif($request -in 'HostPlan','Status','Recover','LaunchNativeVulkan'){
    throw 'This operation requires the managed native installer.'
}

# NNM uses the same native payload and file transaction as the manual installer.
# The optional host is part of the same journal, never copied ahead of it.
function Get-NnmNativeHost([string]$Exe,[string]$Mode,$Previous,[switch]$Prepare) {
    $dir=[IO.Path]::GetDirectoryName($Exe)
    $privateDir=Join-Path $dir 'NR-Nexus-Vulkan'
    $localDll=Join-Path $privateDir 'ReShade64.dll'
    $localJson=Join-Path $privateDir 'ReShade64.json'
    $pin=Read-BridgeOfficialLock ([IO.File]::ReadAllBytes((Join-Path $PSScriptRoot '../Bridge/reshade-official.lock.json')))
    $hostItems=@()
    $local=$false
    $layer=$null
    if ($Mode -eq 'Vulkan' -and ($TestPrivateVulkan -or ($Previous.Count -and $Previous[0].host -ieq $localDll))) {
        $local=$true
    } else {
        try {
            $layer=if($Mode-eq 'Vulkan'){Find-NexusVulkanHost $Exe (Join-Path $packageRoot 'Vulkan')}
                else {Find-NexusDirectXHost $Exe (Join-Path $packageRoot 'Vulkan')}
        } catch [System.Management.Automation.ItemNotFoundException] {
            if($Mode-eq 'Vulkan'){$local=$true}
        }
    }
    if ($layer) {
        $layer|Add-Member -NotePropertyName HostAction -NotePropertyValue 'Reuse' -Force
        $layer|Add-Member -NotePropertyName Startup -NotePropertyValue 'Normal' -Force
        $layer|Add-Member -NotePropertyName HostItems -NotePropertyValue @() -Force
        return $layer
    }
    if($Mode-eq 'DX'){
        $module=Get-BridgeSourceRenderer $dir 64 D3D11 -Optional
        $proxy=if($module){$module.proxy}else{'dxgi.dll'}
        $destination=Get-NexusFullPath (Join-Path $dir $proxy)
        # Native Source routes may have a nested module. If its proxy already
        # exists it must match the verified host, not a foreign graphics DLL.
        $actual=Get-NexusHash $destination
        if($actual){
            $identity=Test-NexusReShadeHost $destination (Join-Path $packageRoot 'Vulkan')
            if(!$identity.Compatible -and $identity.Status-ne 'PackageConsistent'){throw "Conflicting native renderer proxy: $destination"}
            return [pscustomobject]@{Path=$destination;Evidence=$identity.Reason;HostAction='Reuse';Startup='Normal';HostItems=@()}
        }
        $hostItems+= [pscustomobject]@{path=$destination;name='ReShade64.dll';hash=$pin.files['ReShade64.dll'].sha256;relative='OfficialReShade64.dll';ini=$false;source=$null}
    } elseif($local) {
        $destination=Get-NexusFullPath $localDll
        $manifest=Get-NexusFullPath $localJson
        $existingDll=Get-NexusHash $destination
        $existingJson=Get-NexusHash $manifest
        if(($existingDll-or $existingJson) -and ($existingDll-ne $pin.files['ReShade64.dll'].sha256 -or $existingJson-ne $pin.files['ReShade64.json'].sha256)){
            throw "Incomplete or changed native Vulkan private layer at $privateDir."
        }
        if($existingDll){
            return [pscustomobject]@{Path=$destination;Evidence='Verified per-game official Vulkan layer';HostAction='Reuse';Startup='LaunchNativeVulkan';HostItems=@()}
        }
        foreach($pair in @(@($destination,'ReShade64.dll'),@($manifest,'ReShade64.json'))){
            $hostItems+=[pscustomobject]@{path=$pair[0];name=$pair[1];hash=$pin.files[$pair[1]].sha256;relative=$pair[1];ini=$false;source=$null}
        }
    }
    if ($Prepare) {
        if (!$OfficialSetupPath -and !$OfficialInputDirectory){throw 'Supply the verified official full Add-on Setup or input directory.'}
        $prepared=Read-BridgeOfficialInput $pin $OfficialInputDirectory $OfficialSetupPath
        foreach($item in $hostItems){
            $data=$prepared[$item.name]
            if(!$data -or $data.hash-ne $item.hash){throw "Missing official host input $($item.name)"}
            if($data.origin-eq 'OfficialSetup'){$item|Add-Member -NotePropertyName HostData -NotePropertyValue $data.data}
            else{$item.source=$data.source}
        }
    }
    return [pscustomobject]@{Path=$destination;Evidence='Official ReShade 6.9.1 full Add-on';HostAction='Install';Startup=if($local){'LaunchNativeVulkan'}else{'Normal'};HostItems=$hostItems}
}

function Assert-NnmNativeOwnership($Ownership,[string]$GameDir,[string[]]$Paths){
    if(!$Ownership){return}
    if(Get-BridgeRhiMarker $GameDir $false){throw 'RHI ownership changed; use RHI.'}
    foreach($record in $Ownership.records){if((Get-NexusHash $record.path)-ine $record.hash -or [IO.Directory]::Exists($record.path)){throw 'RHI ownership changed during the operation.'}}
    foreach($path in $Paths){
        $relative=[IO.Path]::GetRelativePath($GameDir,$path).Replace('\','/')
        if(Test-BridgeRhiClaim $Ownership $relative){throw "RHI owns destination $path."}
    }
}
function Get-NnmNativeStatus($State,[string]$Exe,[string]$JournalPath) {
    $rows=@($State.games|Where-Object exe -IEQ $Exe)
    $pending=$false
    if([IO.File]::Exists($JournalPath)){
        $j=Get-Content -Raw -LiteralPath $JournalPath|ConvertFrom-Json
        $pending=$j.PSObject.Properties['exe'] -and $j.exe-ieq $Exe
    }
    if($rows.Count -gt 1){return [pscustomobject]@{status='Conflict';exe=$Exe;reason='Multiple native installation routes.'}}
    if(!$rows.Count){
        $dir=[IO.Path]::GetDirectoryName($Exe)
        return [pscustomobject]@{status=if($pending){'Pending'}elseif(Test-Path -LiteralPath (Join-Path $dir 'renodx-dlss5.addon64')){'External'}else{'NotInstalled'};exe=$Exe;pending=$pending;mode=if($pending){Get-NexusLedgerMode $j}}
    }
    $game=$rows[0]
    $intact=$true
    foreach($path in @($game.paths)){
        $record=@($State.files|Where-Object path -IEQ $path)
        if($record.Count-ne 1){$intact=$false;continue}
        if($path -like '*ReShade.ini'){continue}
        if((Get-NexusHash (Get-NexusFullPath $path))-ine $record[0].hash){$intact=$false}
    }
    $version=''
    $vf=Join-Path $game.addonDir 'NR-Nexus/VERSION.txt'
    if([IO.File]::Exists($vf) -and ([IO.File]::ReadAllLines($vf)[0] -match '^Version: (.+)$')){$version=$Matches[1]}
    $hostHash=Get-NexusHash $game.host
    if(!$hostHash){$intact=$false}
    $startup=if($game.host -ieq (Join-Path ([IO.Path]::GetDirectoryName($Exe)) 'NR-Nexus-Vulkan/ReShade64.dll')){'LaunchNativeVulkan'}else{'Normal'}
    [pscustomobject]@{status=if($pending){'Pending'}elseif($intact){'Installed'}else{'Incomplete'};exe=$Exe;mode=(Get-NexusLedgerMode $game);version=$version;pending=$pending;startup=$startup;config=$game.config;addonDir=$game.addonDir;host=$game.host;hostHash=$hostHash;installedAddonSha256=(Get-NexusHash (Join-Path $game.addonDir 'renodx-dlss5.addon64'))}
}

function Invoke-NexusManagement {
if ($request -in 'Plan','Apply') {
    if (-not $Operation) { throw 'Specify -Operation Install or Uninstall.' }
    if ($request -eq 'Apply' -and -not $ExpectedPlan -and -not $WhatIf) { throw 'Apply requires the confirmed plan token.' }
    $Action = $Operation
} elseif ($structured -and $request -notin 'List','HostPlan','Status','Recover','LaunchNativeVulkan' -and -not $WhatIf) {
    throw 'Structured execution requires -Action Apply, explicit operation and confirmed plan token.'
}
if ($request -ne "List" -and -not $GameExe) {
    if ($structured) { throw "Select the actual game EXE." }
    Add-Type -AssemblyName System.Windows.Forms
    $dialog = New-Object Windows.Forms.OpenFileDialog
    $dialog.Title = 'Select the actual x64 Vulkan game executable (not the launcher)'
    $dialog.Filter = 'Windows executables (*.exe)|*.exe'
    if ($dialog.ShowDialog() -ne [Windows.Forms.DialogResult]::OK) { return }
    $GameExe = $dialog.FileName
}

if ($TestStoreRoot) {
    $TestStoreRoot = Get-NexusFullPath $TestStoreRoot
    if (-not $TestStoreRoot.StartsWith('D:\',[StringComparison]::OrdinalIgnoreCase)) { throw 'Test store must be on D:.' }
    $stateRoot = Join-Path $TestStoreRoot 'state'
} else {
    $stateRoot = Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'NR-Nexus/VulkanInstaller'
}
$stateRoot = Get-NexusFullPath $stateRoot
$ledgerPath = Join-Path $stateRoot 'ledger.json'
$journalPath = Join-Path $stateRoot 'journal.json'
$initialLedgerHash = Get-NexusHash $ledgerPath
$initialJournalHash = Get-NexusHash $journalPath
$state = [pscustomobject]@{schema=1; lastTransaction=''; games=@(); files=@(); dirs=@()}
if ($initialLedgerHash) {
    $state = Get-Content -Raw -LiteralPath $ledgerPath | ConvertFrom-Json
    if ($state.schema -ne 1) { throw 'Unknown ledger format. No files changed.' }
}
if ($request -eq 'List') {
    return [pscustomobject]@{status='Ready';games=@($state.games | ForEach-Object {
        [pscustomobject]@{exe=$_.exe;mode=(Get-NexusLedgerMode $_);config=$_.config;addonDir=$_.addonDir;host=$_.host;paths=@($_.paths);available=[IO.File]::Exists($_.exe)}
    })}
}
$exe = Assert-NexusGameExe $GameExe
$gameDirNative=[IO.Path]::GetDirectoryName($exe)
if($ManagedNative -and $TestStoreRoot -and !$exe.StartsWith($TestStoreRoot.TrimEnd('\')+'\',[StringComparison]::OrdinalIgnoreCase)){throw 'Test isolation requires a game within the sandbox.'}
$nnmOwnership=$null
if($ManagedNative){
    $nnmOwnership=Read-BridgeRhiOwnership $gameDirNative -IncludeBin -IncludeWin64
    $null=Read-BridgeGraphicsLinks $gameDirNative $nnmOwnership 'Inspect'
    $marker=Get-BridgeRhiMarker $gameDirNative $false
    if($marker){$nnmOwnership.method=$marker}
    if($nnmOwnership.method){return [pscustomobject]@{status='RhiManaged';exe=$exe;reason=("RHI owns the installation: "+$nnmOwnership.method)}}
    if($request -eq 'Status'){$nativeStatus=Get-NnmNativeStatus $state $exe $journalPath; $nativeStatus|Add-Member -NotePropertyName targetToken -NotePropertyValue (Get-NexusPlanToken ([ordered]@{exeHash=(Get-NexusHash $exe);ledger=$initialLedgerHash;journal=$initialJournalHash;ownership=$nnmOwnership.records}));return $nativeStatus}
    if($request -eq 'HostPlan'){
        $prior=@($state.games|Where-Object{$_.exe-ieq $exe -and (Get-NexusLedgerMode $_)-eq $Mode})
        $hostPlan=Get-NnmNativeHost $exe $Mode $prior
        return [pscustomobject]@{status='Ready';exe=$exe;host=[pscustomobject]@{path=$hostPlan.Path;action=$hostPlan.HostAction;evidence=$hostPlan.Evidence};startup=$hostPlan.Startup;targetToken=(Get-NexusPlanToken ([ordered]@{exeHash=(Get-NexusHash $exe);hostHash=(Get-NexusHash $hostPlan.Path);hostPath=$hostPlan.Path;ledger=$initialLedgerHash;journal=$initialJournalHash;ownership=$nnmOwnership.records;config=(Get-NexusHash (Join-Path $gameDirNative 'ReShade.ini'))}))}
    }
    if($request -eq 'LaunchNativeVulkan'){
        # The verified installation receipt and contained EXE check above also apply to test launches.
        if($TestStoreRoot -and !$TestPrivateVulkan){throw 'Select the explicit private Vulkan fixture launch option.'}
        $status=Get-NnmNativeStatus $state $exe $journalPath
        if($status.status-ne 'Installed' -or $status.startup-ne 'LaunchNativeVulkan'){throw 'No verified local native Vulkan layer is installed.'}
        $manifest=Get-NexusFullPath (Join-Path ([IO.Path]::GetDirectoryName($status.host)) 'ReShade64.json')
        $null=Get-NexusFullPath $status.host
        if($status.host -ine (Join-Path $gameDirNative 'NR-Nexus-Vulkan/ReShade64.dll')){throw 'Unexpected local Vulkan host path.'}
        $pin=Read-BridgeOfficialLock ([IO.File]::ReadAllBytes((Join-Path $PSScriptRoot '../Bridge/reshade-official.lock.json')))
        if((Get-NexusHash $status.host)-ne $pin.files['ReShade64.dll'].sha256 -or (Get-NexusHash $manifest)-ne $pin.files['ReShade64.json'].sha256){throw 'Local Vulkan layer verification failed.'}
        $start=[Diagnostics.ProcessStartInfo]::new($exe)
        $start.WorkingDirectory=$gameDirNative;$start.UseShellExecute=$false
        Set-BridgeLayerEnvironment $start ([IO.Path]::GetDirectoryName($status.host)) ''
        foreach($argument in $GameArguments){$start.ArgumentList.Add($argument)}
        $principal=[Security.Principal.WindowsPrincipal]::new([Security.Principal.WindowsIdentity]::GetCurrent())
        if($principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)){throw 'Start this Vulkan game without elevation. Elevated Vulkan loaders ignore layer path overrides.'}
        $process=[Diagnostics.Process]::Start($start)
        try{return [pscustomobject]@{status='Launched';pid=$process.Id;exe=$exe}}finally{$process.Dispose()}
    }
}
$compatibility = Join-Path $PSScriptRoot 'Compatibility.ini'
if ($Action -eq 'Install' -and (Get-NexusIniValue $compatibility ([IO.Path]::GetFileName($exe)) 'Banned') -eq '1') {
    throw "ReShade upstream explicitly does not support installation in this game: $exe (Compatibility.ini Banned=1)."
}
$previous = @($state.games | Where-Object { $_.exe -ieq $exe -and (Get-NexusLedgerMode $_) -eq $Mode })
if($request -eq 'Recover'){
    if(!$initialJournalHash){return [pscustomobject]@{status='NoInterruptedTransaction';exe=$exe}}
    $pending=Get-Content -LiteralPath $journalPath -Raw|ConvertFrom-Json
    if(!$pending.PSObject.Properties['exe'] -or $pending.exe-ine $exe -or (Get-NexusLedgerMode $pending)-ne $Mode -or $pending.id-notmatch '^[a-f0-9]{32}$'){throw 'Interrupted transaction belongs to a different game or mode.'}
    if(@(Get-CimInstance Win32_Process -Filter ("Name='"+[IO.Path]::GetFileName($exe).Replace("'","''")+"'")|Where-Object ExecutablePath -IEQ $exe).Count){throw 'Close the game before recovery.'}
    if(!$pending.PSObject.Properties['allowedPaths']){throw 'Use the original Plan/Apply recovery for this older native transaction.'}
    $allowed=@($pending.allowedPaths)
    foreach($op in $pending.ops){
        $opPath=Get-NexusFullPath $op.path
        if($opPath-notin $allowed -or $opPath-ine $op.path){throw "Unexpected recovery path $opPath"}
        if($op.before -and $state.lastTransaction-ne $pending.id){
            $expectedDir=Join-Path $stateRoot ('transaction-'+$pending.id)
            if((Split-Path (Get-NexusFullPath $op.backup) -Parent)-ine $expectedDir -or
               [IO.Path]::GetFileName($op.backup)-notmatch '^backup-[a-f0-9]{32}$' -or (Get-NexusHash $op.backup)-ine $op.before){throw 'Recovery backup missing or changed.'}
        }elseif(!$op.before -and $op.backup){throw 'Unexpected recovery backup.'}
    }
    foreach($dir in $pending.dirs){$prefix=(Get-NexusFullPath $dir).TrimEnd('\')+'\';if(!@($allowed|Where-Object{$_.StartsWith($prefix,[StringComparison]::OrdinalIgnoreCase)}).Count){throw 'Unexpected recovery directory.'}}
    $lock=[IO.File]::Open((Join-Path $stateRoot 'transaction.lock'),'OpenOrCreate','ReadWrite','None')
    try {
        if((Get-NexusHash $journalPath)-ne $initialJournalHash -or (Get-NexusHash $ledgerPath)-ne $initialLedgerHash){throw 'Recovery state changed.'}
        Assert-NnmNativeOwnership $nnmOwnership $gameDirNative $allowed
        if($state.lastTransaction-ne $pending.id){
            Undo-NexusFiles $pending
            foreach($op in $pending.ops){if((Get-NexusHash $op.path)-ine $op.before){throw "Recovery needs review: $($op.path)"}}
            Remove-NexusRollbackBackups $stateRoot $pending
        } else {
            foreach($op in $pending.ops){if($op.backup -and !@($state.files|Where-Object{$_.PSObject.Properties['originalBackup'] -and $_.originalBackup-ieq $op.backup}).Count){Remove-NexusVerifiedBackup $stateRoot $op.backup $op.before}}
        }
        [IO.File]::Delete($journalPath)
        return [pscustomobject]@{status='Recovered';exe=$exe}
    }finally{$lock.Dispose()}
}
$otherGames = @($state.games | Where-Object { $_.exe -ine $exe -or (Get-NexusLedgerMode $_) -ne $Mode })
if ($previous.Count -gt 1) { throw 'Duplicate game ledger entries.' }
$plan = $null
$changes = @()
$legacy = @{}
$details = @()
if ($Action -eq 'Install') {
    $layer = if($ManagedNative){Get-NnmNativeHost $exe $Mode $previous -Prepare}
        elseif ($Mode -eq 'Vulkan') { Find-NexusVulkanHost -GameExe $exe -PackageVulkan $PSScriptRoot } else { Find-NexusDirectXHost -GameExe $exe -PackageVulkan $PSScriptRoot }
    $plan = Get-NexusGamePlan $exe $layer.Path $packageRoot $Mode
    if($ManagedNative -and $layer.HostItems.Count){$plan.items=@($layer.HostItems)+@($plan.items)}
    if($ManagedNative){Assert-NnmNativeOwnership $nnmOwnership $gameDirNative @($plan.items.path)}
    if ($previous.Count -and ($previous[0].config -ine $plan.config -or $previous[0].addonDir -ine $plan.addonDir)) {
        throw 'Current ReShade paths differ from the previous installation. Uninstall that ledger entry first.'
    }
    Write-Host "Game: $exe"
    Write-Host "$Mode host (borrowed, unchanged): $($layer.Path)"
    Write-Host "Compatibility evidence: $($layer.Evidence)"
    Write-Host "Config: $($plan.config)"
    Write-Host "Add-on destination: $($plan.addonDir)"
    if ($plan.effectNotice) { Write-Warning $plan.effectNotice }
    foreach ($item in $plan.items) {
        $existing = Get-NexusHash $item.path
        $record = @($state.files | Where-Object { $_.path -ieq $item.path })
        if ($record.Count -gt 1) { throw "Duplicate ownership record: $($item.path)" }
        if ($item.ini -and $existing) {
            # A player-created or player-edited configuration is never overwritten.
            if ($record.Count -and $record[0].hash -ine $existing) {
                $record[0].owned = $false
                $record[0].hash = $existing
            }
            $details += [pscustomobject]@{path=$item.path;action="Preserve";reason="Existing configuration";before=$existing;after=$existing;originalBackup=$null}
            continue
        }
        if ($existing -and $existing -ine $item.hash) {
            if (-not $record.Count -or -not $record[0].owned -or $existing -ine $record[0].hash) {
                $oldVersion = if (-not $record.Count -or (-not $record[0].owned -and $record[0].hash -eq $existing)) { Get-NexusKnownReleaseComponent $item.relative $existing } else { $null }
                if (-not $oldVersion) { throw "Conflicting file, left unchanged: $($item.path)" }
                $legacy[$item.path] = $existing
                Write-Host "  Upgrade recognized NR Nexus release component ($oldVersion) at $($item.path); original SHA-256 $existing will be backed up and restored on uninstall."
            }
        }
        if ($record.Count -and $record[0].hash -ine $item.hash -and
            @($otherGames | Where-Object { @($_.paths) -contains $item.path }).Count) {
            throw "Shared installed file belongs to another game: $($item.path). Remove its installation first."
        }
        $fileAction = if ($legacy.ContainsKey($item.path)) {'BackupUpgrade'} elseif ($existing -eq $item.hash) {'Reuse'} elseif ($existing) {'UpdateOwned'} else {'Create'}
        $reason = if ($fileAction -eq 'BackupUpgrade') { "Recognized NR Nexus release $oldVersion; back up exact original bytes for restoration" } else { $fileAction }
        $originalHash = if ($legacy.ContainsKey($item.path)) { $existing } elseif ($record.Count -and $record[0].PSObject.Properties['originalHash']) { $record[0].originalHash } else { $null }
        $originalBackup = if ($record.Count -and $record[0].PSObject.Properties['originalBackup']) { $record[0].originalBackup } else { $null }
        $details += [pscustomobject]@{path=$item.path;action=$fileAction;reason=$reason;before=$existing;after=$item.hash;originalHash=$originalHash;originalBackup=$originalBackup}
        if ($existing -ne $item.hash) { $changes += $item; Write-Host "  Install: $($item.path)" }
    }
} else {
    if (-not $previous.Count) {
        if ($structured) { throw [System.Management.Automation.ItemNotFoundException]::new('No installation ledger for this game and mode.') }
        Write-Host 'No Nexus Vulkan installation ledger for this game.'; return
    }
    $layer = [pscustomobject]@{Path=$previous[0].host;Evidence='Recorded borrowed host; will not be altered'}
    $plan = [pscustomobject]@{config=$previous[0].config;addonDir=$previous[0].addonDir}
    Write-Host "Game: $exe"
    Write-Host "$Mode host and registration will be left unchanged."
    foreach ($path in @($previous[0].paths)) {
        $record = @($state.files | Where-Object { $_.path -ieq $path })
        if ($record.Count -ne 1) { throw "Missing ownership record: $path" }
        if (@($otherGames | Where-Object { @($_.paths) -contains $path }).Count) {
            $details += [pscustomobject]@{path=$path;action='Preserve';reason='Shared reference';before=(Get-NexusHash $path);after=(Get-NexusHash $path);originalBackup=$null}
            continue
        }
        $actualHash = Get-NexusHash $path
        $original = if ($record[0].PSObject.Properties['originalHash']) { $record[0].originalHash } else { $null }
        $backup = if ($record[0].PSObject.Properties['originalBackup']) { $record[0].originalBackup } else { $null }
        $fileAction = if ($record[0].owned -and $actualHash -eq $record[0].hash) { if ($original) {'Restore'} else {'Remove'} } else {'Preserve'}
        if ($fileAction -eq 'Restore' -and (Get-NexusHash $backup) -ne $original) { throw "Original legacy backup missing or changed: $backup" }
        $after = if ($fileAction -eq 'Restore') { $original } elseif ($fileAction -eq 'Remove') { $null } else { $actualHash }
        $details += [pscustomobject]@{path=$path;action=$fileAction;reason=if ($fileAction -eq 'Preserve') {'Borrowed or changed'} else {$fileAction};before=$actualHash;after=$after;originalHash=$original;originalBackup=$backup}
        if ($record[0].owned -and (Get-NexusHash $path) -eq $record[0].hash) {
            $changes += $record[0]
            if ($record[0].PSObject.Properties['originalHash'] -and $record[0].originalHash) {
                Write-Host "  Restore original: $path (from $($record[0].originalBackup))"
            } else { Write-Host "  Remove: $path" }
        } else {
            Write-Host "  Preserve: $path"
            if ($record[0].PSObject.Properties['originalHash'] -and $record[0].originalHash) {
                Write-Warning "Player-modified legacy replacement preserved. Original backup: $($record[0].originalBackup)"
            }
        }
    }
}
if($ManagedNative){Assert-NnmNativeOwnership $nnmOwnership $gameDirNative @($details|ForEach-Object path)}
$allowedRecoveryPaths = @($details | ForEach-Object path)
if ($previous.Count) { $allowedRecoveryPaths = @($allowedRecoveryPaths + @($previous[0].paths) | Select-Object -Unique) }
if ($initialJournalHash) {
    $pending = Get-Content -Raw -LiteralPath $journalPath | ConvertFrom-Json
    if ($state.lastTransaction -ne $pending.id -and -not (Test-NexusPendingScope $pending $exe $Mode $allowedRecoveryPaths)) {
        throw 'An interrupted transaction belongs to a different game or mode. Select its original game and mode for recovery.'
    }
}
if ($structured) {
    $access = @()
    foreach ($item in $changes) {
        $access += Get-NexusPathAccess $item.path
        $access += Get-NexusPathAccess ([IO.Path]::GetDirectoryName($item.path))
    }
    $access = @($access | Sort-Object path -Unique)
    $elevationPaths = @($access | Where-Object { $_.access -eq 'NeedsPermission' })
    $blockedPaths = @($access | Where-Object { $_.access -in 'Unknown','Blocked' })
    $gameDir = [IO.Path]::GetDirectoryName($exe).TrimEnd('\') + '\'
    $shared = $Action -eq 'Install' -and (-not ($plan.addonDir.TrimEnd('\') + '\').StartsWith($gameDir,[StringComparison]::OrdinalIgnoreCase) -or -not $plan.config.StartsWith($gameDir,[StringComparison]::OrdinalIgnoreCase))
    $running = @(Get-CimInstance Win32_Process -Filter ("Name='" + [IO.Path]::GetFileName($exe).Replace("'","''") + "'") | Where-Object { $_.ExecutablePath -ieq $exe }).Count -gt 0
    $protectedProxies = @(if ($layer.PSObject.Properties["ProtectedProxies"]) { $layer.ProtectedProxies })
    $tokenData = [ordered]@{operation=$Action;mode=$Mode;exe=$exe;exeHash=(Get-NexusHash $exe);ledgerHash=$initialLedgerHash;journalHash=$initialJournalHash;host=$layer.Path;hostHash=(Get-NexusHash $layer.Path);config=$plan.config;configHash=(Get-NexusHash $plan.config);addonDir=$plan.addonDir;items=$details;shared=$shared;access=$access;protectedProxies=$protectedProxies}
    $result = [pscustomobject]@{status=if ($running -or $blockedPaths.Count) {'Conflict'} else {'Ready'};reason=if ($running) {'Close the selected game before installing or uninstalling.'} elseif ($blockedPaths.Count) {'One or more destinations are read-only or cannot be inspected.'} elseif ($initialJournalHash) {'An interrupted transaction must be recovered before this action. Refresh after recovery.'} else {''};operation=$Action;mode=$Mode;exe=$exe;host=[pscustomobject]@{path=$layer.Path;sha256=$tokenData.hostHash;action=if($ManagedNative -and $layer.PSObject.Properties['HostAction']){$layer.HostAction}else{'Reuse'};evidence=$layer.Evidence;protectedProxies=@($protectedProxies)};config=$plan.config;addonDir=$plan.addonDir;requiresElevation=($elevationPaths.Count -gt 0);elevationPaths=$elevationPaths;blockedPaths=$blockedPaths;requiresUpgrade=($legacy.Count -gt 0);requiresSharedConfirmation=$shared;recoveryPending=[bool]$initialJournalHash;items=$details;token=(Get-NexusPlanToken $tokenData)}
    if ($Action -eq 'Install' -and $plan.effectNotice -and -not $result.reason) { $result.reason = $plan.effectNotice }
    if($ManagedNative){
        $result|Add-Member -NotePropertyName startup -NotePropertyValue $(if($layer.PSObject.Properties['Startup']){$layer.Startup}else{'Normal'})
    }
    if ($request -eq 'Plan' -or $WhatIf) { return $result }
    if ($result.status -ne 'Ready') { return $result }
    if ($request -eq 'Apply' -and $ExpectedPlan -ne $result.token) { throw 'Plan changed. Refresh the preview before continuing.' }
    if ($shared -and -not $ConfirmSharedPath) { throw 'Confirm the shared add-on destination explicitly.' }
    if ($elevationPaths.Count) { $result.status = "Conflict"; $result.reason = "Current account cannot establish write access to all game-file destinations. Review the paths and filesystem permissions."; return $result }
    $Yes = $true
} elseif ($WhatIf) { Write-Host 'Preview only; nothing changed.'; return }
if (-not $initialJournalHash -and $legacy.Count -gt 0 -and -not $UpgradeExisting) {
    if ($Yes) { throw 'Legacy Nexus upgrade requires explicit -UpgradeExisting; no files changed.' }
    if ((Read-Host 'Type UPGRADE to accept replacing the listed known Nexus release files and retaining original backups') -cne 'UPGRADE') {
        Write-Host 'Cancelled; nothing changed.'; return
    }
    $UpgradeExisting = $true
}
if (-not $Yes) {
    if ((Read-Host 'Proceed? Type YES to confirm') -cne 'YES') { Write-Host 'Cancelled; nothing changed.'; return }
}
$processes = @(Get-CimInstance Win32_Process -Filter ("Name='" + [IO.Path]::GetFileName($exe).Replace("'","''") + "'") | Where-Object { $_.ExecutablePath -ieq $exe })
if ($processes.Count) { throw 'Close this game before installing or uninstalling.' }
[void][IO.Directory]::CreateDirectory($stateRoot)
$lock = [IO.File]::Open((Join-Path $stateRoot 'transaction.lock'),'OpenOrCreate','ReadWrite','None')
try {
    if ((Get-NexusHash $ledgerPath) -ne $initialLedgerHash) { throw "Installation ledger changed concurrently. Rerun to refresh preview." }
    if ((Get-NexusHash $journalPath) -ne $initialJournalHash) { throw 'Interrupted transaction state changed. Refresh the preview.' }
    if ([IO.File]::Exists($journalPath)) {
        $pending = Get-Content -Raw -LiteralPath $journalPath | ConvertFrom-Json
        $committed = if ([IO.File]::Exists($ledgerPath)) { (Get-Content -Raw -LiteralPath $ledgerPath | ConvertFrom-Json).lastTransaction } else { '' }
        if ($committed -ne $pending.id) {
            if (-not (Test-NexusPendingScope $pending $exe $Mode $allowedRecoveryPaths)) { throw 'Interrupted transaction belongs to a different game or mode.' }
            Undo-NexusFiles $pending
            Remove-NexusRollbackBackups $stateRoot $pending
        }
        [IO.File]::Delete($journalPath)
        throw 'Recovered an interrupted transaction. Run this action again to refresh the preview.'
    }
    if ($structured) {
        if ((Get-NexusHash $exe) -ne $tokenData.exeHash -or (Get-NexusHash $layer.Path) -ne $tokenData.hostHash -or
            (Get-NexusHash $plan.config) -ne $tokenData.configHash) { throw 'Game, host, or configuration changed since preview.' }
        foreach ($proxy in $protectedProxies) {
            if ((Get-NexusHash $proxy.path) -ne $proxy.sha256) { throw "Existing proxy changed since preview: $($proxy.path)" }
        }
        foreach ($detail in $details) {
            if ((Get-NexusHash (Get-NexusFullPath $detail.path)) -ne $detail.before) { throw "File changed since preview: $($detail.path)" }
        }
    }
    if($ManagedNative){
        Assert-NnmNativeOwnership $nnmOwnership $gameDirNative $allowedRecoveryPaths
        if($previous.Count -and $Action-eq 'Install' -and !$changes.Count){
            $result.status='Completed';return $result
        }
    }
    $tx = [guid]::NewGuid().ToString('N')
    $txDir = Join-Path $stateRoot "transaction-$tx"
    [void][IO.Directory]::CreateDirectory($txDir)
    $journal = [pscustomobject]@{id=$tx; exe=$exe; mode=$Mode; ops=@(); dirs=@();allowedPaths=$allowedRecoveryPaths}
    Save-NexusJson $journalPath $journal
    try {
        $mutations = 0
        foreach ($item in $changes) {
            $actual = Get-NexusHash $item.path
            if ($structured) {
                $expected = @($details | Where-Object { $_.path -ieq $item.path })
                if ($expected.Count -ne 1 -or $actual -ne $expected[0].before) { throw "File changed since preview: $($item.path)" }
            }
            $record = @($state.files | Where-Object { $_.path -ieq $item.path })
            if ($Action -eq 'Uninstall' -and $actual -ne $item.hash) { Write-Warning "Preserved changed file: $($item.path)"; continue }
            if ($legacy.ContainsKey($item.path) -and $actual -ne $legacy[$item.path]) { throw "Legacy file changed since preview: $($item.path)" }
            if ($actual -and $actual -ne $item.hash -and -not ($UpgradeExisting -and $legacy.ContainsKey($item.path)) -and
                (-not $record.Count -or -not $record[0].owned -or $actual -ne $record[0].hash)) {
                throw "File changed since preview: $($item.path)"
            }
            if($ManagedNative){Assert-NnmNativeOwnership $nnmOwnership $gameDirNative @($item.path)}
            $hostStage=$null
            if($item.PSObject.Properties['HostData']){
                $hostStage=Join-Path $txDir ('official-'+[guid]::NewGuid().ToString('N'))
                [IO.File]::WriteAllBytes($hostStage,$item.HostData);$item.source=$hostStage
            }
            try { Invoke-NexusFileMutation $state $journal $journalPath $txDir $item ($Action -eq 'Uninstall') }
            finally { if($hostStage){[IO.File]::Delete($hostStage)} }
            $mutations++
            if ($TestFailAfter -gt 0 -and $mutations -eq $TestFailAfter) { throw 'Injected test failure.' }
            if ($TestInterruptAfter -gt 0 -and $mutations -eq $TestInterruptAfter) { [Environment]::Exit(73) }
        }
        if ($Action -eq 'Install') {
            foreach ($item in $plan.items) {
                $record = @($state.files | Where-Object { $_.path -ieq $item.path })
                if ($record.Count) {
                    if (-not $item.ini) { $record[0].hash = $item.hash }
                    if ($legacy.ContainsKey($item.path)) {
                        $replacement = @($journal.ops | Where-Object { $_.path -ieq $item.path -and $_.before -eq $legacy[$item.path] })
                        if ($replacement.Count -ne 1 -or (Get-NexusHash $replacement[0].backup) -ne $replacement[0].before) { throw "Legacy backup was not verified: $($item.path)" }
                        $record[0] | Add-Member -NotePropertyName originalHash -NotePropertyValue $replacement[0].before -Force
                        $record[0] | Add-Member -NotePropertyName originalBackup -NotePropertyValue $replacement[0].backup -Force
                        $record[0].owned = $true
                        Write-Host "Original saved: $($record[0].originalBackup)"
                    }
                } else {
                    $created = @($journal.ops | Where-Object { $_.path -ieq $item.path -and -not $_.before }).Count -gt 0
                    $newRecord = [pscustomobject]@{path=$item.path; hash=$item.hash; owned=$created; originalHash=$null; originalBackup=$null}
                    if ($legacy.ContainsKey($item.path)) {
                        $replacement = @($journal.ops | Where-Object { $_.path -ieq $item.path -and $_.before -eq $legacy[$item.path] })
                        if ($replacement.Count -ne 1 -or (Get-NexusHash $replacement[0].backup) -ne $replacement[0].before) {
                            throw "Legacy backup was not verified: $($item.path)"
                        }
                        $newRecord.owned = $true
                        $newRecord.originalHash = $replacement[0].before
                        $newRecord.originalBackup = $replacement[0].backup
                        Write-Host "Original saved: $($newRecord.originalBackup)"
                    }
                    $state.files = @($state.files) + $newRecord
                }
            }
            $oldPaths = if ($previous.Count) { @($previous[0].paths) } else { @() }
            $paths = @(@($oldPaths) + @($plan.items.path) | Select-Object -Unique)
            $state.games = $otherGames +
                [pscustomobject]@{exe=$exe; mode=$Mode; config=$plan.config; addonDir=$plan.addonDir; host=$layer.Path; paths=$paths}
        } else {
            $state.games = $otherGames
            $state.files = @($state.files | Where-Object {
                $path = $_.path
                @($state.games | Where-Object { @($_.paths) -contains $path }).Count -gt 0
            })
        }
        if($ManagedNative){Assert-NnmNativeOwnership $nnmOwnership $gameDirNative $allowedRecoveryPaths}
        $state.lastTransaction = $tx
        Save-NexusJson $ledgerPath $state
        [IO.File]::Delete($journalPath)
        if ($Action -eq 'Uninstall') {
            foreach ($dir in @($state.dirs | Sort-Object Length -Descending)) {
                $prefix = $dir.TrimEnd('\') + '\'
                if (-not @($previous[0].paths | Where-Object { $_.StartsWith($prefix,[StringComparison]::OrdinalIgnoreCase) }).Count) { continue }
                if (@($state.files | Where-Object { $_.path.StartsWith($prefix,[StringComparison]::OrdinalIgnoreCase) }).Count) { continue }
                if ([IO.Directory]::Exists($dir) -and -not @(Get-ChildItem -LiteralPath $dir -Force).Count) {
                    [IO.Directory]::Delete($dir)
                }
            }
            $state.dirs = @($state.dirs | Where-Object { [IO.Directory]::Exists($_) })
            Save-NexusJson $ledgerPath $state
            foreach ($item in $changes) {
                if (-not $item.PSObject.Properties['originalHash'] -or -not $item.originalHash) { continue }
                # A fresh hash and the completed restoration receipt must both
                # match before deleting the retained pre-migration backup.
                $restored = @($journal.ops | Where-Object { $_.path -ieq $item.path -and $_.before -eq $item.hash -and $_.after -eq $item.originalHash })
                if ($restored.Count -eq 1 -and (Get-NexusHash $item.path) -eq $item.originalHash -and
                    -not @($state.files | Where-Object { $_.PSObject.Properties['originalBackup'] -and $_.originalBackup -ieq $item.originalBackup }).Count) {
                    Remove-NexusVerifiedBackup $stateRoot $item.originalBackup $item.originalHash
                }
            }
        }
        foreach ($op in @($journal.ops)) {
            if ($op.backup -and [IO.File]::Exists($op.backup) -and
                -not @($state.files | Where-Object { $_.PSObject.Properties['originalBackup'] -and $_.originalBackup -ieq $op.backup }).Count) {
                Remove-NexusVerifiedBackup $stateRoot $op.backup $op.before
            }
        }
        if ([IO.Directory]::Exists($txDir) -and -not @(Get-ChildItem -LiteralPath $txDir -Force).Count) { [IO.Directory]::Delete($txDir) }
        Write-Host "$Action completed. Existing $Mode host and registration were not modified."
        if ($structured) {
            foreach ($detail in $result.items) {
                if ($Action -eq 'Install' -and $detail.action -eq 'BackupUpgrade') {
                    $record = @($state.files | Where-Object { $_.path -ieq $detail.path })
                    $detail.originalBackup = $record[0].originalBackup
                }
                if ($Action -eq 'Uninstall' -and $detail.originalBackup) {
                    $detail | Add-Member -NotePropertyName backupRetained -NotePropertyValue ([IO.File]::Exists($detail.originalBackup))
                }
            }
            $result.status = "Completed"
            return $result
        }
    } catch {
        if ([IO.File]::Exists($journalPath)) {
            if($ManagedNative){Assert-NnmNativeOwnership $nnmOwnership $gameDirNative $allowedRecoveryPaths}
            Undo-NexusFiles $journal
            if($ManagedNative){foreach($op in $journal.ops){if((Get-NexusHash $op.path)-ine $op.before){throw "Recovery needs manual review: $($op.path)"}}}
            Remove-NexusRollbackBackups $stateRoot $journal
            [IO.File]::Delete($journalPath)
        }
        throw
    }
} finally { $lock.Dispose() }

}
if ($structured) {
    try {
        $result = Invoke-NexusManagement 3>$null 6>$null
        $result | ConvertTo-Json -Depth 16 -Compress
    } catch {
        $status = if ($_.Exception -is [System.Management.Automation.ItemNotFoundException]) { 'Missing' } else { 'Conflict' }
        [pscustomobject]@{status=$status;reason=$_.Exception.Message;operation=if ($Operation) {$Operation} else {$Action};mode=$Mode;exe=$GameExe;host=$null;config=$null;addonDir=$null;requiresElevation=$false;elevationPaths=@();blockedPaths=@();requiresUpgrade=$false;requiresSharedConfirmation=$false;items=@();token=$null;games=@()} | ConvertTo-Json -Compress -Depth 16
    }
} else { Invoke-NexusManagement }
