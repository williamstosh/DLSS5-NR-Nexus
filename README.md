<h1 align="center"><img src="docs/images/logo.svg" alt="NR-Nexus" width="680"></h1>

<!-- github-badges:start -->
<p align="center">
  <a href="https://github.com/williamstosh/DLSS5-NR-Nexus"><img src="https://img.shields.io/github/stars/williamstosh/DLSS5-NR-Nexus?style=for-the-badge&amp;logo=github&amp;label=Stars&amp;color=007ec6" alt="Star NR Nexus on GitHub"></a>
  <a href="https://github.com/williamstosh/DLSS5-NR-Nexus/releases"><img src="https://img.shields.io/github/downloads/williamstosh/DLSS5-NR-Nexus/total?style=for-the-badge&amp;logo=github&amp;label=Downloads&amp;color=007ec6" alt="NR Nexus Downloads"></a>
  <a href="https://github.com/williamstosh/DLSS5-NR-Nexus/releases/latest"><img src="https://img.shields.io/github/v/release/williamstosh/DLSS5-NR-Nexus?style=for-the-badge&amp;logo=github&amp;label=Release&amp;color=007ec6" alt="Download the latest NR Nexus release"></a>
  <a href="https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/Compatibility#gpu-compatibility"><img src="https://img.shields.io/badge/GPU-RTX%2020%E2%80%9350-76B900?style=for-the-badge&amp;logo=nvidia&amp;logoColor=white" alt="RTX 20–50 Series GPU compatibility"></a>
  <a href="https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/Compatibility#en-legacy-bridge"><img src="https://img.shields.io/badge/API-DirectX%20%C2%B7%20OpenGL%20%C2%B7%20Vulkan-007ec6?style=for-the-badge" alt="DirectX, OpenGL, Vulkan — early APIs via compatible wrappers"></a>
  <a href="https://discord.com/channels/1408098019194310818/1543796222475767918/threads/1571133175827271833"><img src="https://img.shields.io/badge/Join%20us-on%20Discord-5865F2?style=for-the-badge&amp;logo=discord&amp;logoColor=white" alt="Open the NR Nexus discussion on Discord"></a>
</p>
<!-- github-badges:end -->

