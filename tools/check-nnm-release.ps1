#Requires -Version 7.1
[CmdletBinding()]
param([Parameter(Mandatory)][string]$Path,[Parameter(Mandatory)][string]$ReceiptPath,[Parameter(Mandatory)][string]$Version,[Parameter(Mandatory)][string]$Source)
$ErrorActionPreference='Stop'
$exe=Get-Item -LiteralPath $Path
$receipt=Get-Content -LiteralPath $ReceiptPath -Raw | ConvertFrom-Json -AsHashtable
if($receipt.schema -ne 1 -or $receipt.name -cne $exe.Name -or $receipt.version -cne $Version -or $receipt.source -cne $Source -or
    $receipt.length -ne $exe.Length -or $receipt.sha256 -ine (Get-FileHash -LiteralPath $exe.FullName).Hash){
    throw 'Manager release receipt differs from the executable/version/source.'
}
$bytes=[IO.File]::ReadAllBytes($exe.FullName)
if($bytes.Length -lt 128 -or [BitConverter]::ToUInt16($bytes,0) -ne 0x5a4d){throw 'Invalid Manager PE'}
$off=[BitConverter]::ToInt32($bytes,0x3c)
if($off -lt 64 -or $off -gt $bytes.Length-96 -or [BitConverter]::ToUInt32($bytes,$off) -ne 0x4550 -or
    [BitConverter]::ToUInt16($bytes,$off+4) -ne 0x8664 -or [BitConverter]::ToUInt16($bytes,$off+24) -ne 0x20b -or
    [BitConverter]::ToUInt16($bytes,$off+92) -ne 2){throw 'Manager asset must be x64 Windows GUI PE.'}
[pscustomobject]@{Path=$exe.FullName;Length=$exe.Length;Sha256=$receipt.sha256;Version=$Version;Source=$Source}