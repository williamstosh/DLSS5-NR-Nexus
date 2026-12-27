# NR Nexus — Unreleased changes

<!-- Previous: v2.3.0 -->

[English](#english) · [简体中文](#简体中文)

## English

These changes are in development after [v2.3.0](v2.3.0.md).

- [Unified DLSS SR](../USER_GUIDE.md#en-unified-sr) now covers native DLSS, compatible FSR/XeSS replacement, experimental DX11 TAA replacement and supported Present SR/DLAA. Choose a target quality or render ratio and check the actual input and output sizes. An active legacy optical-flow DLAA configuration migrates to DLAA. Upgrading leaves inactive SR and FG off.
- [Scene Feed](../USER_GUIDE.md#en-scene-feed) starts on. Turning it off stops scene discovery, reconstruction and TAA replacement. Direct game or mod inputs and supported optical flow remain available. The monitor shows the motion and depth actually used. The DX11 decoder reuses compiled shaders across frames.
- [FG input](../USER_GUIDE.md#en-frame-generation) defaults to **Auto** for new configurations. Keep a working game FG path or use Nexus FG. Existing manual choices are preserved. Changing scene data does not switch algorithms or rebuild the output window.
- Apply a [game preset](../USER_GUIDE.md#en-game-preset) independently of six NR profiles. Each [NR pass](../USER_GUIDE.md#en-multipass) can run before SR, after SR or at Present on supported paths. Profile changes leave motion estimation settings alone. The old NR depth and motion choice stays in saved files for compatibility only.

## 简体中文

以下改动仍在开发中，尚未随 [v2.3.0](v2.3.0.md) 发布。

- [统一 DLSS 超分](../USER_GUIDE.md#zh-unified-sr)现涵盖原生 DLSS、兼容的 FSR／XeSS 替换、实验性的 DX11 游戏内 TAA 替换，以及支持的呈现阶段超分／DLAA。可选择目标画质或渲染比例，再核对实际输入和输出尺寸。旧版已生效的光流 DLAA 会迁移到 DLAA。升级会保留原本关闭的超分和补帧。
- [场景输入（Scene Feed）](../USER_GUIDE.md#zh-scene-feed)默认开启。关闭后停止场景搜索、重建和 TAA 替换，仍可使用游戏或模组直接提供的数据及支持的光流估算。监视器显示实际使用的运动和深度。DX11 解码器可跨帧复用已编译的着色器。
- 新配置的[补帧输入](../USER_GUIDE.md#zh-frame-generation)默认为**自动**，可沿用已工作的游戏补帧路径或使用 Nexus 独立补帧。保留已有手动选择，场景数据变化不会触发自动换算法或重建输出窗口。
- [全链路预设](../USER_GUIDE.md#zh-game-preset)与六个 NR 画质槽独立应用。在支持的路径上，[每层 NR](../USER_GUIDE.md#zh-multipass)可选超分前、超分后或呈现。切换方案保留运动估算设置，旧版 NR 深度与运动选项仅供文件往返保存。
