# Community upscalers · 社区超分插件

[English](#english) · [简体中文](#简体中文) · [Game results / 游戏实测](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/Game-Compatibility)

## English

For games without built-in upscaling, start with **Luma**. Check the game build and graphics API. Use only in single-player games that allow mods. Back up existing files, especially `dxgi.dll` and `version.dll`. Check both authors’ instructions before replacing a shared loader. Try one upscaler at a time and confirm it works in gameplay before enabling NR in Nexus.

| Game or family | Upstream instructions and scope | NR Nexus in-game result |
| --- | --- | --- |
| [Luma game list](https://github.com/Filoppi/Luma-Framework/wiki) | For [Unreal Engine games](https://github.com/Filoppi/Luma-Framework/wiki#unreal-engine), check **Super Resolution** separately from HDR. Extract the matching package beside the game executable. Press **Home** to check Luma and enable the available upscaler. | [Stray, DX11](releases/v1.4.1.md) · DLSS replaced FSR 3.1.2 in all 549 sampled calls. The Luma version was unrecorded. Other builds and games remain unverified here. |
| [UnityUpscalerBridge game list](https://github.com/cdozdil/UnityUpscalerBridge/blob/master/COMPATIBILITY.md) | Unity 2019+. Check **Upscales**. DLAA alone runs at native resolution. [Install the ASI and INI](https://github.com/cdozdil/UnityUpscalerBridge#install) in OptiScaler’s plugins folder or follow the standalone RTX DLSS instructions. | Unknown |
| [Gabarsolon dlss-addons](https://github.com/Gabarsolon/dlss-addons#readme) | For Watch Dogs, Need for Speed (2015), The Evil Within and others, open the game's folder and matching release in the table. Check ReShade requirements and pre-release labels. | Unknown |
| GreatDanish1026 · [RE2](https://github.com/GreatDanish1026/RE2DLSS), RE3, RE4, RE7, Village and [DMC5](https://github.com/GreatDanish1026/DMC5DLSS) | Install the game’s 2.x plugin and the REFramework build it requires. For RE2/3/7 on DX11 non-RT, choose the separate [DX11 variant](https://github.com/GreatDanish1026/RE2DLSS-DX11) for your game. | Unknown |
| GreatDanish1026 · [Stray](https://github.com/GreatDanish1026/StrayDLSS), [Life is Strange](https://github.com/GreatDanish1026/DoubleExposureDLSS), [The Dark Pictures](https://github.com/GreatDanish1026/DarkPicturesDLSS) and [more](https://github.com/GreatDanish1026?tab=repositories) | Use each game's ReShade add-on with full add-on support. [The Quarry](https://github.com/GreatDanish1026/The-Quarry---DLSS) requires DX12. [Stage Tour](https://github.com/GreatDanish1026/StageTourDLSS) uses its own loader. [RE6](https://github.com/GreatDanish1026/RE6DLSS) offers native DLAA only. | Unknown, including StrayDLSS |
| [Days Gone](https://github.com/teemupynnonen/days-gone-dlss#install) | Steam builds 19221447 and 10034136. Install ReShade 6.8+ with full add-on support and the add-on beside `DaysGone.exe`. | Unknown |

**Reviewing updates.** The [catalog](COMMUNITY_UPSCALERS.json) records source commits reviewed on 2026-12-27. Games listed are examples. Follow each author's live list for coverage and downloads. Nexus runs independently of the catalog. From the source root, run `./tools/check-community-upscalers.ps1` manually in PowerShell 7 with Git. It reads GitHub HEAD references, including Luma’s separate Wiki. For `review`, compare commits, game lists and release notes before editing the snapshot. `unchanged` covers source revisions only. Check release assets separately. An `error` leaves the check incomplete. Record Nexus results only with matching in-game evidence.

## 简体中文

游戏没有原生超分时，先查 **Luma**。核对游戏版本和图形 API，仅在允许模组的单机游戏中使用。先备份现有文件，尤其是 `dxgi.dll` 和 `version.dll`。两个安装包带有同名加载器时，先核对双方安装说明，避免直接覆盖。每次只试一个超分插件，确认进入实际游戏后超分生效，再到 Nexus 开启 NR。

| 游戏或系列 | 上游安装指引和适用范围 | NR Nexus 实机结果 |
| --- | --- | --- |
| [Luma 游戏列表](https://github.com/Filoppi/Luma-Framework/wiki) | [虚幻引擎游戏](https://github.com/Filoppi/Luma-Framework/wiki#unreal-engine)单独看 **Super Resolution** 栏，支持 HDR 的游戏未必支持超分。把对应包解压到游戏主程序旁，按 **Home** 检查 Luma 并开启可用的超分。 | [《迷失》DX11](releases/v1.4.1.md#简体中文) 中，DLSS 接管了全部 549 次 FSR 3.1.2 采样调用。当时未记录 Luma 版本，其他版本和游戏待验证。 |
| [UnityUpscalerBridge 游戏列表](https://github.com/cdozdil/UnityUpscalerBridge/blob/master/COMPATIBILITY.md) | Unity 2019 及以上。查看 **Upscales** 栏，仅支持 DLAA 时仍以原生分辨率渲染。按[安装说明](https://github.com/cdozdil/UnityUpscalerBridge#install)将 ASI 和 INI 放入 OptiScaler 的 plugins 目录，RTX 用户也可按独立 DLSS 方式安装。 | 未知 |
| [Gabarsolon dlss-addons](https://github.com/Gabarsolon/dlss-addons#readme) | 《看门狗》《极品飞车》（2015）《恶灵附身》等游戏各有独立版本。按表中对应行打开游戏目录和发布页，核对 ReShade 要求与预发布标记。 | 未知 |
| GreatDanish1026 · [生化危机 2](https://github.com/GreatDanish1026/RE2DLSS)、3、4、7、村庄与[鬼泣 5](https://github.com/GreatDanish1026/DMC5DLSS) | 安装对应游戏的 2.x 版插件及其要求的 REFramework。生化危机 2、3、7 的 DX11 非光追版需选各自的 [DX11 专版](https://github.com/GreatDanish1026/RE2DLSS-DX11)。 | 未知 |
| GreatDanish1026 · [迷失](https://github.com/GreatDanish1026/StrayDLSS)、[奇异人生](https://github.com/GreatDanish1026/DoubleExposureDLSS)、[黑相集](https://github.com/GreatDanish1026/DarkPicturesDLSS)和[其他游戏](https://github.com/GreatDanish1026?tab=repositories) | 为对应游戏安装支持完整加载项的 ReShade 和专用插件。[采石场惊魂](https://github.com/GreatDanish1026/The-Quarry---DLSS) 要求 DX12。[Stage Tour](https://github.com/GreatDanish1026/StageTourDLSS) 使用独立加载器。[生化危机 6](https://github.com/GreatDanish1026/RE6DLSS) 只提供原生分辨率 DLAA。 | 未知，含 StrayDLSS |
| [往日不再](https://github.com/teemupynnonen/days-gone-dlss#install) | 适用于 Steam 构建 19221447 和 10034136。在 `DaysGone.exe` 旁安装支持完整加载项的 ReShade 6.8 或更新版和专用插件。 | 未知 |

**复核更新。** [清单](COMMUNITY_UPSCALERS.json)记录 2026-12-27 核对的源码提交。游戏仅列举部分，完整范围和下载见作者实时目录。Nexus 运行时独立于清单。装有 Git 时，可在源码根目录用 PowerShell 7 手动运行 `./tools/check-community-upscalers.ps1`，只读取 GitHub 各仓库及 Luma 独立 Wiki 的 HEAD。遇到 `review`，对照提交、游戏列表和发布说明后再更新清单。`unchanged` 只表示源码提交未变，发布附件仍需另查。`error` 表示检查未完成。更新 Nexus 兼容结论需有对应实机证据。
