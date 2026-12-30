function Write-ReleaseTestCompilerReceipt([string]$Path, [string[]]$Inputs, [string[]]$Dependencies, [string[]]$Arguments) {
    $compiler = (Get-Command cl.exe -CommandType Application).Path
    @{
        inputs=@(Get-ReleaseTestInputHashes $Inputs)
        dependencies=@(Get-ReleaseTestInputHashes $Dependencies)
        arguments=@(Get-ReleaseTestInputHashes $Arguments)
        compiler=$compiler
        compilerSha256=(Get-FileHash -LiteralPath $compiler).Hash
        compilerEnvironment=@{CL=$env:CL;_CL_=$env:_CL_;INCLUDE=$env:INCLUDE;LIB=$env:LIB}
    } | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath $Path -Encoding utf8
}
