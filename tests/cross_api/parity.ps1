# Run the cross-API subset with the same registration, compiler input checks
# and outcome comparison as ci-core. This does not exercise native GPU paths.
[CmdletBinding()]
param(
    [string]$OutputDirectory = (Join-Path $PSScriptRoot "../../tmp/cross-api/parity/$([guid]::NewGuid().ToString('N'))"),
    [string]$VulkanIncludeDirectory,
    [string]$ShaderIncludeDirectory,
    [string]$ReShadeArchivePath,
    [string]$ReShadeV3Directory,
    [string]$ReShadeV4Directory,
    [string]$ReShadeV5Directory,
    [string]$ReShadeV6Directory,
    [string]$ReShadeUnmodifiedDirectory
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$repo = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
. (Join-Path $repo 'tests/test-support.ps1')
. (Join-Path $repo 'tools/check-release-experiment-parity.ps1') -SourceRoot $repo
$registration = Get-ReleaseParityRegistration $repo
$suites = @(Get-CrossApiParitySuites)
$options = @{ Suite=$suites; SoftwareOnly=$true; UiPreview='None' }
if ($VulkanIncludeDirectory) { $options.VulkanIncludeDirectory = $VulkanIncludeDirectory }
if ($ShaderIncludeDirectory) { $options.ShaderIncludeDirectory = $ShaderIncludeDirectory }
$saved = @{}
foreach ($name in 'CL','PATH','INCLUDE','LIB','LIBPATH','WindowsSdkDir','WindowsSDKVersion','VCToolsInstallDir','TEMP','TMP','TMPDIR') {
    $saved[$name] = [Environment]::GetEnvironmentVariable($name)
}
$outcome = 'Failed'
$output = Initialize-TestOutput $OutputDirectory
try {
    $env:TEMP = $env:TMP = $env:TMPDIR = $output
    $displayInputs = Test-CrossApiDisplayInputs $output $ReShadeArchivePath $ReShadeV3Directory $ReShadeV4Directory $ReShadeV5Directory $ReShadeV6Directory $ReShadeUnmodifiedDirectory
    if ("$env:CL" -notmatch '(?i)(?:^|\s)[/-]D\s*NR_NEXUS_TEST_WARP_ONLY(?:\s|$)') {
        $env:CL = ($env:CL + ' /DNR_NEXUS_TEST_WARP_ONLY').Trim()
    }
    $context = Get-ReleaseParityBuildContext $repo (Join-Path $repo '.local/renodx')
    $components = Test-CrossApiComponentPairs $output $registration
    if (!$ShaderIncludeDirectory) {
        # This CPU-only suite also compiles the production frontend. Generate
        # its FXC and Slang inputs once so both modes have identical headers.
        . (Join-Path $PSScriptRoot 'depth-shaders.ps1')
        $shaderInputs = [ordered]@{}
        New-CrossApiDepthShaders $output (Join-Path $repo '.local/renodx/src') (Join-Path $repo '.local/shader-tools') `
            (Join-Path $repo 'build/Release/embed_file.exe') $shaderInputs -BuildMissingTool -Sm3 -Sm4 -Sm5 -Vulkan
        $shaderInputs | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $output 'shader-inputs.json') -Encoding utf8
        $options.ShaderIncludeDirectory = $output
    }
    foreach ($mode in 'Off','On') {
        & (Join-Path $repo 'tools/run-tests.ps1') @options -DevControlMode $mode -OutputDirectory (Join-Path $output $mode)
    }
    $receipts = [ordered]@{}
    foreach ($suite in $suites) {
        $off = Join-Path $output "Off/$suite"
        $on = Join-Path $output "On/$suite"
        $pair = Assert-ReleaseParityBuildPair $suite $off $on $context
        $cases = @(foreach ($row in $registration.rows) {
            foreach ($case in $row.cases | Where-Object suite -CEQ $suite) {
                $log = "$($case.log).stdout.log"
                $result = Compare-ReleaseParityCase $row.id $case (Join-Path $off $log) (Join-Path $on $log)
                @{ row=$row.id; result=$result }
            }
        })
        if (!$cases.Count) { throw "No parity case registered for $suite." }
        $receipts[$suite] = @{ cases=$cases; ordinary=$pair.Off.executableSha256; dev=$pair.On.executableSha256 }
    }
    @{ context=$context; tests=$receipts; displayInputs=$displayInputs; components=$components } | ConvertTo-Json -Depth 10 |
        Set-Content -LiteralPath (Join-Path $output 'receipts.json') -Encoding utf8
    $outcome = 'Passed'
    Write-Host "PASS cross-API ordinary/DEV evidence=CPU+MOCK suites=$($receipts.Count) output=$output"
} finally {
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
    Complete-TestOutput $output -Outcome $outcome
}
