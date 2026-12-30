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
|---|---|
| **DLSS 5 Neural Rendering (NR)** | Improve lighting, color and detail with up to four independently configured passes on compatible RTX 20–50 paths; use valid native or Scene Feed data, or applicable estimation. |
| **DLSS Super Resolution / DLAA** | Native DLSS, compatible FSR/XeSS replacement, experimental DX11 TAA takeover, and Present processing on applicable native or Bridge routes. Where the game's render size can be controlled, SR can lower internal render cost; Present enlargement alone does not. |
| **Frame generation (FG)** | Preserve applicable game-native FG or use independent NVIDIA VFG, XeSS-FG, DLSS-G, Frayxel-FG or AMD FSR FG. Fixed and dynamic multipliers depend on the model and presentation path. Frayxel-FG offers optional enhanced HUD protection. |
| **Scene Feed** | Automatically shares valid game/mod scene inputs, discovered/reconstructed data and supported motion estimates between NR, SR and FG. |
| **SDR to HDR** | Convert SDR with RenoFX, RenoFX + HAnS or NVIDIA TrueHDR. These features can operate independently of NR. |
| **Low latency** | Reflex On/optional Boost on compatible Nexus-owned Streamline sessions, with native game Reflex retained; Intel XeLL is available on applicable Intel SDK routes. |
| **Cross-API / classic games** | Native x64 DX11/12/Vulkan; compatible x86/x64 DX9/10/11/12, OpenGL and Vulkan via Bridge/Carrier as required. DX8 and earlier Direct3D, DirectDraw and Glide use compatible conversion layers. Auto fullscreen preserves ordinary windows and handles detected exclusive fullscreen where supported. |

