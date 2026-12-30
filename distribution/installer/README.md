# NR Nexus Manager

The independent Windows x64 Manager is being restored for the next Nexus release. RHI remains the recommended installation method and the manual ZIPs remain supported.

The Manager uses the Windows .NET Framework WPF stack. It discovers the local game library, displays the actual installation plan, prepares matching official assets, and invokes the existing native or Bridge installation transactions. The executable carries the installation engine and language resources, not the model files or a system-wide PowerShell installer. A private official PowerShell runtime is prepared when a compatible trusted local runtime is unavailable.

## Manager self-update / 管理器自身更新

At startup NNM checks the latest stable official GitHub Release. When **Update Manager** appears, review the target version and size, then confirm. The Manager downloads the separately published `NR-Nexus-Manager-v<version>-<source8>.exe`, verifies its official SHA-256 and size, and replaces only the current portable EXE before restarting. It retains the previous executable on failure and does not modify games, settings or cached runtimes. A manual check is also available in **Settings**. Game add-on updates remain separate.

Download only the standalone portable Manager EXE from the official release. The Manager verifies downloads against GitHub's published SHA-256 digest. The footer Wiki and Discord icons open the official help and community. In **Feedback**, edit the report and preview and select any relevant log or configuration attachments. **Save ZIP** exports the redacted bundle locally; attach it yourself to GitHub or Discord. Nothing is uploaded automatically.

NNM 启动时检查 GitHub 官方最新稳定版本，出现**更新管理器**时，核对版本和下载大小后确认。管理器下载官方独立 EXE，核验 SHA-256 与文件大小，仅替换当前便携管理器并重新启动；失败保留旧版，不影响游戏、配置及已缓存运行库。也可在**设置**中手动检查。游戏插件更新与管理器自身更新相互独立。

从官方发布页下载独立便携管理器 EXE 即可。管理器会按 GitHub 公布的 SHA-256 自动校验下载内容。管理器底部的 Wiki 与 Discord 图标可打开官方帮助与社区。选择**反馈**，编辑报告，并逐个预览、勾选需要的日志或配置附件；点击**保存 ZIP**只在本地导出脱敏包，手动在 GitHub 或 Discord 附加提交。不会自动上传。

## Community contributions / 社区贡献

Open **Compatibility** even without selecting a game. The Manager and game add-on share the same local anonymous results and pending batches. **Contribute my game results** prepares one submission of existing results from all games, with optional read-only details. No game needs to be running. Pending results can be cancelled, retried or exported; future results require another click. Contributions go to the private online inbox; unreceived results stay on your PC when offline or during service interruptions. Manual compatibility-report export and GitHub drafts remain available for a selected game.

即使未选择游戏，也可打开**兼容性**。管理器与游戏内插件共用本机匿名成果及待提交批次。点击**贡献我的游戏成果**即可准备本机各款游戏已保存的成果，可展开只读详情，无需启动游戏。待提交成果可取消、重试或导出；后续成果需再次点击贡献。成果提交至在线私有待审核区；离线或服务不可用时，未收到回执的成果仍保留在本机。选择游戏后仍可使用手工兼容性报告导出和 GitHub 草稿。

The contained WPF and database fixture is available via `tools/test-nnm-database.ps1`. It uses synthetic observations and simulated receipts; no player records are uploaded.


## Build and test

From the project root with PowerShell 7:

~~~powershell
./tools/build-game-installer.ps1 -OutputDirectory tmp/nnm/build
./tools/test-nnm-library.ps1
./tools/test-nnm-install.ps1 -OfflineAssets <verified-release-asset-folder> -PrivateRuntimeOnly
~~~

Use a fresh output directory. The installer build reports PE version and architecture, source commit and SHA-256. A release build supplies its exact source commit. The separate release executable is verified by `tools/check-nnm-release.ps1`; Full, Core and Bridge archives retain their established structures. The versioned EXE is already validated and included by the existing Release workflow, which verifies the uploaded GitHub SHA-256 and size. The self-updater reads this same official metadata; no additional release checksum or installer dependency is required.

The [versioned configuration contract](config/README.md) is shared with future consumers. The Manager does not take over installations owned by RHI. Official public RHI manifest data, if enabled, is read as a separate optional metadata source (GPL-3.0, [upstream license](https://github.com/RankFTW/RHI/blob/main/LICENSE)); no RHI implementation or database snapshot is bundled. Store artwork is shown from the player's existing local cache or its official public endpoint and is never packaged into the Manager.

The historical v2.3.0 release does not contain this executable. It is still usable with the matching separately released assets when the new Manager's compatibility path is available.

Self-update tests: `tools/test-nnm-selfupdate.ps1` exercises replacement/rollback; `tools/test-nnm-update-metadata.ps1` (Windows PowerShell, built Manager input) checks Release metadata and all 15 languages; `tools/test-nnm-update-gui.ps1` exercises the user confirmation, verified replacement and restart with two contained local fixture builds. `build-game-installer.ps1 -TestVersion` is only accepted under project `tmp/nnm`, never a source-bound release build.

The independent English pipeline preview checks visible Automation IDs and defaults without editing a game. With a fresh
contained offline fixture, pass `-PreviewPipelineVersion <exact-version> -ExpectSceneRefinements` to
`tools/test-nnm-gui.ps1 -Action Preview` for a contract containing the new Scene Feed controls. It requires all three
checkboxes to be visible in Scene data, with discovery on and both refinements off. The receipt has
`sceneRefinementsChecked=true`; review the associated screenshot separately. Omit the refinement flag for
historical contracts. `tests/run-nnm-pipeline-preview-tests.ps1` checks the receipt assertions without opening a window.
The Manager embeds all 15 language tables; this English UIA probe does not validate 15 rendered interfaces.
