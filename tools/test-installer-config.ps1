# SPDX-License-Identifier: MIT
[CmdletBinding()]
param([string]$OutputRoot=(Join-Path $PSScriptRoot '../tmp/nnm/config-tests'),
      [string]$CandidateContract,[string]$CandidateVersion)
$ErrorActionPreference='Stop'; Set-StrictMode -Version Latest
$root=(Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$base=[IO.Path]::GetFullPath($OutputRoot)
if(!$base.StartsWith((Join-Path $root 'tmp')+[IO.Path]::DirectorySeparatorChar,[StringComparison]::OrdinalIgnoreCase)){throw 'Use a project tmp path.'}
[void][IO.Directory]::CreateDirectory($base)
$target=Join-Path $base ([guid]::NewGuid().ToString('N'));[void][IO.Directory]::CreateDirectory($target)
$old=@($env:TEMP,$env:TMP,$env:TMPDIR);$env:TEMP=$env:TMP=$env:TMPDIR=$target
try{
    $h=Join-Path $root 'tests/installer-config-tests.cs'
    $exe=Join-Path $target 'test.exe'
    $src=@(Get-ChildItem (Join-Path $root 'distribution/installer/config') -File -Filter '*.cs' | ForEach-Object FullName)
    $arguments=@($target)
    if($CandidateContract -or $CandidateVersion){
        if(!$CandidateContract -or !$CandidateVersion){throw 'Supply both a generated dual-version contract and its candidate version.'}
        $candidate=(Resolve-Path -LiteralPath $CandidateContract).Path
        if(!$candidate.StartsWith((Join-Path $root 'tmp')+'\',[StringComparison]::OrdinalIgnoreCase) -or [IO.Path]::GetExtension($candidate) -ne '.cs'){
            throw 'Use the generated C# contract in the project tmp directory.'
        }
        $src=@($src | Where-Object {[IO.Path]::GetFileName($_) -ne 'NnmGeneratedContract.cs'})+@($candidate)
        $arguments+=$CandidateVersion
    }
    $csc=Join-Path $env:WINDIR 'Microsoft.NET/Framework64/v4.0.30319/csc.exe'
    & $csc /nologo /langversion:5 /codepage:65001 /target:exe /r:System.Web.Extensions.dll "/out:$exe" @src $h
    if($LASTEXITCODE -ne 0){throw 'Compiler failed.'}
    & $exe @arguments | Tee-Object -FilePath (Join-Path $target 'result.txt')
    if($LASTEXITCODE -ne 0){throw "Config tests failed. $target"}
    Write-Host "Evidence: $target"
}finally{$env:TEMP=$old[0];$env:TMP=$old[1];$env:TMPDIR=$old[2]}
