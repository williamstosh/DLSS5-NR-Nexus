# NR Nexus — Unreleased changes

<!-- Draft for the next authorized release, not a released version. Previous: v2.1.0 -->

[English](#english) · [简体中文](#简体中文)

## English

### Fixes

- Added an explicit Diagnostics warning when the PresentMon collector is missing or unavailable; Neural Rendering and frame generation continue to work.
- Fixed a D3D12 device-lifecycle deadlock causing a black screen at startup in Phantom Blade Zero ([#14](https://github.com/williamstosh/DLSS5-NR-Nexus/issues/14)).

### Validation

- Reproduced the freeze using the RHI v2.1.0 installation. A patched development build on RTX 5090 D reached the shader-compilation screen, remained responsive for 90 seconds, and completed over 3,000 Neural Rendering evaluations. The targeted automated regression passed. Gameplay after loading a save and the original reporter's RTX 5070 remain to be tested.

### Contributors

- Thanks to [FabioOuragom](https://github.com/FabioOuragom) for the detailed Phantom Blade Zero startup report and diagnostic log excerpts in [#14](https://github.com/williamstosh/DLSS5-NR-Nexus/issues/14).

## 简体中文

### 修复内容

- 当 PresentMon 采集器缺失或无法运行时，诊断页明确提示；神经渲染与补帧继续工作。
- 修复《影之刃零》启动时 D3D12 设备生命周期中的死锁导致的黑屏问题（[#14](https://github.com/williamstosh/DLSS5-NR-Nexus/issues/14)）。

### 验证情况

- 使用 RHI 安装 v2.1.0 复现卡死。RTX 5090 D 开发候选进入着色器编译画面，90 秒内保持响应，成功执行超过 3,000 次神经渲染；定向自动化回归已通过。读档后游玩及反馈者的 RTX 5070 待实机验证。

### 贡献者

- 感谢 [FabioOuragom](https://github.com/FabioOuragom) 在 [#14](https://github.com/williamstosh/DLSS5-NR-Nexus/issues/14) 详细反馈《影之刃零》启动问题并提供诊断日志摘录。
