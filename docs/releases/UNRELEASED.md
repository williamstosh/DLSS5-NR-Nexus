# NR Nexus — Unreleased changes

<!-- Previous: v2.3.0 -->

[English](#english) · [简体中文](#简体中文)

## English

These changes are in development after [v2.3.0](v2.3.0.md).

- [DLSS Super Resolution](../USER_GUIDE.md#en-unified-sr) covers native DLSS, compatible FSR/XeSS replacement, experimental DX11 TAA replacement and supported Present processing. Carrier can run DLAA at 1:1 or upscale when both input dimensions are smaller. Choose a quality level or drag to a precise percentage when size control is available. On other paths check the actual input and output. Recommended selects K for Quality, Balanced or DLAA, M for Performance and L for Ultra Performance. Auto preserves the game's model choice.
- [Scene Feed](../USER_GUIDE.md#en-scene-feed) starts on. Bridge can carry motion, depth and camera data with the game frame. NR and compatible frame generation algorithms can use depth even with SR off. Update Bridge and Carrier together. For motion and depth separately, valid direct inputs take priority over discovered resources. Color-only paths need no estimation. Turning it off stops scene discovery, including Bridge game-depth discovery, reconstruction and TAA replacement. Direct game or mod inputs, color transfer and supported optical flow remain available. The monitor shows the motion and depth actually used. Scene Feed rechecks the game's last known motion encoding on startup. DX11 reuses compiled shaders and reduces redundant camera-buffer copies.
- Nexus now converts the format for frame generation when needed, including HUD-free images. Paths that need HDR10 can use scRGB input with **SDR to HDR** off. Bridge captures available layers in the game for Carrier to use.
- Fixed dark imprints in the HUD-free image sent to frame generation when NR dimmed a bright prompt. [Scene Feed](../USER_GUIDE.md#en-scene-feed) now preserves the scene it captured behind the prompt. Verified in *Resident Evil 4*.
- Fixed offset menu clicks and temporary render sizes persisting on exit when using lower-resolution Scene Feed SR in supported DX11 Unity games. Verified in *The Forest*.
- [FG input](../USER_GUIDE.md#en-frame-generation) defaults to **Auto** for new configurations. Keep a working game FG path or use Nexus FG. Existing manual choices are preserved. Changing scene data does not switch algorithms or rebuild the output window.
- The [six pipeline profiles](../USER_GUIDE.md#en-game-preset) now cover NR, SR, Scene Feed and FG together. A compatible new installation starts on Balanced. Lite tries Before SR at 75%. A successful result submitted to this window skips the 50% Present fallback for that frame. Max runs two Present passes. The three Custom Slots and [per-pass controls](../USER_GUIDE.md#en-multipass) remain available. Upgrades keep personal settings, including disabled effects. A previously active optical-flow DLAA setup moves to DLSS Super Resolution. The retired NR guide policy is kept for file compatibility only.

- Anonymous community contributions in Nexus and NNM collect existing compatibility and Scene Feed results across games with one click. A shared local queue, read-only details, retry, cancellation and offline export are available in development. The private online review inbox is not deployed yet.
- NR Nexus Manager (NNM), a standalone portable companion to RHI, offers one-click installation, updates and removal, including compatible legacy graphics dependencies; version-aware per-game settings and profiles can be edited before launch. The Manager checks for its own official updates separately from the installed game files, and previews redacted feedback before sharing.

## 简体中文

以下改动仍在开发中，尚未随 [v2.3.0](v2.3.0.md) 发布。

- [DLSS 超分](../USER_GUIDE.md#zh-unified-sr)覆盖原生 DLSS、兼容的 FSR／XeSS 替换、实验性 DX11 TAA 接管和支持的呈现阶段处理。Carrier 在等尺寸时可用 DLAA，输入宽高都小于输出时可放大。可控时选画质档或拖动到精确比例，其他路径可查看实际输入和输出。推荐模型在质量、均衡和 DLAA 使用 K，性能使用 M，超级性能使用 L。自动保留游戏原模型选择。
- [场景感知（Scene Feed）](../USER_GUIDE.md#zh-scene-feed)默认开启。Bridge 可随游戏帧传送运动、深度和相机数据。即使关闭超分，NR 和需要深度的补帧算法也可使用匹配的深度图。请一并更新 Bridge 和 Carrier。运动和深度分别优先使用直接提供的有效数据，再用搜索到的资源。只需颜色的路径无需估算。关闭后停止场景搜索（含 Bridge 游戏深度发现）、重建和 TAA 替换，仍可使用游戏或模组直接提供的数据、基础颜色传输及支持的光流估算。监视器显示实际使用的运动和深度。场景感知可在下次启动时复验本游戏上一次确认的运动编码。DX11 会复用已编译的着色器，并减少重复的相机缓冲区复制。
- Nexus 按补帧需要自动转换画面格式，无 HUD 画面也会跟随转换。需要 HDR10 的路径可使用 scRGB 输入，无需开启 **SDR 转 HDR**。Bridge 在游戏端采集可用图层并交给 Carrier。
- 修复了 NR 调暗明亮提示时，交给补帧的无 HUD 画面可能留下暗印的问题。[场景感知](../USER_GUIDE.md#zh-scene-feed)现在会保留提示下方采集到的原场景。已在《生化危机 4》中验证。
- 修复了部分 DX11 Unity 游戏使用场景感知低分辨率超分时的菜单点击偏移和退出后误存临时分辨率问题。已在《森林》验证。
- 新配置的[补帧输入](../USER_GUIDE.md#zh-frame-generation)默认为**自动**，可沿用已工作的游戏补帧路径或使用 Nexus 独立补帧。保留已有手动选择，场景数据变化不会触发自动换算法或重建输出窗口。
- [六个全链路方案槽](../USER_GUIDE.md#zh-game-preset)统一管理 NR、超分、场景感知与补帧。兼容的新安装从均衡开始。轻量优先在超分前按 75% 运行。成功且结果已提交到当前窗口时，本帧跳过呈现阶段的 50% 回退。极致在呈现阶段执行两层。保留三个自定义槽和[每层独立控制](../USER_GUIDE.md#zh-multipass)。升级保留个人设置和已关闭的功能。原先生效的光流 DLAA 迁入DLSS 超分，退役的 NR 场景数据策略只供文件往返。
- Nexus 与 NNM 支持开发版社区匿名一键贡献，可收集本机各款游戏已保存的兼容性及场景感知成果。共用本地待提交队列，支持只读详情、重试、取消及离线导出；私有在线接收服务尚未部署。
- NR Nexus Manager（NNM）是 RHI 之外的独立便携管理工具，可一键安装、更新、卸载并配置适用的旧图形 API 兼容层；进入游戏前即可按实际插件版本编辑每游戏设置及方案。管理器自身更新与游戏文件分开，并可预览脱敏反馈后再提交。
