# VFG inference backend / VFG 推理后端

[English](#english) · [简体中文](#简体中文)

## English

The VFG model and output method remain independent of the inference backend. In **Frame generation → NVIDIA VFG**, use **VFG inference backend** to choose:

| Backend | When to choose |
|---|---|
| Original CUDA (default) | Existing VFG behavior, including Low. |
| Optimized DirectML | Optional alternative for Medium and High on a compatible device. Check **This window** to see which backend actually loaded. |

This selection is shared by NVIDIA Streamline and Nexus pacing. Low continues to use Original CUDA even when Optimized DirectML is requested; the quality model is not silently changed. A backend change is applied when the model reloads. For optimized Medium/High, **Optical flow short side (px)** controls the internal motion-estimation target, not model quality or output resolution. Auto uses 540. Medium offers 540/720/864/1080; High offers 384/416/448/480/540. A saved value unavailable in the new model resolves to Auto without deleting the preference. In the separate AMD iGPU 1080p High 3× test, changing 540 to 384 reduced per-pair GPU time from 1088 to 571 ms (−47.5%); no difference was observed in matched-phase samples, but this is neither real-time performance nor comprehensive visual equivalence.

### Measured offline comparison

![Stray 4K HDR10 offline VFG GPU pair timing, medium and high](images/vfg-portable-replay.svg)

**RTX 5090D · Stray · 4K HDR10 · fast camera motion.** These values come from replaying the same captured frames off-screen using the original CUDA backend and the actual cross-process DirectML backend. They are median GPU queue times from input submission through interpolation output export for one input pair, not game FPS, display cadence, CPU overhead, PCL or end-to-end latency.

| Model | Factor | Original CUDA (ms) | Optimized DirectML (ms) | GPU time change |
|---|---:|---:|---:|---:|
| Medium | 2× | 2.31 | 2.40 | +3.9% |
| Medium | 3× | 4.70 | 3.09 | −34.3% |
| Medium | 4× | 6.66 | 3.69 | −44.7% |
| Medium | 6× | 11.01 | 5.30 | −51.9% |
| High | 2× | 7.54 | 5.15 | −31.6% |
| High | 3× | 15.07 | 6.25 | −58.6% |
| High | 4× | 22.26 | 7.30 | −67.2% |
| High | 6× | 37.16 | 9.71 | −73.9% |

Warm pairs 13–37 only; exclude loop seams at pair numbers divisible by `floor(24/factor)+1`. 23, 22, 21 and 20 pairs at 2×, 3×, 4× and 6× respectively. No in-game speedup or image-quality equivalence is implied. Medium 2× was slightly slower; the reductions above are specific to this replay. Actual image quality, HUD artifacts and smoothness need same-scene checks.

An AMD Ryzen 9 9950X3D integrated GPU also completed 1080p functional tests for Medium and High at 2×, 3×, 6× and 8×, separately from the RTX 5090D measurements. This is a functionality test, not proof of real-time operation. RTX 20/30/40-series, Intel discrete GPU and cross-adapter configurations await community validation.

### Help verify on your hardware

Use a repeatable route (same save, camera, display, resolution, HDR, NR/SR, output method, FG model and factor). Warm up both backends, record the same interval, and check the actual backend in **This window**. Compare CUDA and DirectML independently from algorithm selection or pacing.

| Record | Both runs |
|---|---|
| Game / graphics API | Title and DX11, DX12 or Vulkan |
| Hardware / environment | GPU(s), driver, Windows version, Nexus version |
| Settings | Resolution, HDR, model, factor, Streamline or Nexus, NR/SR, optical flow short side when applicable, and VSync/VRR |
| Actual display | Displayed average FPS and 1% LOW, frame types (base/generated/repeated/dropped, where available) |
| Latency and cost | PCL when available, GPU use/power, GPU time |
| Visual comparison | Same-scene capture, fast turning, character edges, HUD; note ghosting/flicker or visible stutter |

Report unavailable readings as N/A. A generated-frame count alone does not show that the frame was displayed.

## 简体中文

VFG 推理后端与模型档位、输出排帧方式是相互独立的。在 **补帧 → NVIDIA VFG** 中，通过 **VFG 推理后端**选择：

| 后端 | 何时选择 |
|---|---|
| 原版 CUDA（默认） | 沿用现有 VFG 行为，包括低档。 |
| 优化版 DirectML | 在兼容设备上作为中、高档可选方案，通过**本局**确认实际加载后端。 |

该设置适用于 NVIDIA Streamline 和 Nexus 排帧。即使请求优化版 DirectML，低档仍使用原版 CUDA，不会自动改变所选模型。设置在模型重新加载后生效。优化版中、高档可调整**光流短边（像素）**，仅控制内部运动估算尺寸，不改变模型或输出分辨率。自动默认 540；中档可选 540/720/864/1080，高档可选 384/416/448/480/540。切换模型后不适用的已保存尺寸按自动处理，偏好保留。另一次 AMD 集显 1080p 高档 3× 测试中，短边由 540 降至 384 后，每对输入 GPU 耗时由 1088 降至 571 ms（−47.5%）；同相样本未观察到画质差异，但不代表实时性能或全面画质等价。

### 同条件离屏实测

![Stray 4K HDR10 中、高档 VFG 离屏每对输入 GPU 耗时](images/vfg-portable-replay.svg)

**RTX 5090D ·《迷失》Stray · 4K HDR10 · 快速转镜。** 使用同一组游戏采集帧离屏回放，对比原版 CUDA 与实际跨进程 DirectML 后端。从输入提交到对应插帧结果导出的 GPU 队列耗时中位数，单位 ms；并非游戏帧率、显示帧节奏、CPU 开销、PCL 或端到端延迟。

| 模型 | 倍率 | 原版 CUDA（ms） | 优化版 DirectML（ms） | GPU 耗时变化 |
|---|---:|---:|---:|---:|
| 中 | 2× | 2.31 | 2.40 | +3.9% |
| 中 | 3× | 4.70 | 3.09 | −34.3% |
| 中 | 4× | 6.66 | 3.69 | −44.7% |
| 中 | 6× | 11.01 | 5.30 | −51.9% |
| 高 | 2× | 7.54 | 5.15 | −31.6% |
| 高 | 3× | 15.07 | 6.25 | −58.6% |
| 高 | 4× | 22.26 | 7.30 | −67.2% |
| 高 | 6× | 37.16 | 9.71 | −73.9% |

仅统计暖机后第 13–37 对输入，排除编号可以被 `floor(24/倍率)+1` 整除的循环接缝；2×、3×、4×、6× 分别包含 23、22、21、20 对输入。中档 2× 略慢，其余耗时下降仅代表本次回放条件，尚未验证实际游戏帧率收益及两后端画质等价。具体画质、HUD 拖影、流畅度仍需同场对照。

另外，AMD Ryzen 9 9950X3D 集显已分别完成 1080p 中、高档 2×、3×、6×、8× 功能测试；这是独立的功能验证，未验证实时性能。RTX 20/30/40 系列、Intel 独立显卡及跨适配器组合待社区验证。

### 邀请社区协助验证

使用相同存档、转镜路线、刷新率、分辨率、HDR、NR/SR、排帧方式、模型和倍率。两种后端分别暖机，记录同一时间段，先在**本局**确认实际后端；不要同时改变模型或排帧方式。

| 项目 | 两组都记录 |
|---|---|
| 游戏 / 图形 API | 游戏名与 DX11、DX12 或 Vulkan |
| 硬件 / 环境 | GPU（含多显卡配置）、驱动、Windows、Nexus 版本 |
| 设置 | 分辨率、HDR、模型、倍率、Streamline 或 Nexus、NR/SR、光流短边（适用时）、VSync/VRR |
| 实际显示 | 上屏平均 FPS、1% LOW；若可采集，基础帧、生成帧、重复帧、丢帧数 |
| 延迟与开销 | 可用的 PCL、GPU 利用率/功耗、GPU 耗时 |
| 画质对照 | 同场截图、快速转镜、人物边缘、HUD；注明拖影、闪烁或感知卡顿 |

无法读取的数据请注明 N/A；单有生成帧数量并不代表该帧实际显示。
