# NR Nexus — v2.3.0 development preview / 开发预览

[English](#english) · [简体中文](#简体中文)

## English

This is a local development preview, not a released installer. For the current public build, see [v2.2.0](v2.2.0.md).

### Older games and 32-bit games

A 32-bit game can keep rendering in its own process while a 64-bit **Carrier** processes and displays the frames. Older graphics APIs can first go through a compatible graphics wrapper. Existing direct 64-bit paths remain available. See the [route diagrams and setup guide](../USER_GUIDE.md).

| Actual source | What was observed on an RTX 5090 D |
|---|---|
| Tomb Raider IV: The Last Revelation (1999) · 32-bit Direct3D 6.1 | The original 640×480 game ran through dgVoodoo2 to the Carrier with NR. The seven-second sample recorded 209 displayed base frames, about 30 FPS. |
| Just Cause 2 · 32-bit DX10.1 | In the game benchmark, Present SR used optical-flow motion and real game depth to upscale 1920×1080 to 3840×2160. |
| Xonotic · 32-bit OpenGL | The WGL source supplied real depth to Present SR, with 640×360 input and 1920×1080 output. |
| Tomb Raider (2013) · 32-bit DX11 | NR, RTX Video Super Resolution (1080p→4K), TrueHDR and Streamline VFG 2× ran together. Independent display measurement recorded 598 base and 598 generated frames. |

These are specific configurations, not a claim about every game, GPU or feature combination. **Experimental Bridge settings** are available for supported sources; leave the defaults unless testing a particular compatibility issue. A game with no usable scene depth falls back rather than reporting estimated depth as native.

### Optional VFG inference backend

Original CUDA remains the default. Optimized DirectML is an alternative for Medium and High; Low still uses CUDA. **Streamline and Nexus pacing are separate choices from the inference backend.**

![The Bridge Curse: CUDA versus DirectML, displayed FPS, 1% low, latency and board power](../images/releases/v2.3.0/vfg-same-scene-en.png)

| The Bridge Curse · same still scene | Original CUDA | Optimized DirectML |
|---|---:|---:|
| Displayed FPS | 92.58 | 115.80 |
| Displayed 1% low (FPS) | 40.65 | 84.17 |
| Input-to-displayed-base latency (ms) | 198.25 | 77.47 |
| Average board power (W) | 593.79 | 536.06 |

RTX 5090 D, DX12, 1440p→4K DLSS SR, VSR, two NR passes, High 4×, Streamline. Frame attribution was complete in 232/232 CUDA groups and 290/291 DirectML groups. Different loads and caps can give a different result. [Conditions and other comparisons](../VFG_PORTABLE.md).

### Contributors and references

Thanks to the [Veyra-NRVideo contributors](https://github.com/Likely7/Veyra-NRVideo/tree/41c34fad845625b09c5c553c6abf6a50da7d90f3): the optional DirectML worker and its shaders are derived from their implementation. GITC Uplift, DLSS5 ReShade AIO, DLSS5 Feeder and Special K informed the independently implemented Bridge's legacy API, display and window handling. [Design references and acknowledgments](../../THIRD_PARTY_NOTICES.md#cross-api-bridge-references).

## 简体中文

这是本地开发预览，尚未发行安装包。当前公开版见 [v2.2.0](v2.2.0.md)。

### 老游戏与 32 位游戏

32 位游戏继续在自己的进程里渲染，由 64 位 **Carrier** 处理并送显。更老的图形 API 可以先通过相应兼容层转换；已有 64 位直连路径继续保留。[接入路线图与设置说明](../USER_GUIDE.md)。

| 实机来源 | RTX 5090 D 上观察到的结果 |
|---|---|
| 《古墓丽影 4：最后的启示》（1999）· 32 位 Direct3D 6.1 | 原版 640×480 画面通过 dgVoodoo2 接入 Carrier 并开启 NR；7 秒采到 209 张实显基础帧，约 30 FPS。 |
| 《正当防卫 2》· 32 位 DX10.1 | 游戏基准场景中，Present SR 使用光流运动矢量和游戏原生深度，将 1920×1080 放大到 3840×2160。 |
| Xonotic · 32 位 OpenGL | WGL 源向 Present SR 提供实际深度，输入 640×360，输出 1920×1080。 |
| 《古墓丽影》（2013）· 32 位 DX11 | NR、RTX 视频超分（1080p→4K）、TrueHDR、Streamline VFG 2× 同时运行。独立实显采集记录到 598 张基础帧、598 张生成帧。 |

以上是列明条件下的实测。支持的路径提供**实验性 Bridge 设置**，普通玩家可保持默认；遇到具体兼容问题再调整。若游戏没有可用场景深度，会回退处理，不会把估算结果显示为原生深度。

### 可选的 VFG 推理后端

原版 CUDA 仍是默认；中、高画质可选优化版 DirectML，低画质继续使用 CUDA。**推理后端与排帧方式独立选择**，Streamline 和 Nexus 排帧均可搭配。

![《女鬼桥》实测：CUDA 与 DirectML 两种推理后端，比较实显帧率、1% Low、延迟和功耗](../images/releases/v2.3.0/vfg-same-scene-zh.png)

| 《女鬼桥》· 同一静止场景 | 原版 CUDA | 优化版 DirectML |
|---|---:|---:|
| 实显帧率（FPS） | 92.58 | 115.80 |
| 实显 1% Low（FPS） | 40.65 | 84.17 |
| 输入至基础帧实显延迟（ms） | 198.25 | 77.47 |
| 平均整卡功耗（W） | 593.79 | 536.06 |

RTX 5090 D，DX12，1440p→4K DLSS SR，叠加 VSR、双 Pass NR、高画质 4×、Streamline 排帧。能完整归属的 4× 帧组分别为 CUDA 232/232、DirectML 290/291。其他负载或限帧条件下，收益可能不同。[详细条件与其他对照数据](../VFG_PORTABLE.md)。

### 贡献者与技术参考

感谢 [Veyra-NRVideo 的贡献者](https://github.com/Likely7/Veyra-NRVideo/tree/41c34fad845625b09c5c553c6abf6a50da7d90f3)：可选 DirectML 推理进程及其着色器基于该项目实现。Nexus 独立开发了跨 API 桥接，并在旧 API 接入、送显和窗口处理上参考了 GITC Uplift、DLSS5 ReShade AIO、DLSS5 Feeder 与 Special K。[技术来源与致谢](../../THIRD_PARTY_NOTICES.md#cross-api-bridge-references)。
