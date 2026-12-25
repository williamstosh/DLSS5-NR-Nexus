[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$notesTestRoot = Split-Path $PSScriptRoot -Parent
$notesTestTool = Join-Path $notesTestRoot 'tools/get-release-notes.ps1'
$notesTestDirectory = Join-Path $notesTestRoot ('tmp/release-notes-tests-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $notesTestDirectory | Out-Null
# A tiny synthetic repository supplies real commit ranges; no project tag,
# remote endpoint or installed game is modified.
function Invoke-NotesTestGit {
    & git -C $notesTestDirectory @args
    if ($LASTEXITCODE -ne 0) { throw "Fixture Git failed: $args" }
}
function Assert-NotesTest([bool]$Condition, [string]$Message) {
    if (-not $Condition) { throw $Message }
}
Invoke-NotesTestGit init --quiet
Invoke-NotesTestGit config user.name 'Release fixture'
Invoke-NotesTestGit config user.email 'fixture@example.invalid'
Invoke-NotesTestGit config commit.gpgsign false
[IO.File]::WriteAllText((Join-Path $notesTestDirectory 'feature.txt'), 'baseline')
Invoke-NotesTestGit add feature.txt
Invoke-NotesTestGit commit --quiet -m baseline
Invoke-NotesTestGit tag v1.2.2
[IO.File]::WriteAllText((Join-Path $notesTestDirectory 'feature.txt'), 'direct feature')
Invoke-NotesTestGit commit --quiet -am 'feat: independent models without a pull request'
$notesTestDirect = (Invoke-NotesTestGit rev-parse HEAD).Trim()
Invoke-NotesTestGit commit --quiet --allow-empty -m 'Merge pull request #7 from fixture/fix'
Invoke-NotesTestGit commit --quiet --allow-empty -m 'follow-up (#7)'
$notesTestSource = (Invoke-NotesTestGit rev-parse HEAD).Trim()
$notesTestCount = 0
$notesTestPath = Join-Path $notesTestDirectory 'notes.md'
$notesTestTemplate = @'
# NR Nexus TAG — User-facing update

[English](#english) · [简体中文](#简体中文)

<!-- Previous: v1.2.2 -->

## English

### Highlights

Choose independent models for each processing pass without changing other settings.

### Validation

Targeted tests passed; the tested inputs and remaining visual scope are documented.

### Known Limitations

Cross-game image quality and long-duration stability have not yet been verified.

### Installation

Install the release ZIP with compatible ReShade and a separately obtained NVIDIA runtime.

## 简体中文

### 版本亮点

支持独立模型。

### 验证情况

定向测试通过。

### 已知限制

实机画质未测。

### 安装说明

解压安装附件。
'@
foreach ($notesTestTag in @('v1.2.3-dev.1', 'v1.2.3-rc.1', 'v1.2.3')) {
    [IO.File]::WriteAllText($notesTestPath, $notesTestTemplate.Replace('TAG', $notesTestTag))
    $notesTestResult = & $notesTestTool -Tag $notesTestTag -Repository fixture/repository -SourceRoot $notesTestDirectory -NotesPath $notesTestPath
    Assert-NotesTest ($notesTestResult.Source -ceq $notesTestSource) 'Wrong source commit'
    Assert-NotesTest ($notesTestResult.Body.Contains('Choose independent models for each processing pass')) 'Reviewed feature was omitted'
    Assert-NotesTest (-not $notesTestResult.Body.Contains("/commit/$notesTestDirect")) 'Individual commit must remain in linked history, not the release body'
    Assert-NotesTest (-not $notesTestResult.Body.Contains('/pull/7')) 'Unreviewed PR must not be appended automatically'
    Assert-NotesTest ($notesTestResult.Body.StartsWith("[English](#user-content-nr-nexus-$notesTestTag-en) · [简体中文](#user-content-nr-nexus-$notesTestTag-zh)")) 'Top navigation missing'
    Assert-NotesTest ([regex]::Matches($notesTestResult.Body, [regex]::Escape('Security Notice / 安全提醒')).Count -eq 1) 'Security notice must occur exactly once'
    Assert-NotesTest ($notesTestResult.Body.Contains('Never run untrusted PowerShell or CMD commands') -and $notesTestResult.Body.Contains('不要执行来源不明的 PowerShell 或 CMD 命令')) 'Bilingual security notice missing'
    Assert-NotesTest ([regex]::Matches($notesTestResult.Body, [regex]::Escape('[RHI](https://github.com/RankFTW/RHI/releases/latest)')).Count -eq 2) 'Bilingual notice must link the official RHI release'
    Assert-NotesTest ($notesTestResult.Body.Contains('[official GitHub Releases](https://github.com/williamstosh/DLSS5-NR-Nexus/releases)') -and $notesTestResult.Body.Contains('[GitHub 官方发布页](https://github.com/williamstosh/DLSS5-NR-Nexus/releases)')) 'Bilingual notice must link the official Nexus release page'
    foreach ($language in @('zh', 'en')) {
        $anchor = "nr-nexus-$notesTestTag-$language"
        Assert-NotesTest ([regex]::Matches($notesTestResult.Body, [regex]::Escape("<a name=`"$anchor`"></a>")).Count -eq 1) 'Explicit language anchor must occur once'
        Assert-NotesTest ($notesTestResult.Body.Contains("(#user-content-$anchor)")) 'Link must target the GitHub-prefixed anchor'
    }
    Assert-NotesTest ($notesTestResult.Body.IndexOf('## English') -lt $notesTestResult.Body.IndexOf('## 简体中文')) 'Language order changed'
    Assert-NotesTest ($notesTestResult.Body.IndexOf('### Installation') -lt $notesTestResult.Body.IndexOf('## Source / 源码')) 'Generated content displaced language blocks'
    Assert-NotesTest ([regex]::Matches($notesTestResult.Body, '(?m)^## Source / 源码$').Count -eq 1) 'Source section must occur once'
    Assert-NotesTest (-not $notesTestResult.Body.Contains('## References')) 'Release must not enumerate commit or PR history'
    Assert-NotesTest ([regex]::Matches($notesTestResult.Body, '(?m)^Source: https://github.com/fixture/repository/commit/' + $notesTestSource + '$').Count -eq 1) 'Publisher source identity line changed'
    Assert-NotesTest ([regex]::Matches($notesTestResult.Body, '\[Full Changelog\]').Count -eq 1) 'Changelog link must occur once'
    Assert-NotesTest ($notesTestResult.Body.Contains("/compare/v1.2.2...$notesTestTag")) 'Wrong changelog range'
    Assert-NotesTest (-not $notesTestResult.Body.Contains('<!-- Previous:')) 'Internal note metadata leaked'
    $notesTestCount++
}
# A release containing only a direct feature commit must work without any PR.
$notesTestResult = & $notesTestTool -Tag v1.2.3 -Repository fixture/repository -SourceRoot $notesTestDirectory -SourceCommit $notesTestDirect -NotesPath $notesTestPath
Assert-NotesTest ($notesTestResult.Body.Contains('Choose independent models for each processing pass') -and -not $notesTestResult.Body.Contains('Pull requests:')) 'No-PR release lost its reviewed feature'
$notesTestCount++
$notesTestValid = $notesTestTemplate.Replace('TAG', 'v1.2.3')
# Reviewed references in player-facing prose are preserved.
[IO.File]::WriteAllText($notesTestPath, $notesTestValid.Replace('Choose independent models for each processing pass without changing other settings.', 'Choose independent models for each processing pass without changing other settings. See [PR #7](https://github.com/fixture/repository/pull/7).'))
$notesTestResult = & $notesTestTool -Tag v1.2.3 -Repository fixture/repository -SourceRoot $notesTestDirectory -NotesPath $notesTestPath
Assert-NotesTest ([regex]::Matches($notesTestResult.Body, '/pull/7\)').Count -eq 1) 'Reviewed contribution link must remain once'
$notesTestCount++
$notesTestFailures = @(
    @{name='PR links only';text=$notesTestValid.Replace('Choose independent models for each processing pass without changing other settings.', '- [#7](https://github.com/fixture/repository/pull/7)');error='substantive'},
    @{name='placeholder';text=$notesTestValid.Replace('Choose independent models', 'TODO: choose independent models');error='placeholders'},
    @{name='missing validation';text=$notesTestValid.Replace('### Validation', '### Other');error='Validation'},
    @{name='wrong version';text=$notesTestValid.Replace('v1.2.3', 'v9.9.9');error='title'},
    @{name='duplicate generated source';text=$notesTestValid + "`n`n## Source`nExisting source";error='reserved'}
)
$notesTestNavigation = '[English](#english) · [简体中文](#简体中文)'
$notesTestChineseStart = $notesTestValid.IndexOf('## 简体中文')
$notesTestEnglishStart = $notesTestValid.IndexOf('## English')
$notesTestChinese = $notesTestValid.Substring($notesTestChineseStart)
$notesTestEnglish = $notesTestValid.Substring($notesTestEnglishStart, $notesTestChineseStart - $notesTestEnglishStart)
$notesTestPrefix = $notesTestValid.Substring(0, $notesTestEnglishStart)
$notesTestFailures += @(
    @{name='missing Chinese';text=$notesTestPrefix + $notesTestEnglish;error='block'},
    @{name='missing English';text=$notesTestPrefix + $notesTestChinese;error='block'},
    @{name='Chinese first';text=$notesTestPrefix + $notesTestChinese + "`n`n" + $notesTestEnglish;error='block'},
    @{name='duplicate Chinese';text=$notesTestValid + "`n`n" + $notesTestChinese;error='block'},
    @{name='duplicate English';text=$notesTestValid + "`n`n" + $notesTestEnglish;error='block'},
    @{name='missing navigation';text=$notesTestValid.Replace($notesTestNavigation, '');error='navigation'},
    @{name='wrong navigation order';text=$notesTestValid.Replace($notesTestNavigation, '[简体中文](#简体中文) · [English](#english)');error='navigation'},
    @{name='wrong navigation anchor';text=$notesTestValid.Replace('](#english)', '](#English)');error='navigation'},
    @{name='duplicate navigation';text=$notesTestValid + "`n`n$notesTestNavigation";error='navigation'},
    @{name='navigation below prose';text=$notesTestValid.Replace($notesTestNavigation, "Reviewed introductory prose.`n`n$notesTestNavigation");error='navigation'}
)
$notesTestSections = @(
    @{heading='版本亮点';body='支持独立模型。'},
    @{heading='验证情况';body='定向测试通过。'},
    @{heading='已知限制';body='实机画质未测。'},
    @{heading='安装说明';body='解压安装附件。'},
    @{heading='Highlights';body='Choose independent models for each processing pass without changing other settings.'},
    @{heading='Validation';body='Targeted tests passed; the tested inputs and remaining visual scope are documented.'},
    @{heading='Known Limitations';body='Cross-game image quality and long-duration stability have not yet been verified.'},
    @{heading='Installation';body='Install the release ZIP with compatible ReShade and a separately obtained NVIDIA runtime.'}
)
foreach ($section in $notesTestSections) {
    $heading = '### ' + $section.heading
    $notesTestFailures += @{name="missing $heading";text=$notesTestValid.Replace($heading, '### Other');error=$section.heading}
    $notesTestFailures += @{name="duplicate $heading";text=$notesTestValid.Replace($heading, "$heading`n`n$($section.body)`n`n$heading");error=$section.heading}
    $notesTestFailures += @{name="wrong level $heading";text=$notesTestValid.Replace($heading, '#' + $heading);error=$section.heading}
    $notesTestFailures += @{name="comment heading $heading";text=$notesTestValid.Replace($heading, "<!-- $heading -->");error=$section.heading}
    $notesTestFailures += @{name="inline heading $heading";text=$notesTestValid.Replace($heading, "Text $heading");error=$section.heading}
    foreach ($content in @('', '- [A sufficiently long link label](https://example.invalid)', 'https://example.invalid/long-description', '#### A sufficiently long subsection title', '<!-- A sufficiently long review comment -->', '[Long reference label][ref]', '[ref]: https://example.invalid', ('```text' + "`nExample text is not a reviewed result`n" + '```'))) {
        $notesTestFailures += @{name="no prose $heading : $content";text=$notesTestValid.Replace($section.body, $content);error='substantive'}
    }
    foreach ($placeholder in @('TODO', 'TBD', 'PLACEHOLDER', '待补充', '待填写', '占位符')) {
        $notesTestFailures += @{name="placeholder $heading : $placeholder";text=$notesTestValid.Replace($section.body, $placeholder);error='placeholders'}
    }
    if ($section.heading -match '^[A-Za-z]') {
        $notesTestFailures += @{name="short English $heading";text=$notesTestValid.Replace($section.body, 'None');error='substantive'}
    }
}
foreach ($reserved in @('Source', 'Source / 源码', '源码', 'References', 'References / PR 与 Commit 记录', 'PR 与 Commit 记录', 'Changelog', 'Full Changelog', '更新日志')) {
    $notesTestFailures += @{name="reserved $reserved";text=$notesTestValid + "`n`n## $reserved`n`nReviewed text.";error='reserved'}
}
$notesTestFailures += @{name='manual changelog link';text=$notesTestValid + "`n`n[Full Changelog](https://example.invalid)";error='reserved'}
$notesTestFailures += @{name='manual short changelog link';text=$notesTestValid + "`n`n[Changelog](https://example.invalid)";error='reserved'}
$notesTestFailures += @{name='manual source line';text=$notesTestValid + "`n`nSource: https://example.invalid";error='reserved'}
$notesTestFailures += @{name='missing Previous';text=$notesTestValid.Replace('<!-- Previous: v1.2.2 -->', '');error='Previous'}
$notesTestFailures += @{name='duplicate Previous';text=$notesTestValid + "`n<!-- Previous: v1.2.2 -->";error='Previous'}
foreach ($optional in @('新增功能与改进', '修复内容', 'Features & Improvements', 'Fixes')) {
    $insertBefore = if ($optional -match '[\p{IsCJKUnifiedIdeographs}]') { '### 安装说明' } else { '### Installation' }
    $optionalBody = if ($optional -match '[\p{IsCJKUnifiedIdeographs}]') { '修复切换问题。' } else { 'Fixed model switching for independent passes.' }
    $withOptional = $notesTestValid.Replace($insertBefore, "### $optional`n`n$optionalBody`n`n$insertBefore")
    [IO.File]::WriteAllText($notesTestPath, $withOptional)
    & $notesTestTool -Tag v1.2.3 -Repository fixture/repository -SourceRoot $notesTestDirectory -NotesPath $notesTestPath | Out-Null
    $notesTestCount++
    $notesTestFailures += @{name="duplicate optional $optional";text=$withOptional.Replace("### $optional", "### $optional`n`n$optionalBody`n`n### $optional");error=$optional}
    $notesTestFailures += @{name="empty optional $optional";text=$withOptional.Replace($optionalBody, '');error='substantive'}
}
foreach ($extra in @(
    @{heading='迁移说明';body='无需迁移配置。';before='### 安装说明'},
    @{heading='Compatibility';body='Existing configuration remains compatible.';before='### Installation'}
)) {
    $withExtra = $notesTestValid.Replace($extra.before, "### $($extra.heading)`n`n$($extra.body)`n`n$($extra.before)")
    [IO.File]::WriteAllText($notesTestPath, $withExtra)
    & $notesTestTool -Tag v1.2.3 -Repository fixture/repository -SourceRoot $notesTestDirectory -NotesPath $notesTestPath | Out-Null
    $notesTestCount++
    $notesTestFailures += @{name="duplicate extra $($extra.heading)";text=$withExtra.Replace("### $($extra.heading)", "### $($extra.heading)`n`n$($extra.body)`n`n### $($extra.heading)");error='Duplicate'}
    $notesTestFailures += @{name="empty extra $($extra.heading)";text=$withExtra.Replace($extra.body, '');error='substantive'}
}
foreach ($foreign in @(
    @{heading='Highlights';before='### 安装说明'},
    @{heading='版本亮点';before='### Installation'}
)) {
    $notesTestFailures += @{name="wrong language required $($foreign.heading)";text=$notesTestValid.Replace($foreign.before, "### $($foreign.heading)`n`nReviewed change description text.`n`n$($foreign.before)");error='Unexpected'}
}
# Short Chinese prose is valid; headings in comments/examples do not create duplicates.
foreach ($validText in @(
    $notesTestValid.Replace('支持独立模型。', '独立模型。'),
    $notesTestValid.Replace('实机画质未测。', '无已知新增限制。'),
    $notesTestValid.Replace($notesTestNavigation, "<!-- Fill both language blocks. -->`n<!-- Keep generated sections out. -->`n`n$notesTestNavigation"),
    $notesTestValid.Replace($notesTestNavigation, '').Replace('<!-- Previous: v1.2.2 -->', "<!-- Previous: v1.2.2 -->`n`n$notesTestNavigation"),
    ($notesTestValid + "`n`n<!-- ## English`n### Highlights -->"),
    ($notesTestValid + "`n`n" + '```markdown' + "`n## English`n### Highlights`n" + '```')
)) {
    [IO.File]::WriteAllText($notesTestPath, $validText)
    & $notesTestTool -Tag v1.2.3 -Repository fixture/repository -SourceRoot $notesTestDirectory -NotesPath $notesTestPath | Out-Null
    $notesTestCount++
}
foreach ($notesTestFailure in $notesTestFailures) {
    [IO.File]::WriteAllText($notesTestPath, $notesTestFailure.text)
    $notesTestCaught = $false
    try { & $notesTestTool -Tag v1.2.3 -Repository fixture/repository -SourceRoot $notesTestDirectory -NotesPath $notesTestPath | Out-Null }
    catch {
        Assert-NotesTest ($_.Exception.Message.Contains($notesTestFailure.error)) "Unexpected error for $($notesTestFailure.name): $_"
        $notesTestCaught = $true
    }
    Assert-NotesTest $notesTestCaught "Invalid notes accepted: $($notesTestFailure.name)"
    $notesTestCount++
}
$notesTestCaught = $false
try { & $notesTestTool -Tag v1.2.3 -Repository fixture/repository -SourceRoot $notesTestDirectory | Out-Null }
catch { Assert-NotesTest ($_.Exception.Message.Contains('Release notes missing')) 'Missing-file error is unclear'; $notesTestCaught=$true }
Assert-NotesTest $notesTestCaught 'Missing notes must not fall back to PR-only publication'
$notesTestCount++
[IO.File]::WriteAllText($notesTestPath, $notesTestValid.Replace('Previous: v1.2.2', 'Previous: none'))
$notesTestResult = & $notesTestTool -Tag v1.2.3 -Repository fixture/repository -SourceRoot $notesTestDirectory -NotesPath $notesTestPath
Assert-NotesTest ($notesTestResult.Body.Contains('/commits/v1.2.3') -and -not $notesTestResult.Body.Contains('/compare/')) 'First release must link its history without inventing a previous tag'
$notesTestCount++
# An empty range has no references, but still has source identity and history.
[IO.File]::WriteAllText($notesTestPath, $notesTestValid)
$notesTestBaseline = (Invoke-NotesTestGit rev-parse v1.2.2).Trim()
$notesTestResult = & $notesTestTool -Tag v1.2.3 -Repository fixture/repository -SourceRoot $notesTestDirectory -SourceCommit $notesTestBaseline -NotesPath $notesTestPath
Assert-NotesTest (-not $notesTestResult.Body.Contains('## References')) 'Empty commit range must not invent references'
$notesTestCount++
foreach ($previous in @('v9.9.9', 'v1.2.3')) {
    if ($previous -eq 'v1.2.3') { Invoke-NotesTestGit tag v1.2.3 }
    [IO.File]::WriteAllText($notesTestPath, $notesTestValid.Replace('Previous: v1.2.2', "Previous: $previous"))
    $caught = $false
    try { & $notesTestTool -Tag v1.2.3 -Repository fixture/repository -SourceRoot $notesTestDirectory -NotesPath $notesTestPath | Out-Null }
    catch { Assert-NotesTest ($_.Exception.Message.Contains('Previous')) "Unexpected Previous error: $_"; $caught=$true }
    Assert-NotesTest $caught 'Invalid Previous accepted'
    $notesTestCount++
}
# A real divergent tag cannot be used as the previous release.
Invoke-NotesTestGit checkout --quiet --orphan divergent
Invoke-NotesTestGit commit --quiet --allow-empty -m divergent
Invoke-NotesTestGit tag v1.1.0
[IO.File]::WriteAllText($notesTestPath, $notesTestValid.Replace('Previous: v1.2.2', 'Previous: v1.1.0'))
$caught = $false
try { & $notesTestTool -Tag v1.2.3 -Repository fixture/repository -SourceRoot $notesTestDirectory -SourceCommit $notesTestSource -NotesPath $notesTestPath | Out-Null }
catch { Assert-NotesTest ($_.Exception.Message.Contains('must precede')) "Unexpected ancestry error: $_"; $caught=$true }
Assert-NotesTest $caught 'Non-ancestor Previous accepted'
$notesTestCount++
Write-Host "Release notes tests passed: $notesTestCount; real synthetic commit ranges, no network or project-tag mutation"
