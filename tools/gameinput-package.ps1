# SPDX-License-Identifier: MIT
# Stage Microsoft's unchanged, pinned x86/x64 GameInput redistributable.
# Every candidate carries its own private pair and original notices.
function Get-GameInputLock([string]$Root) {
    $lock = Get-Content -LiteralPath (Join-Path $Root 'host/gameinput-lock.json') -Raw | ConvertFrom-Json
    if ($lock.schema -ne 1 -or (Get-FileHash -LiteralPath (Join-Path $Root $lock.header.path)).Hash -cne $lock.header.sha256) {
        throw 'The GameInput API header differs from the source lock.'
    }
    return $lock
}
function Install-GameInputBuild {
    param([string]$Root,[string]$OutputDirectory,[string]$SourceArchive)
    . (Join-Path $PSScriptRoot 'project-paths.ps1')
    $output = Resolve-NexusProjectPath -Root $Root -Path $OutputDirectory
    $lock = Get-GameInputLock $Root
    $cache = Resolve-NexusProjectPath -Root $Root -Path ".local/gameinput/$($lock.version)"
    $temp = Resolve-NexusBuildTemp -Root $Root -Preferred $env:TMPDIR
    [void][IO.Directory]::CreateDirectory($temp)
    $previous=@($env:TEMP,$env:TMP,$env:TMPDIR)
    try {
        $env:TEMP=$env:TMP=$env:TMPDIR=$temp
        [void][IO.Directory]::CreateDirectory($cache)
        $archive=Join-Path $cache "microsoft.gameinput.$($lock.version).nupkg"
        if (-not (Test-Path -LiteralPath $archive -PathType Leaf)) {
            $download=Join-Path $temp ("gameinput-"+[guid]::NewGuid().ToString('N')+'.nupkg')
            try {
                if($SourceArchive){Copy-Item -LiteralPath (Resolve-Path -LiteralPath $SourceArchive).Path -Destination $download}
                else{Invoke-WebRequest -Uri $lock.url -OutFile $download}
                if((Get-FileHash -LiteralPath $download).Hash -cne $lock.archiveSha256){throw 'GameInput archive SHA-256 mismatch.'}
                [IO.File]::Move($download,$archive)
            }finally{
                if(Test-Path -LiteralPath $download){[IO.File]::Delete($download)}
            }
        }
        if((Get-FileHash -LiteralPath $archive).Hash -cne $lock.archiveSha256){throw 'GameInput cached archive differs from its lock.'}
        $zip=[IO.Compression.ZipFile]::OpenRead($archive)
        try {
            foreach($row in $lock.files.PSObject.Properties) {
                $destination=Resolve-NexusProjectPath -Root $Root -Path (Join-Path $output $row.Name)
                if($row.Value.PSObject.Properties['source']){
                    $bytes=[IO.File]::ReadAllBytes((Join-Path $Root $row.Value.source))
                }else{
                    $entry=$zip.GetEntry($row.Value.entry)
                    if(!$entry){throw "Missing GameInput archive entry: $($row.Value.entry)"}
                    $stream=$entry.Open()
                    try{$bytes=[byte[]]::new($entry.Length);$stream.ReadExactly($bytes,0,$bytes.Length)}
                    finally{$stream.Dispose()}
                }
                if([Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($bytes)) -cne $row.Value.sha256){
                    throw "GameInput source differs: $($row.Name)"
                }
                [void][IO.Directory]::CreateDirectory((Split-Path -Parent $destination))
                if(!(Test-Path -LiteralPath $destination) -or (Get-FileHash -LiteralPath $destination).Hash -cne $row.Value.sha256){
                    [IO.File]::WriteAllBytes($destination,$bytes)
                }
            }
        }finally{$zip.Dispose()}
        return $lock
    }finally{$env:TEMP=$previous[0];$env:TMP=$previous[1];$env:TMPDIR=$previous[2]}
}
function Read-GameInputBuild([string]$Root,[string]$OutputDirectory) {
    $lock=Get-GameInputLock $Root
    $files=[ordered]@{}
    foreach($row in $lock.files.PSObject.Properties){
        $path=Join-Path $OutputDirectory $row.Name
        if(!(Test-Path -LiteralPath $path -PathType Leaf)){throw "Missing candidate GameInput file: $($row.Name)"}
        $bytes=[IO.File]::ReadAllBytes($path)
        if([Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($bytes)) -cne $row.Value.sha256){
            throw "Candidate GameInput file differs from source lock: $($row.Name)"
        }
        $files[$row.Name]=$bytes
    }
    return [pscustomobject]@{version=$lock.version;archiveSha256=$lock.archiveSha256;files=$files}
}
