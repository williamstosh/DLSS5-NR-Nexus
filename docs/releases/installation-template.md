### Installation

**1. RHI (recommended) — latest beta channel**

- [Download RHI](https://github.com/RankFTW/RHI/releases/latest). Open **Settings → General → Updates → Get beta updates → On**, then confirm the beta update when offered. See [RHI beta releases](https://github.com/RankFTW/rhi-beta/releases). Stable is also suitable for supported native 64-bit DirectX 11/12 and Vulkan games.
- Close the game and select it in RHI. Under **Neural Rendering → Method**, choose **NR Nexus**, keep **NR Nexus Version** on **Latest**, and click **Install Neural Rendering**. RHI installs full Add-on ReShade automatically if needed. Existing RHI installations update in the same place.
<!-- if bridge -->
- For supported older APIs and 32-bit games, use [RHI 2.9.7.7 Beta 3](https://github.com/RankFTW/rhi-beta/releases/tag/RHI-2.9.7.7-beta.3) or newer. In the same workflow RHI matches Bridge and prompts for any required converter; compatible existing components may be reused. Stable 2.9.7.6 does not include automatic Bridge installation.
<!-- end bridge -->
- You do not need to download any ZIP or EXE from this release manually.

<!-- if manager -->
**2. NR Nexus Manager — portable installer**

- [Download NR Nexus Manager EXE]({{download}}/NR-Nexus-Manager-v{{version}}-{{short}}.exe), run it, select your game, and click **Install** or **Update**.
- NNM handles supported installation routes, offline configuration and removal. NNM verifies downloads using GitHub's published SHA-256 digest.
<!-- end manager -->

Advanced users: see the [manual installation guide]({{wiki}}/User-Guide#en-install) for the appropriate package and steps.
<!-- if core -->
Core ZIP and manifest are for RHI's compatible incremental updates, not a fresh standalone installation.
<!-- end core -->
<!-- if highlights -->
Highlights JSON is update metadata; players do not need to download it.
<!-- end highlights -->

### 安装说明

**1. RHI（推荐）—— 最新测试版渠道**

- [下载 RHI](https://github.com/RankFTW/RHI/releases/latest)。打开**设置 → 常规 → 更新 → 接收测试版更新 → 开启**，收到测试版更新提示后确认安装。参见 [RHI 测试版发布页](https://github.com/RankFTW/rhi-beta/releases)。稳定版也适用于受支持的原生 64 位 DirectX 11/12 和 Vulkan 游戏。
- 关闭游戏并在 RHI 中选择该游戏。在**神经渲染 → 方案**中选择 **NR Nexus**，将 **NR Nexus 版本**保持为 **Latest**，点击**安装神经渲染**。缺少完整 Add-on 版 ReShade 时由 RHI 自动安装。已通过 RHI 安装的玩家在同一位置更新即可。
<!-- if bridge -->
- 受支持的旧图形 API 和 32 位游戏请使用 [RHI 2.9.7.7 Beta 3](https://github.com/RankFTW/rhi-beta/releases/tag/RHI-2.9.7.7-beta.3) 或更新版本。在同一安装流程中 RHI 自动匹配 Bridge，按需提示安装兼容层，可复用已有兼容组件。稳定版 2.9.7.6 尚未包含自动 Bridge 安装。
<!-- end bridge -->
- 无需手动下载本页的 ZIP 或 EXE。

<!-- if manager -->
**2. NR Nexus Manager—— 便携式管理器**

- [下载 NR Nexus Manager EXE]({{download}}/NR-Nexus-Manager-v{{version}}-{{short}}.exe)，直接运行，选择游戏后点击**安装**或**更新**。
- NNM 支持适用安装路线，并提供离线配置与卸载。下载内容会按 GitHub 公布的 SHA-256 自动校验。
<!-- end manager -->

高级用户：手动安装请参阅 [Wiki 安装指南]({{wiki}}/User-Guide#zh-install)，内含适用安装包及完整步骤。
<!-- if core -->
Core ZIP 和 manifest 用于 RHI 兼容的增量更新，并非独立首次安装包。
<!-- end core -->
<!-- if highlights -->
Highlights JSON 是更新说明数据，玩家无需下载。
<!-- end highlights -->