Actual feature availability varies by GPU, runtime, renderer and game. [Compatibility](#en-compatibility) · [v3.0.0 release and evidence](https://github.com/williamstosh/DLSS5-NR-Nexus/releases/tag/v3.0.0).

<a id="en-interface"></a>

### New Settings Center

Six pages, one pipeline profile, quick switches and actual runtime status. Open the floating window or embedded ReShade view; both use the same settings.

![New Settings Center](docs/images/releases/v3.0.0/expanded/overview-f10-en.webp)

One pipeline profile coordinates NR, DLSS SR, FG and Scene Feed automatically on applicable paths.

| Profile | Player goal |
|---|---|
| **Lite** | Reduce NR workload |
| **Balanced** | Recommended starting point |
| **Max** | Image quality first |
| **Custom 1–3** | Save your own settings |

[Detailed profile recipes](docs/USER_GUIDE.md#en-game-preset).

### Eight visual themes

Choose the appearance that suits your game. The interface adapts to wide or narrow windows, with optional lightweight animation.

![Eight visual themes](docs/images/releases/v3.0.0/expanded/themes-rendered.webp)

### Controller-friendly play

Navigate with LB/RB, bind controller combinations, and use device-specific icons and on-screen editing. GameInput identifies supported devices, with XInput fallback.

![Controller-friendly play](docs/images/releases/v3.0.0/expanded/controller-layouts-preview.png)

### Nexus scene knowledge pipeline

Community research and verified gameplay evidence become reusable scene-data rules for NR, SR and FG. The v3.0.0 baseline is database v8: 294 game profiles, 623 rules, 1,163 field entries and 42 reports.

![Nexus scene knowledge pipeline](docs/images/releases/v3.0.0/expanded/knowledge-pipeline-en.png)

See the [player guide](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/User-Guide#en-uiux) for the customizable F10 monitor and detailed settings.

<a id="en-comparisons"></a>
### In-game comparisons

Click a picture for the interactive OFF/ON comparison. [More scenes](https://williamstosh.github.io/DLSS5-NR-Nexus/compare/). HDR-capable environments can show the Ultra HDR captures in HDR.

<!-- game-compare:en:start -->

The Witcher 3 — Novigrad · Hierarch Square

[![The Witcher 3 — Novigrad · Hierarch Square — Interactive Comparison](docs/compare/assets/3-30347b3fdd/scene-35e7d20e1c/becc86134f6282d0/revisions/f981db53b9bdfc60/readme.jpg)](https://williamstosh.github.io/DLSS5-NR-Nexus/compare/#scene=3-30347b3fdd%2Fscene-35e7d20e1c%2Fbecc86134f6282d0)

The Witcher 3 — Velen · Crookback Bog

[![The Witcher 3 — Velen · Crookback Bog — Interactive Comparison](docs/compare/assets/3-30347b3fdd/scene-4d71462ab3/9d0c90e0d157a5f5/revisions/4a669953bd50b99f/readme.jpg)](https://williamstosh.github.io/DLSS5-NR-Nexus/compare/#scene=3-30347b3fdd%2Fscene-4d71462ab3%2F9d0c90e0d157a5f5)

<!-- game-compare:en:end -->

<a id="en-install"></a>
### Install & get started

| Method | Steps |
| --- | --- |
| **RHI (recommended)** | [Download RHI](https://github.com/RankFTW/RHI/releases/latest); enable **Settings → General → Updates → Get beta updates → On** for the [latest beta](https://github.com/RankFTW/rhi-beta/releases). Select your game, **Neural Rendering → Method → NR Nexus**, keep **NR Nexus Version** on **Latest**, then **Install Neural Rendering**. RHI installs ReShade if needed and [RHI 2.9.7.7](https://github.com/RankFTW/RHI/releases/tag/RHI-2.9.7.7) or newer matches supported Bridge routes, including stable releases. |
| **NR Nexus Manager (NNM)** | [Download the portable Windows x64 EXE](https://github.com/williamstosh/DLSS5-NR-Nexus/releases/latest#release-assets). NNM discovers your local games, recommends the correct installation route, prepares the required official components, and manages per-game settings before launch. Initial downloads use matching release assets verified against GitHub’s published SHA-256 digest; cached runtimes are reused. No separate PowerShell installation is required. |

Advanced users: [manual installation and Bridge guide](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/User-Guide#en-install).

Press **Ctrl+F12** or **Menu+View** on a controller (equivalent buttons on other layouts) to open the Nexus floating window in native and Bridge games. Press the same shortcut again to close it and return input to the game. For the embedded view, open ReShade with **Home**, then **Add-ons → NR Nexus**. **Ctrl+Shift+Home** remains a Bridge compatibility shortcut. Start with Balanced; compare NR with **F6**, toggle frame generation with **F7**, and open the monitor with **F10** (fresh-install defaults). Existing key bindings remain unchanged.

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
|---|---|
| **DLSS 5 神经渲染（NR）** | 改善光影、色彩和细节；RTX 20–50 系列适用路线最多四层独立配置，使用有效原生／场景感知数据或适用估算。 |
| **DLSS 超分／DLAA** | 支持原生 DLSS、适用的 FSR/XeSS 替换、实验性 DX11 TAA 接管及原生／Bridge 路线的呈现处理。可控制游戏渲染尺寸时能降低内部渲染成本；单纯呈现放大不降低游戏内部渲染负荷。 |
| **帧生成（FG）** | 保留适用原生补帧，也可独立使用 NVIDIA VFG、XeSS-FG、DLSS-G、Frayxel-FG 或 AMD FSR FG；固定及动态倍率取决于模型和送显路径。Frayxel-FG 提供可选增强 HUD 保护。 |
| **场景感知（Scene Feed）** | 在 NR、SR、FG 间自动共享有效游戏／模组数据、发现重建的数据及适用运动估算。 |
| **SDR 转 HDR** | RenoFX、RenoFX + HAnS 或 NVIDIA TrueHDR 转换 SDR，可独立于 NR 使用。 |
| **低延迟** | Nexus 自有兼容 Streamline 送显提供 Reflex On／可选 Boost，保留原生游戏 Reflex；适用 Intel SDK 路线提供 XeLL。 |
| **跨 API／经典游戏** | 原生 x64 DX11/12/Vulkan；适用 x86/x64 DX9/10/11/12、OpenGL、Vulkan 按需通过 Bridge/Carrier。DX8 及更早 Direct3D、DirectDraw 与 Glide 使用适用兼容层。自动全屏按需处理独占模式，保留普通窗口。 |

实际功能取决于显卡、运行库、渲染接口及游戏。[兼容性](#zh-compatibility) · [v3.0.0 发布与验收证据](https://github.com/williamstosh/DLSS5-NR-Nexus/releases/tag/v3.0.0)。

<a id="zh-interface"></a>

### 全新设置中心

六大设置页、一个全链路方案、常用开关与真实运行状态。独立悬浮窗与 ReShade 内嵌界面共用设置。

![全新设置中心](docs/images/releases/v3.0.0/expanded/overview-f10-en.webp)

全链路方案协同 NR、DLSS 超分、补帧及场景感知，在适用路线自动调度。

| 方案 | 玩家目标 |
|---|---|
| **轻量** | 降低 NR 开销 |
| **均衡** | 推荐起步 |
| **极致** | 画质优先 |
| **自定义 1–3** | 保存自己的设置 |

[详细方案参数](docs/USER_GUIDE.md#zh-game-preset)。

### 八套界面主题

选择适合游戏的界面风格。宽窄窗口自动适配，轻量动效可关闭。

![八套界面主题](docs/images/releases/v3.0.0/expanded/themes-rendered.webp)

### 手柄优先体验

LB/RB 切换页面，支持组合快捷键、设备图标与屏幕编辑器。GameInput 识别适用设备，保留 XInput 兜底。

![手柄优先体验](docs/images/releases/v3.0.0/expanded/controller-layouts-preview.png)

### Nexus 自研场景知识流水线

社区研究与真实游戏证据转化为可跨游戏复用的 NR、SR、FG 场景数据规则。v3.0.0 内置 v8：294 个游戏档案、623 条规则、1,163 个字段、42 份报告。

![Nexus 自研场景知识流水线](docs/images/releases/v3.0.0/expanded/knowledge-pipeline-zh.png)

自定义 F10 监视器及详细设置见[玩家指南](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/User-Guide#zh-uiux)。

<a id="zh-comparisons"></a>
### 实机画面对比

点击图片进入滑块关／开对比。[更多实机场景](https://williamstosh.github.io/DLSS5-NR-Nexus/compare/)。支持 HDR 的设备及浏览器可呈现 Ultra HDR 截图。

<!-- game-compare:zh:start -->

巫师3 — 诺维格瑞 · 教主广场

[![巫师3 — 诺维格瑞 · 教主广场 — 左右拖动查看对比](docs/compare/assets/3-30347b3fdd/scene-35e7d20e1c/becc86134f6282d0/revisions/f981db53b9bdfc60/readme.jpg)](https://williamstosh.github.io/DLSS5-NR-Nexus/compare/#scene=3-30347b3fdd%2Fscene-35e7d20e1c%2Fbecc86134f6282d0)

巫师3 — 威伦 · 驼背泥沼

[![巫师3 — 威伦 · 驼背泥沼 — 左右拖动查看对比](docs/compare/assets/3-30347b3fdd/scene-4d71462ab3/9d0c90e0d157a5f5/revisions/4a669953bd50b99f/readme.jpg)](https://williamstosh.github.io/DLSS5-NR-Nexus/compare/#scene=3-30347b3fdd%2Fscene-4d71462ab3%2F9d0c90e0d157a5f5)

<!-- game-compare:zh:end -->

<a id="zh-install"></a>
### 安装与快速上手

| 方式 | 操作 |
| --- | --- |
| **RHI（推荐）** | [下载 RHI](https://github.com/RankFTW/RHI/releases/latest)，开启**设置 → 常规 → 更新 → 接收测试版更新 → 开启**以使用[最新测试版](https://github.com/RankFTW/rhi-beta/releases)。选中游戏，**神经渲染 → 方案 → NR Nexus**，**NR Nexus 版本**保持 **Latest**，点击**安装神经渲染**。RHI 按需自动安装 ReShade，[RHI 2.9.7.7](https://github.com/RankFTW/RHI/releases/tag/RHI-2.9.7.7) 或更新版本可匹配适用 Bridge 路线，稳定版也支持。 |
| **NR Nexus Manager（NNM）** | [下载独立便携 Windows x64 EXE](https://github.com/williamstosh/DLSS5-NR-Nexus/releases/latest#release-assets)。NNM 识别本机游戏，推荐正确安装路线，准备所需官方组件，并可在启动前管理每款游戏的设置和预设。首次按需下载对应版本资产并按 GitHub 公布的 SHA-256 自动校验，后续复用已核验缓存，无需另外安装 PowerShell。 |

高级用户：[手动安装及 Bridge 指南](https://github.com/williamstosh/DLSS5-NR-Nexus/wiki/User-Guide#zh-install)。

原生及 Bridge 游戏中，按 **Ctrl+F12** 或手柄 **Menu+View**（其他手柄对应按键）打开 Nexus 独立悬浮窗，再按一次关闭并将输入归还游戏。内嵌界面可按 **Home** 打开 ReShade，再进 **Add-ons → NR Nexus**。**Ctrl+Shift+Home** 仍是 Bridge 兼容快捷键。 建议从均衡起步；默认 **F6** 对比 NR、**F7** 切换补帧、**F10** 打开监视器，升级保留已有键位。

<a id="zh-compatibility"></a>
<a id="zh-gpu"></a>
### 兼容性

**v3.0.0** 在 Windows x64 上支持以下跨 API 接入路线。各功能的显卡与运行库要求有所不同。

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
