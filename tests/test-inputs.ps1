# Record inputs actually resolved by the initialized MSVC environment.
function Get-ReleaseTestLinkInputs([string[]]$Libraries) {
    foreach ($library in $Libraries) {
        if ([IO.Path]::GetExtension($library) -ine '.lib') { continue }
        if ([IO.Path]::IsPathFullyQualified($library)) {
            if (Test-Path -LiteralPath $library -PathType Leaf) { (Resolve-Path -LiteralPath $library).Path }
            continue
        }
        foreach ($path in @($env:LIB -split ';')) {
            if (!$path) { continue }
            $candidate = Join-Path $path $library
            if (Test-Path -LiteralPath $candidate -PathType Leaf) { (Resolve-Path -LiteralPath $candidate).Path; break }
        }
    }
}
function Get-ReleaseTestCompilerInputs([string[]]$DependencyFiles) {
    foreach ($file in $DependencyFiles) {
        $data = (Get-Content -LiteralPath $file -Raw | ConvertFrom-Json).Data
        @($data.Source) + @($data.Includes)
    }
}
function Get-ReleaseTestInputHashes([string[]]$Paths) {
    @($Paths | Where-Object { $_ } | ForEach-Object {
        (Resolve-Path -LiteralPath $_).Path
    } | Sort-Object -Unique | ForEach-Object {
        @{path=$_;sha256=(Get-FileHash -LiteralPath $_).Hash}
    })
}
