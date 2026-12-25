# NR Nexus — Unreleased changes

<!-- Draft for the next authorized release, not a released version. Previous: v2.1.0 -->

[English](#english) · [简体中文](#简体中文)

## English

### Features

- Unified Streamline fixed and native Dynamic MFG FPS limiting: Nexus automatically migrates game-specific driver caps to Reflex, preserves a stricter existing limit, shows persistent restart or external-change status and offers restoration. Newly configured Streamline output defaults to native Auto; existing explicit rates are preserved.
- New and reset FG configurations recommend VFG without confirmed game motion and depth, and XeSS-FG after detecting native input from the game or an add-on. If VFG is unavailable, the default uses XeSS-FG and its compatible estimation option. Existing explicit settings stay unchanged. Menu order: VFG, XeSS-FG, DLSS-G, Frayxel-FG, AMD FSR FG.

- Added Frayxel-FG frame generation using NVIDIA Streamline: color-only input, Standard/Balanced/Performance profiles, fixed 2×–6× and native Dynamic MFG on compatible devices. The development build uses SDK 0.8.3, including direct processing of compatible typeless D3D12 color textures. RTX 20/30/40 hardware remains to be tested.


- Added standalone SDR-to-HDR conversion for compatible games, with RenoFX, RenoFX + HAnS and NVIDIA TrueHDR, automatically negotiated HDR10/scRGB output, automatic or manual peak brightness, and reference-white/HUD controls. Off by default. TrueHDR packaging remains subject to redistribution review.

### Fixes

- Added an explicit Diagnostics warning when the PresentMon collector is missing or unavailable; Neural Rendering and frame generation continue to work.
- Fixed a D3D12 device-lifecycle deadlock causing a black screen at startup in Phantom Blade Zero ([#14](https://github.com/williamstosh/DLSS5-NR-Nexus/issues/14)).

- Quality and Multi-Pass resets now restore the same standard Balanced NR setup (one pass, 67%), plus default SR/HDR, while preserving saved profiles and other pages.
- Improved Frayxel-FG protection for fixed and moving game prompts and rapid menu selection. Enhanced HUD protection is on by default and can be switched off during play to save GPU time while retaining the original protection. A separate Nexus/ReShade host overlay is composited independently in either mode.
- Fixed XeSS frame generation on native game inputs with padded motion/depth buffers or separate backbuffer and HUD-less color without a UI alpha layer.
- The monitor identifies the actual frame-generation algorithm and output method, including game-native DLSS-G and FSR 3.0 when Nexus frame generation is off.

### Validation

- Streamline limiter: independent policy and configuration tests and real NVAPI app-profile override/restoration passed; the global driver cap remained unchanged. Integrated game and visual validation of the new policy remains pending.

- SDR-to-HDR preview: real games on RTX 5090 D covered DX11 HDR10, DX12 HDR10/scRGB and Vulkan HDR10. vkQuake ran all three methods without frame generation, and HAnS with Frayxel-FG/Streamline at 3×; AMD Radeon integrated graphics also ran RenoFX and HAnS. Native HDR, PumboAutoHDR PQ and Stray Luma scRGB passed through. In The Bridge Curse, external RenoDX Upgrade + RenoFX provided separate scene and HUD brightness. RHI peak sync and manual override were verified; the final Auto policy follows the actual game display in standalone tests. Cyberpunk 2077 with native 4× DLSS Frame Generation converted every displayed frame from 8-bit SDR to HDR10 with RenoFX and HAnS, unlike the Nexus-managed path that converts base frames before interpolation. TrueHDR fell back in that game; its startup fix has passed standalone tests but game retesting and visual acceptance are pending.

- Original Frayxel-FG SDK 0.8.3 upgrade on RTX 5090 D, before the HUD shader update: across 96 GPU test combinations and 1,615 held-out images, Frayxel-FG's output matched 0.8.1 byte for byte; the VFG control also matched its previous output. Compatible typeless 4K input avoids the intermediate copy, saving about 95.6 MiB of process-local VRAM in the measured cases. Six protected game runs covered DX11 Bridge, DX12 native inputs and Vulkan Bridge, including real Dynamic MFG changes. RHI cold and warm staging verified all 90 files.
- The [Frayxel-FG HUD update](../../tests/frayxel-hud.md) reduced moving interaction-key region error by 56.7% and central tutorial excess-white ghost intensity by 33.3% in 22 held-out Stray phases. In the final independent SDK’s owner gameplay test, HUD appearance was close to VFG, although moving character edges still showed more shimmer. Earlier 28/28 Stray display groups confirmed the separate host UI. Independent GPU evaluation of two Mafia: Definitive Edition real-source menu transitions reduced changed-pixel error by 97.6–99.8% with NR on/off; both earlier Stray sequences and eight controlled cases remain pixel-identical. A second real Mafia main-menu diagnostic caught all five selection events, eliminating the measured text-halo error in ten actual generated phases; 35 unchanged groups did not trigger it. Compared with the prior enhanced path, the new 4K 6× GPU batches were 17.2%/16.9%/27.4% faster (Standard/Balanced/Performance). The independent SDK hot-switch fixture verified 39 exact phases, original protection with the switch off and real separate-layer composition in both modes. The player confirmed the reported menu ghosting was gone in Mafia. Complete integration and other-game validation remain pending.

- Reproduced the freeze using the RHI v2.1.0 installation. A patched development build on RTX 5090 D reached the shader-compilation screen, remained responsive for 90 seconds, and completed over 3,000 Neural Rendering evaluations. The targeted automated regression passed. The local player then loaded a save and played normally. The original reporter's RTX 5070 remains to be tested.

- Phantom Blade Zero on RTX 5090 D: Nexus XeSS frame generation from native DLSS-G input with Streamline completed 316 of 316 measured 3× display groups (still and camera motion; 948 displayed frames). The monitor also identifies native DLSS-G and, in Like a Dragon: Infinite Wealth, native FSR 3.0. The latter leaves multiplier and base FPS blank when display-frame roles are unavailable. Native FSR 3.1 and native XeSS-FG identification await real-game validation.

### Contributors

- Thanks to [FabioOuragom](https://github.com/FabioOuragom) for the detailed Phantom Blade Zero startup report and diagnostic log excerpts in [#14](https://github.com/williamstosh/DLSS5-NR-Nexus/issues/14).

## 简体中文

### 新增功能

- 统一 Streamline 固定与原生动态倍率限帧：Nexus 自动将当前游戏的驱动限帧迁移至 Reflex，保留更低的现有上限，持续显示重启或外部修改状态，提供恢复入口。新配置默认原生自动倍率，保留玩家已有明确设置。
- 新装或恢复补帧默认时，未确认游戏原生运动矢量和深度则推荐 VFG，确认游戏或 Mod 提供原生数据则推荐 XeSS-FG。设备不支持 VFG 时推荐 XeSS-FG，并沿用兼容估算选项。保留既有明确设置，算法排序为 VFG、XeSS-FG、DLSS-G、Frayxel-FG、AMD FSR FG。

- 新增 Frayxel-FG 补帧算法，使用 NVIDIA Streamline 送显：仅需颜色帧，提供标准、平衡、性能三档，兼容设备可选固定 2×–6× 和原生动态倍率。开发版已集成 SDK 0.8.3，兼容的 D3D12 无类型颜色纹理可直接处理。RTX 20/30/40 系列待实机验证。


- 新增兼容游戏的独立 SDR 转 HDR，提供 RenoFX、RenoFX + HAnS 和 NVIDIA TrueHDR、自动协商 HDR10／scRGB 输出、自动或手动峰值亮度、参考白与 HUD 控制，默认关闭。TrueHDR 随包发行仍需完成再分发审查。

### 修复内容

- 画质页与叠层页统一恢复标准均衡 NR（单层、67%）以及超分、HDR 默认设置，保留已保存方案与其他页面。
- 改善 Frayxel-FG 转镜时的游戏交互提示和快速菜单选中切换的 HUD 保护。增强 HUD 保护默认开启，可在游戏中关闭以降低 GPU 开销，并保留原有保护；两种设置均独立合成真实 Nexus/ReShade 宿主叠层。

- 当 PresentMon 采集器缺失或无法运行时，诊断页明确提示；神经渲染与补帧继续工作。
- 修复《影之刃零》启动时 D3D12 设备生命周期中的死锁导致的黑屏问题（[#14](https://github.com/williamstosh/DLSS5-NR-Nexus/issues/14)）。

- 修复XeSS 补帧接管游戏原生输入时对带填充的运动矢量/深度缓冲区、以及提供有 HUD 与无 HUD 的画面但没有单独 UI Alpha 图层的兼容问题。
- 监视器显示实际使用的补帧算法与送显方式，关闭 Nexus 补帧后仍可识别游戏原生 DLSS-G 和 FSR 3.0。

### 验证情况

- Streamline 限帧：独立策略、配置测试以及真实 NVAPI 游戏专属配置覆盖与恢复通过，全局驱动限帧未变。新策略的整合实机及视觉验收仍待完成。

- SDR 转 HDR 预览：RTX 5090 D 实机覆盖 DX11 HDR10、DX12 HDR10／scRGB 和 Vulkan HDR10。vkQuake 已验证不补帧时的三种算法，以及 HAnS 搭配 Frayxel-FG／Streamline 的 3×；AMD Radeon 集显也已验证 RenoFX 和 HAnS。游戏原生 HDR、PumboAutoHDR 的 PQ、《迷失》Luma 的 scRGB 已验证直通；《女鬼桥》使用外部 RenoDX Upgrade + RenoFX 可分别调节场景与 HUD 亮度。RHI 峰值同步和手动覆盖已验证；最终自动策略在独立测试中跟随游戏实际显示器。《赛博朋克 2077》原生 DLSS 帧生成 4× 实测 RenoFX、HAnS 对每张送显帧执行 8 位 SDR 转 HDR10；Nexus 自建补帧路径则在插值前转换基础帧。该游戏此前 TrueHDR 回退，启动修正通过独立测试，游戏复验及人工观感待验。

- Frayxel-FG 原版 SDK 0.8.3 升级（HUD 着色器改进前）在 RTX 5090 D 实测96组 GPU 组合、1,615张留出真值对照，生成图像与0.8.1逐字节一致，VFG对照组也与其前次输出一致。兼容的4K无类型输入省去中间复制，实测额外进程显存减少约95.6 MiB。六局受保护游戏覆盖DX11 Bridge、DX12原生输入、Vulkan Bridge及真实动态倍率热切；RHI冷、热安装均验证90项文件。
- [Frayxel-FG HUD 改进](../../tests/frayxel-hud.md) 在《迷失》22 个真实留出插帧相位中，使移动互动键区域误差降低56.7%、中央教程白色拖影强度降低33.3%。最终独立 SDK 已由玩家《迷失》实机主观确认，HUD 观感接近 VFG，但转镜中人物边缘抖动仍更明显；较早的28/28组实显确认独立宿主 UI。《四海兄弟：最终版》两段 NR 开／关真实菜单切换素材的独立 GPU 验收中，状态变化像素误差降低97.6–99.8%；先前两段《迷失》素材和八组控制测试完全像素一致。最终独立 SDK 的《四海兄弟》实际主菜单诊断捕捉全部5次选中状态切换，10张真实生成相位的文字轮廓外误差均降至0，35个不变组未触发；4K 6×三档 GPU 耗时较上一增强版本分别下降17.2%／16.9%／27.4%。独立 SDK 热切39个相位逐像素验证，关闭回到原版保护，真实独立图层仍正常合成。玩家实机确认《四海兄弟》所反馈的菜单拖影已消失。完整整合及其他游戏验证待完成。

- 使用 RHI 安装 v2.1.0 复现卡死。RTX 5090 D 开发候选进入着色器编译画面，90 秒内保持响应，成功执行超过 3,000 次神经渲染；定向自动化回归已通过。本地玩家随后已读档并正常游玩；反馈者的 RTX 5070 待实机验证。

- 《影之刃零》RTX 5090 D 实测游戏原生 DLSS-G 输入由 Nexus XeSS-FG 接管，经 Streamline 排帧，静止和转镜共 316/316 个完整 3× 送显帧组（948 个显示帧）。 监视器亦已实测识别原生 DLSS-G，以及《如龙8》原生 FSR 3.0；后者无法区分实显帧类型时，倍率和基础帧留空。原生 FSR 3.1 与 XeSS-FG 识别待实机验证。

### 贡献者

- 感谢 [FabioOuragom](https://github.com/FabioOuragom) 在 [#14](https://github.com/williamstosh/DLSS5-NR-Nexus/issues/14) 详细反馈《影之刃零》启动问题并提供诊断日志摘录。