[English](#english) · [简体中文](#简体中文)

[Download latest stable / 下载最新正式版](https://github.com/williamstosh/DLSS5-NR-Nexus/releases/latest) · [Player Wiki / 玩家 Wiki](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki)

⚠️ **Security Notice / 安全提醒**

Beware of phishing and fake fixes in GitHub comments, Discord messages, and DMs. Never run untrusted PowerShell or CMD commands, especially those that download and execute remote scripts. Download NR Nexus through [RHI](https://github.com/RankFTW/RHI/releases/latest) or the [official GitHub Releases](https://github.com/williamstosh/DLSS5-NR-Nexus/releases). Verify any preview builds with the project maintainer. Please report suspicious messages to us.

请警惕 GitHub 评论、Discord 消息及私信中的钓鱼链接和虚假修复方案。不要执行来源不明的 PowerShell 或 CMD 命令，尤其是下载并直接运行远程脚本的命令。请通过 [RHI](https://github.com/RankFTW/RHI/releases/latest) 或 [GitHub 官方发布页](https://github.com/williamstosh/DLSS5-NR-Nexus/releases) 获取 NR Nexus，预览版请向项目维护者核实。发现可疑消息，请及时向我们举报。

## English

NR Nexus enhances compatible PC games through [ReShade](https://reshade.me/) with NVIDIA DLSS Neural Rendering, super resolution and frame generation. It is built on [RenoDX](https://github.com/clshortfuse/renodx).

<a id="en-index"></a>

[Features](#en-features) · [Compare images](#en-comparisons) · [Install](#en-install) · [Compatibility](#en-compatibility) · [Player Wiki](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki) · [Developer build](#en-build)

<a id="en-features"></a>
### Core features

| Feature | What it does for you |
| --- | --- |
| **DLSS Neural Rendering (NR)** | Improve lighting, colour and detail; combine up to four passes with independent models, styles and working resolutions on compatible paths. |
| **Frame generation** | Add smoother motion independently of NR. Choose NVIDIA VFG, XeSS-FG, DLSS-G, Frayxel-FG or AMD FSR FG, with fixed multipliers and automatic/dynamic modes where supported. Frayxel-FG offers enhanced HUD protection; VFG Medium/High offer an optional optimized DirectML backend. [Guide](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/User-Guide#en-frame-generation). |
| **DLSS Super Resolution / DLAA** | Improve performance or antialiasing; adjust native DLSS or replace supported FSR/XeSS upscalers. Bridge also supports Present SR from a lower game resolution to a larger output, using compatible Scene Feed motion and depth. |
| **RTX VSR** | Upscale or reduce blur in the finished game image, including compatible games without their own upscaler. |
| **SDR to HDR** | Convert SDR games with RenoFX, RenoFX + HAnS, or NVIDIA TrueHDR, with automatic HDR10/scRGB output selection; works independently of NR. [Guide](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/User-Guide#en-sdr-hdr). |
| **NVIDIA Reflex** | Reduce input latency and manage frame limits with supported frame-generation paths. |
| **Presets & monitor** | Start with Lite, Balanced or Max, save personal profiles and check real-time performance. |
| **Cross-API & 32-bit games** | A separate 64-bit Carrier brings compatible NR, SR, VSR, FG and HDR to older games and 32-bit renderers. Follow the game’s display mode or force borderless fullscreen. |

**New in v3.0.0.** Start with one [pipeline profile](docs/USER_GUIDE.md#en-game-preset) for NR, [DLSS Super Resolution](docs/USER_GUIDE.md#en-unified-sr), [Scene Feed](docs/USER_GUIDE.md#en-scene-feed) and [frame generation](docs/USER_GUIDE.md#en-frame-generation). Balanced is the starting point for a compatible new setup. Upgrades keep your settings. The [new settings center](docs/USER_GUIDE.md#en-uiux) adds a controller-friendly floating window, responsive ReShade panel and Layer View for actual consumed inputs. Overview/Upscaling show actual input/output dimensions. F10 supports 19 selectable metrics and saved named layouts. Scene Feed knowledge and anonymous contribution work across games. Real-game menu, Layer View and matched display times have been checked in selected setups; see the [v3.0.0 Release](https://github.com/williamstosh/DLSS5-NR-Nexus/releases/tag/v3.0.0) for evidence and limits.

<a id="en-comparisons"></a>
### In-game comparisons

Click a picture for the interactive OFF/ON comparison. [More scenes](https://williamstosh.github.io/DLSS5-NR-Nexus/compare/). HDR-capable environments can show the Ultra HDR captures in HDR.

<!-- game-compare:en:start -->

The Witcher 3 — Novigrad · Hierarch Square

[![The Witcher 3 — Novigrad · Hierarch Square — Interactive Comparison](docs/compare/assets/3-30347b3fdd/scene-35e7d20e1c/becc86134f6282d0/revisions/f981db53b9bdfc60/readme.jpg)](https://williamstosh.github.io/DLSS5-NR-Nexus/compare/#scene=3-30347b3fdd%2Fscene-35e7d20e1c%2Fbecc86134f6282d0)

The Witcher 3 — Velen · Crookback Bog

[![The Witcher 3 — Velen · Crookback Bog — Interactive Comparison](docs/compare/assets/3-30347b3fdd/scene-4d71462ab3/9d0c90e0d157a5f5/revisions/4a669953bd50b99f/readme.jpg)](https://williamstosh.github.io/DLSS5-NR-Nexus/compare/#scene=3-30347b3fdd%2Fscene-4d71462ab3%2F9d0c90e0d157a5f5)

<!-- game-compare:en:end -->

<a id="en-interface"></a>
Six settings pages, eight themes and 15 languages; embedded ReShade or Ctrl+F12 floating window, GameInput devices with seven action combinations, and 19 customizable F10 metrics with named layouts. See the [player guide](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/User-Guide#en-uiux).

![v3.0.0 actual Stray overview](docs/images/releases/v3.0.0/expanded/overview-f10-en.webp)

<details>
<summary>Explore themes, controllers, F10 and the knowledge pipeline</summary>

![Eight themes](docs/images/releases/v3.0.0/expanded/themes-en.png)

![Eight themes: actual rendered interface preview, synthetic inputs](docs/images/releases/v3.0.0/expanded/themes-rendered.webp)

![Controller layout engineering preview](docs/images/releases/v3.0.0/expanded/controller-layouts-preview.png)

![Standalone F10 actual game monitor](docs/images/releases/v3.0.0/expanded/monitor-f10-en.webp)

![Custom monitor layout rendered preview](docs/images/releases/v3.0.0/expanded/monitor-diy-edit-wide.png)

![Knowledge pipeline](docs/images/releases/v3.0.0/expanded/knowledge-pipeline-en.png)

</details>

<a id="en-install"></a>
### Install & get started

| Method | Steps |
| --- | --- |
| **RHI (recommended)** | [Download RHI](https://github.com/RankFTW/RHI/releases/latest); enable **Settings → General → Updates → Get beta updates → On** for the [latest beta](https://github.com/RankFTW/rhi-beta/releases). Select your game, **Neural Rendering → Method → NR Nexus**, keep **NR Nexus Version** on **Latest**, then **Install Neural Rendering**. RHI installs ReShade if needed and [RHI 2.9.7.7](https://github.com/RankFTW/RHI/releases/tag/RHI-2.9.7.7) or newer matches supported Bridge routes, including stable releases. |
| **NR Nexus Manager (NNM)** | [Download the portable Windows x64 EXE](https://github.com/williamstosh/DLSS5-NR-Nexus/releases/latest#release-assets). NNM discovers your local games, recommends the correct installation route, prepares the required official components, and manages per-game settings before launch. Initial downloads use matching release assets verified against GitHub’s published SHA-256 digest; cached runtimes are reused. No separate PowerShell installation is required. |

Advanced users: [manual installation and Bridge guide](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/User-Guide#en-install).

Open ReShade with **Home** (usually), then **Add-ons → NR Nexus**. Start with Balanced; compare NR with **F6**, toggle frame generation with **F7**, and open the monitor with **F10** (fresh-install defaults). Existing key bindings remain unchanged. With the separate Bridge, press **Ctrl+Shift+Home** to switch control to or from its Carrier menu.

<a id="en-compatibility"></a>
<a id="en-gpu"></a>
### Compatibility

**v3.0.0** supports these Cross-API routes on Windows x64. GPU and runtime requirements vary by feature.

| Game renderer | Installation route |
| --- | --- |
| 64-bit DX11 / DX12 / Vulkan | Standard in-process Nexus |
| 32- or 64-bit DX9 / 9Ex, DX10 / 10.1, OpenGL (WGL); 32-bit DX11 / DX12 / Vulkan | Same-version Full + Bridge → 64-bit Carrier |
| DX8, DX1–7-era Direct3D / DirectDraw, Glide | Compatible wrapper to a supported renderer → Bridge; DX8 options include d3d8to9, DXVK and dgVoodoo2 |

[![Cross-API and 32-bit rendering routes](https://raw.githubusercontent.com/wiki/williamstosh/DLSS5-NR-Nexus/images/releases/v2.3.0/bridge-architecture-en.png)](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/Compatibility#en-legacy-bridge)

Use [RHI 2.9.7.7 or newer](https://github.com/RankFTW/RHI/releases/tag/RHI-2.9.7.7) for supported Bridge routes, or NNM. Advanced users can use the [manual Bridge setup](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/User-Guide#en-bridge-preview). The manual installer accepts the game EXE, recommends a supported converter if needed, and installs it with the matching Bridge in one operation. For [Source games with DX9 and Vulkan](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/User-Guide#en-source-renderers), match the install to the renderer you launch. The compatibility table records the tested routes and limits; not every game and early API version has been individually validated.

- [GPU & feature compatibility](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/Compatibility#english)
- [Game compatibility & community results](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/Game-Compatibility#english)
- [Version updates and measurements](https://github.com/williamstosh/DLSS5-NR-Nexus/releases)

<a id="en-feedback"></a>
### Help & feedback

Consult the [player Wiki](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki) or [open an issue](https://github.com/williamstosh/DLSS5-NR-Nexus/issues) with the game, GPU/driver, Nexus version, settings and reproduction steps.

<a id="en-sources"></a>
### Credits & license

NR Nexus is built on the work of the following developers and communities. These links distinguish project foundations, adapted implementations, research and SDKs; they do not imply that every referenced project's code is incorporated.

- **Project foundations:** [ReShade](https://reshade.me/) (Patrick Mours and contributors), [RenoDX](https://github.com/clshortfuse/renodx) (Carlos Lopez Jr.) and [Lecram's V8.5 RC10 source](https://github.com/Yukikaze20170315/RenoDX-DLSS5-Generic/tree/v8.5dev).
- **Neural rendering and cross-API integration:** Hussain Abdullah's [GITC-Uplift](https://github.com/ghostinthecamera/GITC-Uplift), [DLSS5 ReShade AIO](https://github.com/kibblerz/DLSS5-Reshade-AIO) and [DLSS5 Feeder](https://github.com/jlrouzies-fr/DLSS5-Feeder) informed model selection, resource transport and compatibility.
- **Scene Feed and community knowledge:** Michael Robles' [MFG Unlocker](https://github.com/dashdogy/MFG-Unlocker), ImDreamt's [RenoDX MFG Unlock](https://github.com/mavismmg/MFGAdaUnlock-RenoDx), Filippo Tarpini's [Luma Framework](https://github.com/Filoppi/Luma-Framework), GreatDanish's [VisageDLSS](https://github.com/GreatDanish1026/VisageDLSS) and Scott Dinwiddie's [StrayDLSS](https://github.com/GreatDanish1026/StrayDLSS), Gabarsolon's [DLSS Addons](https://github.com/Gabarsolon/dlss-addons) and [Unity Upscaler Bridge](https://github.com/cdozdil/UnityUpscalerBridge). These supply adapted scene-data code, game-specific observations and research references.
- **Frame generation and HDR:** shiquc's [Frayxel](https://github.com/shiquc/Frayxel-Frame-Generation), [Veyra-NRVideo](https://github.com/Likely7/Veyra-NRVideo), and Carlos Lopez's [RenoFX HDR Toolkit and HAnS](https://github.com/clshortfuse/renofx).
- **Vendor SDKs:** [NVIDIA DLSS](https://github.com/NVIDIA/DLSS), [Streamline](https://github.com/NVIDIA-RTX/Streamline), [Maxine VFX / TrueHDR](https://pypi.nvidia.com/nvidia-vfx/), [Intel XeSS and XeLL](https://github.com/intel/xess), and [AMD FidelityFX](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK).
- **Monitoring and interaction:** [PresentMon](https://github.com/GameTechDev/PresentMon), Omar Cornut's [Dear ImGui](https://github.com/ocornut/imgui), [Microsoft GameInput](https://www.nuget.org/packages/Microsoft.GameInput/4.1.327), [Kenney Input Prompts](https://kenney.nl/assets/input-prompts), [SDL](https://github.com/libsdl-org/SDL), [Special K](https://github.com/SpecialKO/SpecialK) and [Prism NR](https://github.com/ChefDavid0815/prism-nr).
- **Installation and legacy graphics:** [RHI](https://github.com/RankFTW/RHI), [DXVK](https://github.com/doitsujin/dxvk), Dege's [dgVoodoo2](https://github.com/dege-diosg/dgVoodoo2) and Patrick Mours' [d3d8to9](https://github.com/crosire/d3d8to9).

[Original source history](https://github.com/williamstosh/RenoDX-DLSS5-Generic) · [MIT license](LICENSE) · [Full third-party notices](THIRD_PARTY_NOTICES.md) · [Scene Feed data notices](database/THIRD_PARTY_NOTICES.md). This is an independent, unofficial project. Third-party SDKs, models and adapted works retain their respective license terms, including Luma's non-commercial terms for attributed material.

<a id="en-build"></a>
### Developer build

Windows x64, Git, PowerShell 7, Visual Studio 2022 C++ tools (MSVC 14.44, CMake), Windows SDK 10.0.26100.0.

```powershell
git clone --branch dev https://github.com/williamstosh/DLSS5-NR-Nexus.git
cd DLSS5-NR-Nexus
pwsh ./tools/setup-build-tools.ps1
pwsh ./tools/setup-host.ps1
pwsh ./tools/setup-vulkan-headers.ps1
pwsh ./tools/setup-temporal.ps1
pwsh ./tools/build.ps1 -ToolRoot .local/shader-tools -Configuration Release
```

<a id="automated-builds-and-releases"></a>
For an unpublished developer/test candidate, VFG Performance contributors can run the [offscreen native GPU smoke](tools/test-vfg-portable.ps1) from a local source checkout on any drive: `pwsh ./tools/test-vfg-portable.ps1 -Vendor AMD` (choose NVIDIA, AMD or Intel; use `-RuntimeDirectory` to select the `NR-Nexus` directory from a Full package extracted below the checkout). Optional `-Model 1 -FlowShortSide 720` selects a Medium-model flow target (540/720/864/1080); High (model 2) accepts 384/416/448/480/540. Omit the target for the default 540. Core alone is insufficient: use a Full test archive or a fully assembled RHI payload in a project fixture directory, not the game installation.

[Detailed build, test and packaging instructions](docs/BUILD.md#english). [CI](.github/workflows/ci.yml) · [Release workflow](.github/workflows/release.yml).


## 简体中文

NR Nexus 基于 [RenoDX](https://github.com/clshortfuse/renodx)，通过 [ReShade](https://reshade.me/) 为兼容的 PC 游戏提供 NVIDIA DLSS 神经渲染、超分辨率与补帧。

<a id="zh-index"></a>

[核心功能](#zh-features) · [实机对比](#zh-comparisons) · [安装](#zh-install) · [兼容性](#zh-compatibility) · [玩家 Wiki](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki) · [开发者构建](#zh-build)

<a id="zh-features"></a>
### 核心功能

| 功能 | 玩家用途 |
| --- | --- |
| **DLSS 神经渲染（NR）** | 改善光影、色彩和细节；兼容路径支持最多四层 NR，逐层独立选择模型、风格和工作分辨率。 |
| **补帧** | 可独立于 NR 使用，算法可选 NVIDIA VFG、XeSS-FG、DLSS-G、Frayxel-FG 或 AMD FSR FG，兼容路径支持固定倍率及自动／动态倍率。Frayxel-FG 支持增强 HUD 保护；VFG 中、高画质另有可选优化版 DirectML 推理后端。[使用指南](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/User-Guide#zh-frame-generation)。 |
| **DLSS 超分／DLAA** | 改善性能或抗锯齿效果；调整原生 DLSS 或替换受支持的 FSR／XeSS 超分。Bridge 还可在 Present 阶段将较低游戏分辨率放大到更大的输出，并可选用实验性游戏深度和估算运动。 |
| **RTX VSR** | 放大游戏最终画面或去模糊，包括兼容的无原生超分游戏。 |
| **SDR 转 HDR** | 使用 RenoFX、RenoFX + HAnS 或 NVIDIA TrueHDR 转换 SDR 游戏，自动选择 HDR10／scRGB 输出，可独立于 NR 使用。[使用指南](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/User-Guide#zh-sdr-hdr)。 |
| **NVIDIA Reflex** | 在兼容补帧路径上降低输入延迟并管理帧率上限。 |
| **预设与监视器** | 使用轻量、均衡、极致预设快速起步，保存个人方案并观察实时性能。 |
| **跨 API 与 32 位游戏** | 独立 64 位 Carrier 为兼容老游戏和 32 位渲染器提供 NR、超分、VSR、补帧与 HDR。全屏可跟随游戏或强制无边框。 |

**v3.0.0 新增。** 选择一套[全链路方案](docs/USER_GUIDE.md#zh-game-preset)，一起配置 NR、[DLSS 超分](docs/USER_GUIDE.md#zh-unified-sr)、[场景感知](docs/USER_GUIDE.md#zh-scene-feed)和[补帧](docs/USER_GUIDE.md#zh-frame-generation)。兼容的新安装从均衡开始，升级保留已有设置。全新的[设置中心](docs/USER_GUIDE.md#zh-uiux)增加手柄友好的悬浮窗口、自适应 ReShade 内嵌界面和实际消费数据的图层查看。概览及超分状态显示真实输入／输出尺寸。F10 提供 19 项可选指标和命名布局。场景知识库及匿名一键贡献支持跨游戏使用。部分实机场景已验菜单、图层查看及同条件显示帧时间；实测及适用范围见 [v3.0.0 Release](https://github.com/williamstosh/DLSS5-NR-Nexus/releases/tag/v3.0.0)。

<a id="zh-comparisons"></a>
### 实机画面对比

点击图片进入滑块关／开对比。[更多实机场景](https://williamstosh.github.io/DLSS5-NR-Nexus/compare/)。支持 HDR 的设备及浏览器可呈现 Ultra HDR 截图。

<!-- game-compare:zh:start -->

巫师3 — 诺维格瑞 · 教主广场

[![巫师3 — 诺维格瑞 · 教主广场 — 左右拖动查看对比](docs/compare/assets/3-30347b3fdd/scene-35e7d20e1c/becc86134f6282d0/revisions/f981db53b9bdfc60/readme.jpg)](https://williamstosh.github.io/DLSS5-NR-Nexus/compare/#scene=3-30347b3fdd%2Fscene-35e7d20e1c%2Fbecc86134f6282d0)

巫师3 — 威伦 · 驼背泥沼

[![巫师3 — 威伦 · 驼背泥沼 — 左右拖动查看对比](docs/compare/assets/3-30347b3fdd/scene-4d71462ab3/9d0c90e0d157a5f5/revisions/4a669953bd50b99f/readme.jpg)](https://williamstosh.github.io/DLSS5-NR-Nexus/compare/#scene=3-30347b3fdd%2Fscene-4d71462ab3%2F9d0c90e0d157a5f5)

<!-- game-compare:zh:end -->

<a id="zh-interface"></a>
六页设置中心、八套主题、15 种语言，ReShade 内嵌或 Ctrl+F12 独立悬浮窗；GameInput 手柄识别与七项动作组合，F10 的 19 项可选指标与命名布局。详见[玩家指南](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/User-Guide#zh-uiux)。

![正式 3.0.0《迷失》实际概览](docs/images/releases/v3.0.0/expanded/overview-f10-en.webp)

<details>
<summary>展开主题、手柄、F10 与知识流水线图表</summary>

![八套主题](docs/images/releases/v3.0.0/expanded/themes-zh.png)

![八套主题实际界面渲染预览（合成场景）](docs/images/releases/v3.0.0/expanded/themes-rendered.webp)

![手柄布局工程预览](docs/images/releases/v3.0.0/expanded/controller-layouts-preview.png)

![独立 F10 实机监视器](docs/images/releases/v3.0.0/expanded/monitor-f10-en.webp)

![自定义监视器实际界面预览](docs/images/releases/v3.0.0/expanded/monitor-diy-edit-wide.png)

![知识流水线](docs/images/releases/v3.0.0/expanded/knowledge-pipeline-zh.png)

</details>

<a id="zh-install"></a>
### 安装与快速上手

| 方式 | 操作 |
| --- | --- |
| **RHI（推荐）** | [下载 RHI](https://github.com/RankFTW/RHI/releases/latest)，开启**设置 → 常规 → 更新 → 接收测试版更新 → 开启**以使用[最新测试版](https://github.com/RankFTW/rhi-beta/releases)。选中游戏，**神经渲染 → 方案 → NR Nexus**，**NR Nexus 版本**保持 **Latest**，点击**安装神经渲染**。RHI 按需自动安装 ReShade，[RHI 2.9.7.7](https://github.com/RankFTW/RHI/releases/tag/RHI-2.9.7.7) 或更新版本可匹配适用 Bridge 路线，稳定版也支持。 |
| **NR Nexus Manager（NNM）** | [下载独立便携 Windows x64 EXE](https://github.com/williamstosh/DLSS5-NR-Nexus/releases/latest#release-assets)。NNM 识别本机游戏，推荐正确安装路线，准备所需官方组件，并可在启动前管理每款游戏的设置和预设。首次按需下载对应版本资产并按 GitHub 公布的 SHA-256 自动校验，后续复用已核验缓存，无需另外安装 PowerShell。 |

高级用户：[手动安装及 Bridge 指南](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/User-Guide#zh-install)。

通常按 **Home** 打开 ReShade，进入 **Add-ons → NR Nexus**。建议从均衡起步；默认快捷键 **F6** 比较 NR 开／关，**F7** 切换补帧，**F10** 打开监视器。已有快捷键保持原设置。使用独立 Bridge 时，按 **Ctrl+Shift+Home** 在游戏与 Carrier 菜单之间切换控制。

<a id="zh-compatibility"></a>
<a id="zh-gpu"></a>
### 兼容性

**v2.3.0** 在 Windows x64 上支持以下跨 API 接入路线。各功能的显卡与运行库要求有所不同。

| 游戏渲染接口 | 安装方式 |
| --- | --- |
| 64 位 DX11／DX12／Vulkan | 常规游戏内直连 |
| 32／64 位 DX9／9Ex、DX10／10.1、OpenGL（WGL）；32 位 DX11／DX12／Vulkan | 同版 Full + Bridge → 64 位 Carrier |
| DX8、DX1–7 时代的 Direct3D／DirectDraw、Glide | 兼容层转换成受支持的渲染器 → Bridge；DX8 可选 d3d8to9、DXVK、dgVoodoo2 |

[![跨 API 与 32 位渲染接入路线](https://raw.githubusercontent.com/wiki/williamstosh/DLSS5-NR-Nexus/images/releases/v2.3.0/bridge-architecture-zh.png)](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/Compatibility#zh-legacy-bridge)

受支持的 Bridge 路线可使用 [RHI 2.9.7.7 或更新版本](https://github.com/RankFTW/RHI/releases/tag/RHI-2.9.7.7)，也可使用 NNM。高级用户可参照[手动 Bridge 指南](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/User-Guide#zh-bridge-preview)。手动安装器仅需提供游戏 EXE，按需推荐兼容层，并与配套 Bridge 一次安装。[提供 DX9 和 Vulkan 的 Source 游戏](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/User-Guide#zh-source-renderers)按实际启动的渲染接口安装；兼容性表列出已验证路线与限制，未逐一验证所有游戏和早期 API 小版本。

- [显卡与功能兼容表](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/Compatibility#简体中文)
- [游戏兼容表及社区验证结果](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/Game-Compatibility#简体中文)
- [各版本更新与实测](https://github.com/williamstosh/DLSS5-NR-Nexus/releases)

<a id="zh-feedback"></a>
### 问题与反馈

查阅[玩家 Wiki](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki)，或[提交问题](https://github.com/williamstosh/DLSS5-NR-Nexus/issues)，附游戏、显卡／驱动、Nexus 版本、设置及复现步骤。

<a id="zh-sources"></a>
### 来源、致谢与许可证

NR Nexus 建立在以下开发者和社区的成果之上。链接分别对应项目基础、实际适配成果、研究参考和 SDK，并非所有参考项目的源码均已移植。

- **项目基础：** [ReShade](https://reshade.me/)（Patrick Mours 与贡献者）、[RenoDX](https://github.com/clshortfuse/renodx)（Carlos Lopez Jr.）和 [Lecram V8.5 RC10 源码](https://github.com/Yukikaze20170315/RenoDX-DLSS5-Generic/tree/v8.5dev)。
- **神经渲染与跨 API 接入：** Hussain Abdullah 的 [GITC-Uplift](https://github.com/ghostinthecamera/GITC-Uplift)、[DLSS5 ReShade AIO](https://github.com/kibblerz/DLSS5-Reshade-AIO) 和 [DLSS5 Feeder](https://github.com/jlrouzies-fr/DLSS5-Feeder)，为模型选择、资源传输及兼容性提供参考。
- **Scene Feed 与社区知识库：** Michael Robles 的 [MFG Unlocker](https://github.com/dashdogy/MFG-Unlocker)、ImDreamt 的 [RenoDX MFG Unlock](https://github.com/mavismmg/MFGAdaUnlock-RenoDx)、Filippo Tarpini 的 [Luma Framework](https://github.com/Filoppi/Luma-Framework)、GreatDanish 的 [VisageDLSS](https://github.com/GreatDanish1026/VisageDLSS)、Scott Dinwiddie 的 [StrayDLSS](https://github.com/GreatDanish1026/StrayDLSS)、Gabarsolon 的 [DLSS Addons](https://github.com/Gabarsolon/dlss-addons) 和 [Unity Upscaler Bridge](https://github.com/cdozdil/UnityUpscalerBridge)。这些项目提供实际适配的场景数据代码、游戏观察及研究参考。
- **帧生成与 HDR：** shiquc 的 [Frayxel](https://github.com/shiquc/Frayxel-Frame-Generation)、[Veyra-NRVideo](https://github.com/Likely7/Veyra-NRVideo) 和 Carlos Lopez 的 [RenoFX HDR Toolkit 与 HAnS](https://github.com/clshortfuse/renofx)。
- **厂商 SDK：** [NVIDIA DLSS](https://github.com/NVIDIA/DLSS)、[Streamline](https://github.com/NVIDIA-RTX/Streamline)、[Maxine VFX / TrueHDR](https://pypi.nvidia.com/nvidia-vfx/)、[Intel XeSS 与 XeLL](https://github.com/intel/xess) 和 [AMD FidelityFX](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK)。
- **监视与交互：** [PresentMon](https://github.com/GameTechDev/PresentMon)、Omar Cornut 的 [Dear ImGui](https://github.com/ocornut/imgui)、[Microsoft GameInput](https://www.nuget.org/packages/Microsoft.GameInput/4.1.327)、[Kenney Input Prompts](https://kenney.nl/assets/input-prompts)、[SDL](https://github.com/libsdl-org/SDL)、[Special K](https://github.com/SpecialKO/SpecialK) 和 [Prism NR](https://github.com/ChefDavid0815/prism-nr)。
- **安装与早期图形 API：** [RHI](https://github.com/RankFTW/RHI)、[DXVK](https://github.com/doitsujin/dxvk)、Dege 的 [dgVoodoo2](https://github.com/dege-diosg/dgVoodoo2) 和 Patrick Mours 的 [d3d8to9](https://github.com/crosire/d3d8to9)。

[原始源码历史](https://github.com/williamstosh/RenoDX-DLSS5-Generic) · [MIT 许可](LICENSE) · [完整第三方声明](THIRD_PARTY_NOTICES.md) · [Scene Feed 数据第三方声明](database/THIRD_PARTY_NOTICES.md)。本项目为独立非官方项目，第三方 SDK、模型和适配成果保留各自的许可条款，包括已注明来源的 Luma 内容所适用的非商业条款。

<a id="zh-build"></a>
### 开发者构建

Windows x64、Git、PowerShell 7、Visual Studio 2022 C++ 工具（MSVC 14.44、CMake）、Windows SDK 10.0.26100.0。

```powershell
git clone --branch dev https://github.com/williamstosh/DLSS5-NR-Nexus.git
cd DLSS5-NR-Nexus
pwsh ./tools/setup-build-tools.ps1
pwsh ./tools/setup-host.ps1
pwsh ./tools/setup-vulkan-headers.ps1
pwsh ./tools/setup-temporal.ps1
pwsh ./tools/build.ps1 -ToolRoot .local/shader-tools -Configuration Release
```

<a id="自动构建与发布"></a>
[详细构建、测试与打包说明](docs/BUILD.md#简体中文)。[CI](.github/workflows/ci.yml) · [发布工作流](.github/workflows/release.yml)。

开发/测试候选版的 VFG 性能模式的跨显卡离屏烟测（运行真实 Worker，无需启动游戏）：在本地项目源码目录执行（不限盘符） `pwsh ./tools/test-vfg-portable.ps1 -Vendor AMD`（可选 NVIDIA、AMD 或 Intel；`-RuntimeDirectory` 可指定项目内解压的 Full 包中的 `NR-Nexus` 目录）。可用 `-Model 1 -FlowShortSide 720` 指定 Medium 模型光流短边（540/720/864/1080）；High（模型 2）支持 384/416/448/480/540。不指定时默认 540。Core 单独不含完整共享运行库，请使用 Full 测试包或在项目测试目录组装完整的 RHI 载荷，不直接使用游戏安装目录。
