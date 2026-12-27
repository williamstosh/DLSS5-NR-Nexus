# NR Nexus — Unreleased changes

<!-- Previous: v2.3.0 -->

[English](#english) · [简体中文](#简体中文)

## English

These changes are in development after [v2.3.0](v2.3.0.md).

- Preview and apply a [game preset](../USER_GUIDE.md#en-game-preset) independently of your six NR profile Slots. **Restore automatic sources** enables optical flow estimation and selects **Auto** motion while keeping your frame generator.
- Choose **Before SR**, **After SR** or **Present** for each [NR pass](../USER_GUIDE.md#en-multipass) on supported paths. Changing stages or loading an older Slot keeps your source settings. The old Present depth and motion option is retained in files for compatibility only.
- [Nexus Scene Feed](../USER_GUIDE.md#en-scene-feed) selects motion and depth separately for NR, upscaling and frame generation. Check the monitor for actual inputs. On a fresh installation, enabling FG for the first time can use the recommended algorithm if you have not picked one. Later suggestions leave your choices intact.
- **Experimental on DX11.** In *Stray*, try replacing game TAA with DLAA at 100% resolution scale or DLSS SR at a lower game scale. This runs before later game effects. Other games and shader layouts need verification. The DX11 decoder now reuses its compiled shaders across frames.

## 简体中文

以下改动仍在开发中，尚未随 [v2.3.0](v2.3.0.md) 发布。

- [全链路预设](../USER_GUIDE.md#zh-game-preset)可独立于六个 NR 画质槽预览和应用。单独点击**恢复自动取源**会开启光流估算，将运动来源设为**自动**，保留当前补帧算法。
- 在支持的路径上，[每层 NR](../USER_GUIDE.md#zh-multipass) 可选择**超分前、超分后、呈现**。更改介入点或加载旧槽时保留当前取源设置。旧版呈现阶段的深度与运动选项仅为文件兼容而保留。
- [Nexus Scene Feed](../USER_GUIDE.md#zh-scene-feed) 为 NR、超分和补帧分别选择运动与深度来源，可在监视器查看实际输入。全新安装后首次开启补帧时，若尚未手动选择算法，可采用推荐算法。之后推荐变化会保留已有选择。
- **DX11 实验功能。**《迷失》（Stray）可在游戏后续特效之前替换原有 TAA。游戏渲染比例为 100% 时可试用 DLAA，调低比例后可试用 DLSS 超分。其他游戏和着色器布局仍待验证。DX11 解码器现会跨帧复用编译后的着色器。
