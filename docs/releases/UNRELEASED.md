# NR Nexus — Unreleased changes

<!-- Draft for the next authorized release, not a released version. Previous: v2.1.0 -->

[English](#english) · [简体中文](#简体中文)

## English

### Features

- Added Frayxel frame generation using NVIDIA Streamline: color-only input, Standard/Balanced/Performance profiles, fixed 2×–6× and native Dynamic MFG on compatible devices. The development build uses SDK 0.8.3, including direct processing of compatible typeless D3D12 color textures. RTX 20/30/40 hardware remains to be tested.


- Added standalone SDR-to-HDR conversion for compatible games, with RenoFX, RenoFX + HAnS and NVIDIA TrueHDR, automatically negotiated HDR10/scRGB output, automatic or manual peak brightness, and reference-white/HUD controls. Off by default. TrueHDR packaging remains subject to redistribution review.

### Fixes

- Added an explicit Diagnostics warning when the PresentMon collector is missing or unavailable; Neural Rendering and frame generation continue to work.
- Fixed a D3D12 device-lifecycle deadlock causing a black screen at startup in Phantom Blade Zero ([#14](https://github.com/williamstosh/DLSS5-NR-Nexus/issues/14)).

- Fixed XeSS frame generation on native game inputs with padded motion/depth buffers or separate backbuffer and HUD-less color without a UI alpha layer.
- The monitor identifies the actual frame-generation algorithm and output method, including game-native DLSS-G and FSR 3.0 when Nexus frame generation is off.

### Validation

- SDR-to-HDR development preview: earlier RTX 5090 D runs exercised DX11 HDR10, DX12 HDR10/scRGB and native/external HDR pass-through. Vulkan SDR-to-HDR10 was verified in vkQuake/LibreQuake with RenoFX, RenoFX + HAnS and TrueHDR with frame generation off, and with HAnS plus Frayxel and NVIDIA Streamline at 3×. An AMD Radeon integrated GPU also ran RenoFX and HAnS in the same Vulkan game without frame generation. PumboAutoHDR PQ and native HDR in another Vulkan game passed through. RHI configuration integration was checked for automatic peak brightness, custom override and return to automatic. Final candidate and further game combinations remain pending.

- Frayxel 0.8.3 on RTX 5090 D: across 96 GPU test combinations and 1,615 held-out images, Frayxel's output matched 0.8.1 byte for byte; the VFG control also matched its previous output. Compatible typeless 4K input avoids the intermediate copy, saving about 95.6 MiB of process-local VRAM in the measured cases. Six protected game runs covered DX11 Bridge, DX12 native inputs and Vulkan Bridge, including real Dynamic MFG changes. RHI cold and warm staging verified all 90 files.

- Reproduced the freeze using the RHI v2.1.0 installation. A patched development build on RTX 5090 D reached the shader-compilation screen, remained responsive for 90 seconds, and completed over 3,000 Neural Rendering evaluations. The targeted automated regression passed. The local player then loaded a save and played normally. The original reporter's RTX 5070 remains to be tested.

- Phantom Blade Zero on RTX 5090 D: Nexus XeSS frame generation from native DLSS-G input with Streamline completed 316 of 316 measured 3× display groups (still and camera motion; 948 displayed frames). The monitor also identifies native DLSS-G and, in Like a Dragon: Infinite Wealth, native FSR 3.0. The latter leaves multiplier and base FPS blank when display-frame roles are unavailable. Native FSR 3.1 and native XeSS-FG identification await real-game validation.

### Contributors

- Thanks to [FabioOuragom](https://github.com/FabioOuragom) for the detailed Phantom Blade Zero startup report and diagnostic log excerpts in [#14](https://github.com/williamstosh/DLSS5-NR-Nexus/issues/14).

## 简体中文

### 新增功能

- 新增 Frayxel 补帧算法，使用 NVIDIA Streamline 送显：仅需颜色帧，提供标准、平衡、性能三档，兼容设备可选固定 2×–6× 和原生动态倍率。开发版已集成 SDK 0.8.3，兼容的 D3D12 无类型颜色纹理可直接处理。RTX 20/30/40 系列待实机验证。


- 新增兼容游戏的独立 SDR 转 HDR，提供 RenoFX、RenoFX + HAnS 和 NVIDIA TrueHDR、自动协商 HDR10／scRGB 输出、自动或手动峰值亮度、参考白与 HUD 控制，默认关闭。TrueHDR 随包发行仍需完成再分发审查。

### 修复内容

- 当 PresentMon 采集器缺失或无法运行时，诊断页明确提示；神经渲染与补帧继续工作。
- 修复《影之刃零》启动时 D3D12 设备生命周期中的死锁导致的黑屏问题（[#14](https://github.com/williamstosh/DLSS5-NR-Nexus/issues/14)）。

- 修复XeSS 补帧接管游戏原生输入时对带填充的运动矢量/深度缓冲区、以及提供有 HUD 与无 HUD 的画面但没有单独 UI Alpha 图层的兼容问题。
- 监视器显示实际使用的补帧算法与送显方式，关闭 Nexus 补帧后仍可识别游戏原生 DLSS-G 和 FSR 3.0。

### 验证情况

- SDR 转 HDR 开发预览：此前 RTX 5090 D 实机覆盖 DX11 HDR10、DX12 HDR10／scRGB 与原生／外部 HDR 直通。Vulkan 路径已在 vkQuake/LibreQuake 中实机验证 RenoFX、RenoFX + HAnS 和 TrueHDR 将 SDR 转为 HDR10（补帧关闭），以及 HAnS + Frayxel 经 NVIDIA Streamline 以 3× 实际送显。AMD Radeon 集显也在同一 Vulkan 游戏中实测通过 RenoFX 和 HAnS（关闭补帧）。PumboAutoHDR 的 PQ 输出与另一 Vulkan 游戏的原生 HDR 已验证直通。RHI 配置联动已验证自动峰值、自定义优先及恢复自动。最终候选及更多游戏组合待验证。

- Frayxel 0.8.3 在 RTX 5090 D 实测96组 GPU 组合、1,615张留出真值对照，Frayxel 生成图像与0.8.1逐字节一致，VFG对照组也与其前次输出一致。兼容的4K无类型输入省去中间复制，实测额外进程显存减少约95.6 MiB。六局受保护游戏覆盖DX11 Bridge、DX12原生输入、Vulkan Bridge及真实动态倍率热切；RHI冷、热安装均验证90项文件。

- 使用 RHI 安装 v2.1.0 复现卡死。RTX 5090 D 开发候选进入着色器编译画面，90 秒内保持响应，成功执行超过 3,000 次神经渲染；定向自动化回归已通过。本地玩家随后已读档并正常游玩；反馈者的 RTX 5070 待实机验证。

- 《影之刃零》RTX 5090 D 实测游戏原生 DLSS-G 输入由 Nexus XeSS-FG 接管，经 Streamline 排帧，静止和转镜共 316/316 个完整 3× 送显帧组（948 个显示帧）。 监视器亦已实测识别原生 DLSS-G，以及《如龙8》原生 FSR 3.0；后者无法区分实显帧类型时，倍率和基础帧留空。原生 FSR 3.1 与 XeSS-FG 识别待实机验证。

### 贡献者

- 感谢 [FabioOuragom](https://github.com/FabioOuragom) 在 [#14](https://github.com/williamstosh/DLSS5-NR-Nexus/issues/14) 详细反馈《影之刃零》启动问题并提供诊断日志摘录。
