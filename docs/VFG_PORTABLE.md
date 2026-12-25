# VFG inference backend / VFG 推理后端

[English](#english) · [简体中文](#简体中文)

## English

The VFG model and output method remain independent of the inference backend. In **Frame generation → NVIDIA VFG**, use **VFG inference backend** to choose:

| Backend | When to choose |
|---|---|
| Original CUDA (default) | Existing VFG behavior, including Low. |
| Optimized DirectML | Optional alternative for Medium and High on a compatible device. Check **This window** to see which backend actually loaded. |

This selection is shared by NVIDIA Streamline and Nexus pacing. Low continues to use Original CUDA even when Optimized DirectML is requested; the quality model is not silently changed. A backend change is applied when the model reloads. For optimized Medium/High, **Optical flow short side (px)** controls the internal motion-estimation target, not model quality or output resolution. Auto uses 540. Medium offers 540/720/864/1080; High offers 384/416/448/480/540. A saved value unavailable in the new model resolves to Auto without deleting the preference. In the separate AMD iGPU 1080p High 3× test, changing 540 to 384 reduced per-pair GPU time from 1088 to 571 ms (−47.5%); no difference was observed in matched-phase samples, but this is neither real-time performance nor comprehensive visual equivalence.

### Backend capabilities and evidence

| GPU / path | Medium / High optimization | Evidence |
|---|---|---|
| NVIDIA, ORT DirectML | Shared multi-phase inference backbone within each input pair and graph replay; High preprocesses both endpoints again for each pair | RTX 5090D native GPU and in-game trials |
| AMD, native DirectML | Multi-phase execution; asynchronous phase execution at 3× and above; Native High also caches endpoint GPU features between consecutive pairs | 9950X3D iGPU functional tests |
| Intel | Device admission added in `6f123d58` | Source-level support; no physical Intel GPU validation yet |

A separate RTX 5090D Native DirectML versus ORT four-arm off-screen 3× test (14 pairs per arm) produced no lower P50 on Native (Medium 3.67 vs 3.54 ms; High 6.33 vs 6.28 ms), so the NVIDIA path retains ORT. Neither a hardware optical-flow accelerator nor Tensor Core acceleration has been established for these optimized paths. The table describes implementation mechanisms and the tested scope, not guaranteed hardware acceleration.

The worker is pinned to [Veyra main 41c34fad](https://github.com/Likely7/Veyra-NRVideo/tree/41c34fad845625b09c5c553c6abf6a50da7d90f3), which already incorporates the native FP16 and asynchronous coarse-flow work through separate upstream commits; [PR #675](https://github.com/Likely7/Veyra-NRVideo/pull/675) itself was closed without merging. The optional Veyra High model HUD layout guard is not wired in Nexus's worker. Existing Frayxel-FG HUD enhancement is unchanged; the VFG synthetic HUD comparisons below measure the actual selected backend, not that optional guard. Character edges, ghosting and perceived quality in live play still need manual review.

### Measured offline comparison (production backend)

![Stray 4K HDR10 offline VFG input-copy to available output fence P50](images/vfg-portable-replay.svg)

**RTX 5090D · Stray · 4K HDR10 · fast camera motion · production worker `df2ecdaa` · flow 540.** Same captured frames replayed off-screen on one GPU, with Original CUDA and the actual cross-process Optimized DirectML backend. P50 is the GPU consumer-queue timestamp interval from input-copy start through the last available output fence for an input pair. It includes transfer and synchronization: it is not isolated kernel-active time, in-game FPS or end-to-end latency.

| Model | Factor | Original CUDA P50 (ms) | Optimized DirectML P50 (ms) | Time change |
|---|---:|---:|---:|---:|
| Medium | 2× | 2.24 | 2.40 | +6.8% |
| Medium | 3× | 4.58 | 3.04 | -33.5% |
| Medium | 4× | 6.91 | 3.71 | -46.3% |
| Medium | 6× | 11.18 | 5.28 | -52.8% |
| High | 2× | 7.46 | 5.07 | -32.1% |
| High | 3× | 14.95 | 6.16 | -58.8% |
| High | 4× | 22.44 | 7.04 | -68.6% |
| High | 6× | 37.24 | 9.27 | -75.1% |

Each run retained 33–35 input pairs (first pair of each repeated source cycle excluded; no last-to-first pair). Medium 2× and High 3× used three independent runs per backend, alternating order; the table uses the median of the three run medians. Other entries are a single run. Medium 2× was slower in all three runs (+6.4% to +11.4%); High 3× was faster in all three (−58.6% to −59.0%).

**Check the tail, too.** Medium 2× P95 (median of three run P95s): CUDA 2.44 ms, DirectML 5.59 ms. Medium 3× P95: CUDA 5.01 ms, DirectML 6.83 ms. A faster median does not guarantee lower tail latency or smoother display.

On NVIDIA, the confirmed RTX 5090D configuration uses DirectML on the same GPU adapter (same LUID). An AMD Ryzen 9 9950X3D integrated GPU separately completed 1080p functional tests for Medium and High at 2×, 3×, 6× and 8×; this was same-adapter operation, not real-time or cross-GPU performance evidence. Other NVIDIA generations and other vendors' GPUs, including Intel and AMD discrete GPUs, await community validation. Cross-adapter inference between different LUIDs is not implemented. A separate pure texture-copy round trip (RTX 5090D → AMD 9950X3D iGPU → RTX 5090D, eight runs per resolution) measured a median 6.70 ms at 4K and 2.10 ms at 1080p, with every pixel matching; no inference was involved.

### In-game check: same frame cap, no power saving in this run

**Stray, RTX 5090D, 4K DX11, one NR pass, Medium 3×, NVIDIA Streamline.** Two independent runs on the same frozen candidate (`cfeec226`, before the scene-cut change): about 10 seconds still, then about 1.8 seconds of camera movement.

| Phase / backend | FPS | 1% LOW | Mean PCL (ms) | Mean board W | Mean VRAM MiB | Complete 3× groups |
|---|---:|---:|---:|---:|---:|---:|
| Still / CUDA | 116.09 | 94.47 | 53.12 | 420.82 | 16776 | 387/387 |
| Still / DirectML | 116.09 | 96.95 | 47.93 | 426.96 | 15108 | 388/388 |
| Pan / CUDA | 116.08 | 71.99 | 51.63 | 417.71 | 16789 | 69/69 |
| Pan / DirectML | 116.06 | 71.58 | 52.19 | 423.46 | 15186 | 69/69 |

FPS and PCL are from FrameView; 1% LOW and complete displayed groups from physical ETW; power and VRAM refer to the whole GPU board, not the individual process. **Both stayed near 116 FPS, no groups were missing, and DirectML did not save power in this capped run.** It used less board memory; PCL was lower when still, but slightly higher during the pan. This single comparison does not establish that every game, multiplier or pacing method will benefit.

### In-game High 6× and live multiplier switching

**Stray · RTX 5090D · 4K DX11 · SDR requested (color space not independently verified) · NR off · High 6× · Streamline.** Of 25 staged game-directory files, only ReShade.ini differed; its compared user settings differed only in inference backend (0/1). One matched pair of runs, ~10 seconds still and ~1.79 seconds camera movement:

| Phase | Physical FPS CUDA / DirectML | Physical 1% LOW CUDA / DirectML | Mean board W CUDA / DirectML | Complete 6× groups CUDA / DirectML |
|---|---:|---:|---:|---:|
| Still | 116.10 / 116.08 | 101.82 / 92.67 | 454.19 / 217.86 | 194/194 · 194/194 |
| Pan | 116.07 / 115.99 | 76.21 / 74.10 | 453.55 / 215.09 | 35/35 · 34/34 |

The power reduction was about 52% in this strict but short paired run, with a lower physical 1% LOW on DirectML. FrameView was unavailable here; the FPS and complete groups come from physical ETW. This does not imply universal power savings.

In a separate Medium model in-game hot-switch test, Streamline physically demonstrated fixed 2→4→3× (72/52/69 complete groups), dynamic maximum 4→2→4 with observed maximum 3→2→3×, and return to fixed 3×. Nexus software pacing exercised fixed 2→4→3→8→3× and dynamic cap 4→2→4; cap 2 showed 96/96 complete 2× groups. At fixed 8×, all 204 physical display events matched the correct generation, including 26 base and 178 generated frames, with 23 complete 8× groups; some groups had fewer generated frames, not every group was full 8×. Dynamic maxima are bounds, not a promise of full-rate interpolation.
### In-game check: High 3× Nexus pacing saves power in this matched run

![In-game GPU board power comparison across three explicitly different configurations](images/vfg-portable-live-power.svg)

**Stray, RTX 5090D, 4K DX11, NR off, High 3×, Nexus software pacing set to 116 FPS, build `8a5d8287`.** Same save, game build, settings and captured movement; actual inference backend verified for both arms. About 10 seconds still and 1.8 seconds of camera motion.

| Phase / backend | Physical FPS | FrameView FPS | Physical 1% LOW | Mean board W | Peak VRAM MiB | CPU (one logical core = 100%) | Observed generated/base frames |
|---|---:|---:|---:|---:|---:|---:|---:|
| Still / CUDA | 114.80 | 114.71 | 67.65 | 430.50 | 13756 | 105.78% | 764/388 |
| Still / DirectML | 114.83 | 114.89 | 70.42 | 316.52 | 13643 | 96.29% | 763/388 |
| Pan / CUDA | 114.40 | 114.52 | 64.32 | 428.61 | 13763 | 105.83% | 135/69 |
| Pan / DirectML | 114.10 | 114.22 | 69.44 | 314.21 | 13645 | 99.72% | 135/69 |

**Approximately the same displayed FPS, about 114 W lower board power** (−26.5% still, −26.7% during pan) with DirectML in this case. CPU is game plus worker, measured at phase boundaries; VRAM is peak whole-board use, not process allocation. PCL was unavailable. Both FrameView and physical ETW observed about 114–115 FPS. The still group coverage was incomplete for DirectML and pan group coverage was incomplete for both; some observed groups were 2× rather than the requested 3×. Do not infer that every group was 3×.

The earlier Medium 3× Streamline/one-pass NR comparison above did not save power; it differs in model, NR and pacing, so it does not isolate any one of those choices.

### High-load Stray combination: Luma scRGB, VSR and two NR passes

**RTX 5090D · 4K DX11 · Luma HDR / scRGB configured · VSR mode 2 · two NR passes · Medium 3× · Nexus software pacing (116 target).** Both actual inference backends were verified on matching conditions. Approximately 10.03 seconds still, 1.79 seconds camera motion per arm.

| Phase / backend | Physical FPS (N displayed frames) | FrameView FPS (N rows) | Physical 1% LOW | Base / generated frames | Mean board W |
|---|---:|---:|---:|---:|---:|
| Still / CUDA | 92.81 (931) | 92.90 (941) | 30.53 | 370 / 561 | 581.16 |
| Still / DirectML | 110.18 (1105) | 110.25 (1117) | 40.29 | 386 / 719 | 593.47 |
| Pan / CUDA | 67.08 (120) | 67.03 (127) | 28.01 | 70 / 50 | 586.45 |
| Pan / DirectML | 114.34 (204) | 113.96 (215) | 47.91 | 70 / 134 | 592.98 |

**In this short pan, DirectML displayed 47.26 more FPS with the same number of base frames**, retaining 134 rather than 50 generated frames. Neither arm's still group attribution was complete; both pan windows were fully attributed (1×/2×/3× groups: CUDA 23/44/3, DirectML 1/4/65). PCL was unavailable. This particular high-load combination and short camera-motion sample do not establish a general FPS improvement or power saving.

Both runs detected Luma's tone-mapping LUT and recorded VSR processing of FP16 linear scRGB (DXGI space=1, `DXGI_FORMAT_R16G16B16A16_FLOAT`, NR=0+2). This confirms the actual pre-FG VSR input and both NR passes. Both arms requested Nexus RenoFX (NRHdrBackend=1); Luma already supplied HDR. The captured logs do not establish execution of a separate Nexus SDR-to-HDR conversion in these two runs. Neither physical display cable encoding nor an FP16-native VFG worker path was established.
**Displayed frame cadence and cost, same windows.** DFT is measured between physical display timestamps, in ms; N is the number of intervals. CPU is game plus worker (100% = one logical core, phase-boundary sampling), and VRAM is whole-board peak.

| Phase / backend | DFT N | DFT P95 / P99 (ms) | CPU | Peak VRAM (MiB) |
|---|---:|---:|---:|---:|
| Still / CUDA | 930 | 21.65 / 29.76 | 105.80% | 17746 |
| Still / DirectML | 1104 | 12.92 / 21.48 | 106.57% | 16019 |
| Pan / CUDA | 119 | 26.55 / 35.10 | 89.25% | 17852 |
| Pan / DirectML | 203 | 11.47 / 18.94 | 87.46% | 16039 |

FrameView reported zero OS-dropped presents in all four windows. Historical ETW replay independently found zero discarded or unknown-outcome presents for submissions within those same QPC windows (CUDA still/pan N=930/119; DirectML N=1105/205). Submission timing and display timing use different boundaries. In the pan, the observed 3× shortfall was 90/6 generated frames against 140 nominal (CUDA/DirectML), with 23/1 base-only groups. This is reduced delivered generation, not evidence of that many submitted frames being discarded. The available recording does not independently separate ungenerated phases, deliberate fallback and generated-but-never-submitted phases.

### In-game check: Nexus SDR-to-HDR and VFG together

**Stray, RTX 5090D, 4K DX11, built-in RenoFX HDR10 (800 nits / 203-nit paper white), Medium 3×, Streamline; NR, SR and VSR off.** Both arms used the same 51-file DEV candidate and checkpoint; only the requested VFG inference backend changed.

| Phase / backend | Physical FPS | 1% LOW | PCL (ms) | Mean board W | Peak VRAM (MiB) | Complete 3× groups | RenoFX conversions |
|---|---:|---:|---:|---:|---:|---:|---:|
| Still / CUDA | 116.08 | 95.43 | 50.72 | 222.45 | 14819.9 | 388/388 | +389 |
| Still / DirectML | 116.08 | 95.32 | 56.75 | 214.00 | 13129.3 | 388/388 | +389 |
| Pan / CUDA | 116.17 | 75.99 | 66.72 | 217.80 | 14838.3 | 70/70 | +70 |
| Pan / DirectML | 116.03 | 78.61 | 62.15 | 210.49 | 13132.4 | 69/69 | +70 |

RenoFX logged real SDR input (DXGI color space 0) and HDR10 output (R10G10B10A2, DXGI color space 12); both edges of every measured phase reported active/converted, and the acceptance counter increased. The VFG group counts are physical display events from ETW; PCL is the measured input-to-base latency, and the power/VRAM figures describe the whole board. Both backends displayed about 116 FPS, DirectML lowered board power by about 7–8 W and peak VRAM by about 1.65 GiB, and PCL moved in different directions in the two phases. Combined game/worker CPU samples (100% = one logical core) were 119.82% versus 119.37% still and 117.23% versus 105.07% in the pan. This verifies the built-in SDR-to-HDR and VFG combination on the tested machine, separately from the external Luma HDR case above; it is not a per-frame proof of cable encoding or a universal quality/performance ranking.

### Vulkan check: BG3

**Baldur's Gate 3, RTX 5090D, 4K Vulkan, two NR passes configured and NR engaged, Medium 3×, Nexus FG input / Streamline output.** Same-condition still results:

| Backend | Physical FPS | Physical 1% LOW | Mean physical input-to-base PCL (ms) | Mean board W | Peak VRAM MiB | Complete 3× groups |
|---|---:|---:|---:|---:|---:|---:|
| CUDA | 116.00 | 104.42 | 53.21 | 466.60 | 19550 | 388/388 |
| DirectML | 116.00 | 108.43 | 49.49 | 469.96 | 17757 | 387/387 |

Here DirectML maintained approximately 116 FPS with slightly higher whole-board power and lower peak VRAM. FrameView readings and CPU were unavailable; PCL is physical input-to-base timing, not the earlier FrameView PCL metric. During short camera movement the physical display FPS and 1% LOW were unavailable; attributed complete 3× groups were 75/75 CUDA and 74/75 DirectML, whose coverage was incomplete. Do not infer a missing physical frame from the unclassified group.

**The Witcher 3:** the VFG route requires Nexus FG color input; native game frame generation input is outside this VFG route. Turning game FG off is not proof that an external Streamline owner has released the window. The attempted test did not establish a matching, active VFG backend, so it supplies no A/B performance result.

### DX12 check: The Bridge Curse

**RTX 5090D · SDR requested · DX12 · one NR pass · Medium 3× · Nexus FG input / Streamline output.**

| Phase / backend | Physical FPS | Physical 1% LOW | Mean physical input-to-base PCL (ms) | Mean board W | Peak VRAM MiB | Complete 3× groups |
|---|---:|---:|---:|---:|---:|---:|
| Still / CUDA | 116.00 | 99.63 | 49.36 | 342.37 | 16707 | 388/388 |
| Still / DirectML | 116.00 | 105.53 | 49.73 | 348.77 | 14825 | 387/387 |
| Pan / CUDA | 115.99 | 109.30 | 66.21 | 343.07 | 16476 | 69/69 |
| Pan / DirectML | 116.03 | 95.43 | 69.99 | 350.04 | 14825 | 69/69 |

Both retained ~116 FPS and complete three-frame groups throughout the measured phases. DirectML used nearly 2 GiB less peak board VRAM when still, but more board power; its pan 1% LOW was lower and PCL higher in this short sample. Only DirectML actually launched the isolated worker. The two staged packages straddled the Intel admission change: worker executable, notice and corresponding source archive differed. CUDA did not load those three files; shared add-on/temporal and CUDA-path binaries were hash-identical. The packages were not byte-for-byte identical. SDR was requested in the test configuration; actual output color space was not independently recorded in this run.

### High-load DX12 combination: true SR, VSR and two NR passes

**The Bridge Curse · RTX 5090D · DX12 · real NGX 1440p→4K SR · VSR mode 2 · dual NR · High 4× · Nexus FG input / Streamline output.** Same candidate file identities and settings except inference backend. Both runs recorded the actual 1440p→4K NGX feature; within the approximately 10-second still phase, SR source sequences advanced and paired NR evaluations were observed (380 CUDA / 474 DirectML across 190 / 237 measured NR groups). NGX total evaluation counts include NR; they are not isolated SR frame counts. The last VSR record confirmed SDR space=0 before or within the interval and the two-pass NR stack; this is bounded stage evidence, not per-frame color-space attestation.

| Phase / backend | Physical FPS | Physical 1% LOW | Mean physical PCL (ms; N) | Mean board W | Peak board VRAM MiB | Attributed 4× groups / batches |
|---|---:|---:|---:|---:|---:|---:|
| Still / CUDA | 92.58 | 40.65 | 198.25 (48) | 593.79 | 18048 | 232/232 |
| Still / DirectML | 115.80 | 84.17 | 77.47 (48) | 536.06 | 17380 | 290/291 |
| Pan / CUDA | N/A | N/A | 200.56 (9) | 580.88 | 17807 | 40/40 |
| Pan / DirectML | 116.03 | 98.80 | 103.48 (10) | 536.92 | 17380 | 51/51 |

**In the still sample, DirectML raised physical FPS from 92.58 to 115.80, reduced physical input-to-base PCL from 198.25 to 77.47 ms, and lowered mean board power by 57.73 W.** Group attribution was incomplete for DirectML still and CUDA pan; this does not establish that a missing or unclassified group was dropped. CUDA pan FPS/1% LOW are N/A; the short pan does not provide bounded per-frame SR evaluation evidence. This matched configuration demonstrates the full stack on DX12, not a universal performance or latency gain.
### Image quality and scene cuts (offline)

Using held-out real Stray frames at 3× and flow 540, DirectML's PSNR was +3.61 dB (Medium) / +2.95 dB (High) on fast HDR movement versus CUDA; slow SDR movement differed by about −0.01 / +0.00 dB. Synthetic HUD results differed by −0.03 / −0.04 dB. These are sample-level comparisons, not a blanket visual-quality ranking.

The later scene-cut change (`df2ecdaa`) selects the nearer endpoint after a confirmed cut. Before/after replay of 96 non-cut interpolated frames (real Stray HDR/SDR and synthetic HUD, both models) was pixel-identical. On three synthetic cut timings, 11 of 12 output frames in each model/timing comparison remained identical. The changed phase improved in two timings but worsened in the other. A cut between two source frames can have an unknown actual occurrence time; choosing the nearer endpoint does not always reconstruct the correct scene. The in-game table above predates this change.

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

### 后端能力与验证范围

| GPU／路径 | 中、高档优化机制 | 证据 |
|---|---|---|
| NVIDIA，ORT DirectML | 同一输入帧对内多相位共享推理主干和图重放；高档每对输入重新预处理两端帧 | RTX 5090D 原生 GPU、游戏实测 |
| AMD，Native DirectML | 多相位执行；3× 及以上异步相位执行；Native 高档另支持相邻帧对的端帧 GPU 特征缓存 | 9950X3D 集显功能实测 |
| Intel | `6f123d58` 已加入设备准入 | 源码支持，暂无实体 Intel GPU 验证 |

另一次 RTX 5090D Native DirectML 与 ORT 离屏 3× 四臂对照（每臂 14 对）中，Native 的 P50 未优于 ORT（中档 3.67 对 3.54 ms；高档 6.33 对 6.28 ms），因此 NVIDIA 路径仍使用 ORT。优化路径尚未取得硬件光流加速或 Tensor Core 加速证据。此表描述实现机制及验证范围，不代表硬件加速保证。

独立 Worker 固定于 [Veyra main 41c34fad](https://github.com/Likely7/Veyra-NRVideo/tree/41c34fad845625b09c5c553c6abf6a50da7d90f3)：原生 FP16 及异步粗光流方案已通过其他上游提交纳入，[PR #675](https://github.com/Likely7/Veyra-NRVideo/pull/675) 本身关闭但未合并。Veyra High 模型的可选 HUD 布局保护未接入 Nexus Worker；原 Frayxel-FG 增强 HUD 保护不变。下文 VFG 合成 HUD 对照测的是实际选择的后端，而非这一可选保护；实机人物边缘、拖影及主观画质仍待人工评价。

### 同条件离屏实测（正式生产后端）

![Stray 4K HDR10 VFG 从输入复制至输出 fence 可用的 P50](images/vfg-portable-replay.svg)

**RTX 5090D ·《迷失》Stray · 4K HDR10 · 快速转镜 · 正式生产 worker `df2ecdaa` · 光流短边 540。** 同一组游戏采集帧在同一 GPU 离屏回放，对比原版 CUDA 与实际跨进程优化版 DirectML。P50 为 GPU 消费者队列从一对输入开始复制到最后一张插帧输出 fence 可用的时间戳区间，包含传输和同步，并非独立 kernel 活跃耗时、游戏帧率或端到端延迟。

| 模型 | 倍率 | 原版 CUDA P50（ms） | 优化版 DirectML P50（ms） | 耗时变化 |
|---|---:|---:|---:|---:|
| 中 | 2× | 2.24 | 2.40 | +6.8% |
| 中 | 3× | 4.58 | 3.04 | -33.5% |
| 中 | 4× | 6.91 | 3.71 | -46.3% |
| 中 | 6× | 11.18 | 5.28 | -52.8% |
| 高 | 2× | 7.46 | 5.07 | -32.1% |
| 高 | 3× | 14.95 | 6.16 | -58.8% |
| 高 | 4× | 22.44 | 7.04 | -68.6% |
| 高 | 6× | 37.24 | 9.27 | -75.1% |

每轮保留 33–35 对输入，排除每次素材循环的首对，不使用末帧接首帧。中档 2×、高档 3× 各后端独立测试三轮，交替测试顺序，表中为三轮中位数的中位数；其他项目为单轮。中档 2× 三轮均较慢（+6.4% 至 +11.4%），高档 3× 三轮均较快（−58.6% 至 −59.0%）。

**同时关注长尾耗时。** 中档 2× 的 P95（三轮 P95 的中位数）：CUDA 2.44 ms、DirectML 5.59 ms；中档 3× 的 P95：CUDA 5.01 ms、DirectML 6.83 ms。中位耗时下降不代表长尾延迟一定下降或显示更流畅。

NVIDIA 已验证配置为 RTX 5090D 单卡同适配器（同 LUID）DirectML 推理；AMD Ryzen 9 9950X3D 集显另行完成 1080p 中、高档 2×、3×、6×、8× 功能测试，亦为同适配器，并非跨卡或实时性能验证。其他 NVIDIA 架构及其他厂商显卡（含 AMD、Intel 独显）等待社区验证。目前未实现不同 LUID 的跨适配器推理。另行进行纯纹理拷贝往返（RTX 5090D → AMD 9950X3D 集显 → RTX 5090D），各分辨率八轮中位耗时为 4K 6.70 ms、1080p 2.10 ms，逐像素一致；不包含推理。

### 实机对照：同限帧约 116 FPS，本次未省电

**《迷失》Stray、RTX 5090D、4K DX11、单 Pass NR、中档 3×、NVIDIA Streamline。** 同一冻结候选版本（`cfeec226`，切镜修订前）分别独立运行，两次均采集约 10 秒静止及约 1.8 秒短转镜。

| 阶段／后端 | 平均 FPS | 1% LOW | 平均 PCL（ms） | 平均整卡功耗（W） | 平均整卡显存（MiB） | 完整 3× 组 |
|---|---:|---:|---:|---:|---:|---:|
| 静止／CUDA | 116.09 | 94.47 | 53.12 | 420.82 | 16776 | 387/387 |
| 静止／DirectML | 116.09 | 96.95 | 47.93 | 426.96 | 15108 | 388/388 |
| 转镜／CUDA | 116.08 | 71.99 | 51.63 | 417.71 | 16789 | 69/69 |
| 转镜／DirectML | 116.06 | 71.58 | 52.19 | 423.46 | 15186 | 69/69 |

平均 FPS、PCL 来自 FrameView；1% LOW 与已上屏完整组来自物理 ETW；功耗和显存为整卡统计，非单进程。**两者均约 116 FPS，无缺失补帧组，本次限帧条件下 DirectML 未省电。** DirectML 整卡显存占用较低，静止 PCL 较低但转镜时略高。单次同场对照并不能说明其他游戏、倍率或排帧路径都会得到改善。

### 高档 6× 实机及倍率热切

**《迷失》Stray · RTX 5090D · 4K DX11 · 按 SDR 配置（未独立确认色彩空间）· NR 关闭 · 高档 6× · Streamline。** 两组游戏目录的 25 个安装文件中仅 ReShade.ini 不同，所比较用户设置仅推理后端（0/1）不同。单个严格配对样本，约 10 秒静止与 1.79 秒短转镜：

| 阶段 | 物理上屏 FPS CUDA／DirectML | 物理 1% LOW CUDA／DirectML | 平均整卡功耗（W）CUDA／DirectML | 完整 6× 组 CUDA／DirectML |
|---|---:|---:|---:|---:|
| 静止 | 116.10 / 116.08 | 101.82 / 92.67 | 454.19 / 217.86 | 194/194 · 194/194 |
| 转镜 | 116.07 / 115.99 | 76.21 / 74.10 | 453.55 / 215.09 | 35/35 · 34/34 |

本次短样本配对中整卡功耗下降约 52%，DirectML 物理 1% LOW 较低。FrameView 无可用数据，上屏帧率及完整组均来自物理 ETW。此结果不能推广为普遍省电。

另一次中档实机热切：Streamline 同局实测固定 2→4→3×（完整组分别 72／52／69），动态上限 4→2→4 对应实际最高 3→2→3×，并返回固定 3×。Nexus 软件排帧验证固定 2→4→3→8→3× 与动态上限 4→2→4；上限 2 对应 96/96 个完整 2× 组。固定 8× 阶段 204 个物理上屏事件均归于正确代次，共 26 基础帧和 178 生成帧、23 个完整 8× 组；并非每组均满 8×。动态上限是约束，并非要求每组使用上限倍率。
### 实机对照：高档 3× Nexus 排帧，本次同场实测明显降低功耗

![三种不同实机配置分别进行 CUDA 与 DirectML 整卡功耗对照](images/vfg-portable-live-power.svg)

**《迷失》Stray、RTX 5090D、4K DX11、NR 关闭、高档 3×、Nexus 软件排帧目标 116 FPS、版本 `8a5d8287`。** 相同存档、游戏构建、设置及转镜动作，两组均核实实际推理后端。分别采集约 10 秒静止和 1.8 秒短转镜。

| 阶段／后端 | 物理上屏 FPS | FrameView FPS | 物理 1% LOW | 平均整卡功耗（W） | 峰值整卡显存（MiB） | CPU（单逻辑核=100%） | 已识别生成／基础帧 |
|---|---:|---:|---:|---:|---:|---:|---:|
| 静止／CUDA | 114.80 | 114.71 | 67.65 | 430.50 | 13756 | 105.78% | 764/388 |
| 静止／DirectML | 114.83 | 114.89 | 70.42 | 316.52 | 13643 | 96.29% | 763/388 |
| 转镜／CUDA | 114.40 | 114.52 | 64.32 | 428.61 | 13763 | 105.83% | 135/69 |
| 转镜／DirectML | 114.10 | 114.22 | 69.44 | 314.21 | 13645 | 99.72% | 135/69 |

**上屏帧率基本相同，本次 DirectML 整卡功耗低约 114 W**（静止 −26.5%、转镜 −26.7%）。CPU 为游戏加 worker 在阶段起止点测得的合计占用；显存为整卡峰值而非单进程分配；PCL 数据不可用。FrameView 与物理 ETW 均显示约 114–115 FPS。DirectML 静止及两组转镜的补帧组归属不完整，已识别组中也有实际 2× 而非请求的 3×，不能视为全程完整 3×。

此前中档 3×、单 Pass NR、Streamline 对照未省电；两种配置的模型、NR 和排帧方式不同，不能将差异单独归因于其中一项。

### Stray 高负载组合：Luma scRGB、VSR 及双 Pass NR

**RTX 5090D · 4K DX11 · Luma HDR／scRGB 配置 · VSR 模式 2 · 双 Pass NR · 中档 3× · Nexus 软件排帧（目标 116 FPS）。** 两组同条件并核实实际推理后端；每组约 10.03 秒静止与 1.79 秒短转镜。

| 阶段／后端 | 物理上屏 FPS（帧数 N） | FrameView FPS（记录数 N） | 物理 1% LOW | 基础帧／生成帧 | 平均整卡功耗（W） |
|---|---:|---:|---:|---:|---:|
| 静止／CUDA | 92.81（931） | 92.90（941） | 30.53 | 370 / 561 | 581.16 |
| 静止／DirectML | 110.18（1105） | 110.25（1117） | 40.29 | 386 / 719 | 593.47 |
| 转镜／CUDA | 67.08（120） | 67.03（127） | 28.01 | 70 / 50 | 586.45 |
| 转镜／DirectML | 114.34（204） | 113.96（215） | 47.91 | 70 / 134 | 592.98 |

**本次短转镜基础帧数量相同，DirectML 多显示 47.26 FPS**，实际上屏生成帧由 50 增至 134。两组静止阶段补帧组归属均不完整；短转镜均完整归属，实际 1×／2×／3× 组数分别为 CUDA 23／44／3，DirectML 1／4／65。PCL 不可用。结果仅代表这一高负载组合和短转镜样本，不能推广至全部场景，也未观察到省电。

两组均检测到 Luma 色调映射 LUT，VSR 实际记录 FP16 线性 scRGB（DXGI space=1，`DXGI_FORMAT_R16G16B16A16_FLOAT`，NR=0+2）。这证实补帧前 VSR 的实际输入和双 Pass NR 状态。两组均请求 Nexus RenoFX（NRHdrBackend=1），上游 Luma 已输出 HDR。现有日志未证实这两组执行了独立的 Nexus SDR 转 HDR。未测得线缆输出编码，也未证实 VFG worker 采用原生 FP16 路径。
**同窗口实际帧节奏及开销。** DFT 为物理上屏时间戳之间的间隔（ms），N 为间隔样本数；CPU 为阶段边界采样的游戏与 worker 合计占用（单逻辑核=100%），显存为整卡峰值。

| 阶段／后端 | DFT 样本 N | DFT P95／P99（ms） | CPU | 峰值显存（MiB） |
|---|---:|---:|---:|---:|
| 静止／CUDA | 930 | 21.65 / 29.76 | 105.80% | 17746 |
| 静止／DirectML | 1104 | 12.92 / 21.48 | 106.57% | 16019 |
| 转镜／CUDA | 119 | 26.55 / 35.10 | 89.25% | 17852 |
| 转镜／DirectML | 203 | 11.47 / 18.94 | 87.46% | 16039 |

四个窗口 FrameView 均报告 OS 丢弃 Present 为 0；对历史 ETW 复播按相同 QPC 提交时间窗口独立计数，丢弃、结果未知的 Present 均为 0（CUDA 静止／转镜 N=930／119；DirectML N=1105／205）。提交与上屏时间窗口边界口径不同。转镜理论请求 140 张生成帧，CUDA／DirectML 实际少显示 90／6 张，分别有 23／1 个纯基础帧组。这是实际生成帧交付减少，不能等同已提交帧被丢弃。现有记录尚不足以独立区分未生成、主动回退以及已生成但未提交的相位。

### 实机对照：Nexus 内建 SDR 转 HDR 与 VFG 组合

**《迷失》Stray，RTX 5090D，4K DX11，内建 RenoFX HDR10（800 nits／纸白 203 nits），中档 3×，Streamline；NR、SR、VSR 关闭。** 两组均使用相同的 51 项 DEV 候选文件与存档场景，仅变更所选 VFG 推理后端。

| 阶段／后端 | 实际上屏 FPS | 1% LOW | PCL（ms） | 平均整卡功耗（W） | 峰值显存（MiB） | 完整 3× 组 | RenoFX 转换次数 |
|---|---:|---:|---:|---:|---:|---:|---:|
| 静止／CUDA | 116.08 | 95.43 | 50.72 | 222.45 | 14819.9 | 388/388 | +389 |
| 静止／DirectML | 116.08 | 95.32 | 56.75 | 214.00 | 13129.3 | 388/388 | +389 |
| 转镜／CUDA | 116.17 | 75.99 | 66.72 | 217.80 | 14838.3 | 70/70 | +70 |
| 转镜／DirectML | 116.03 | 78.61 | 62.15 | 210.49 | 13132.4 | 69/69 | +70 |

RenoFX 实际日志记录 SDR 输入（DXGI 色彩空间 0）与 HDR10 输出（R10G10B10A2，DXGI 色彩空间 12）；各测量阶段起止均报告 active／converted，期间转换成功计数增长。VFG 帧组由 ETW 物理上屏事件确认；PCL 是实测输入至基础帧延迟，功耗和显存为整卡统计。两后端均约 116 FPS，DirectML 本次降低约 7–8 W 功耗、约 1.65 GiB 峰值显存，静止与转镜 PCL 变化方向不同。游戏与 Worker 合计 CPU 样本（单逻辑核=100%）静止 119.82% 对 119.37%，转镜 117.23% 对 105.07%。本次是独立于上述外部 Luma HDR 的内建 SDR 转 HDR 与补帧组合实机确认，未逐帧测量线缆编码或推断普遍画质／性能优劣。

### Vulkan 实机对照：BG3

**《博德之门 3》、RTX 5090D、4K Vulkan、配置双 Pass NR 且 NR 实际开启、中档 3×、Nexus FG 输入／Streamline 输出。** 同条件静止阶段：

| 后端 | 物理上屏 FPS | 物理 1% LOW | 平均物理输入至基础帧 PCL（ms） | 平均整卡功耗（W） | 峰值整卡显存（MiB） | 完整 3× 组 |
|---|---:|---:|---:|---:|---:|---:|
| CUDA | 116.00 | 104.42 | 53.21 | 466.60 | 19550 | 388/388 |
| DirectML | 116.00 | 108.43 | 49.49 | 469.96 | 17757 | 387/387 |

本次 DirectML 同样维持约 116 FPS，整卡功耗略高而峰值显存较低。无 FrameView 和 CPU 读数；PCL 为物理输入至基础帧的计时口径，与前述 FrameView PCL 不同。短转镜期间物理上屏 FPS、1% LOW 均无可用读数；可归属的完整 3× 组为 CUDA 75/75、DirectML 74/75，后者覆盖不完整，不能据未归属的一组推断丢帧。

**《巫师 3》：** VFG 路线要求 Nexus FG 色彩帧输入，原生游戏帧生成输入不属于该 VFG 路线；游戏内关闭 FG 也不代表外部 Streamline 已释放窗口所有权。此次尝试未建立同条件、实际启用的 VFG 后端，不纳入 A/B 性能对照。

### DX12 实机对照：《女鬼桥》

**RTX 5090D · 按 SDR 配置 · DX12 · 单 Pass NR · 中档 3× · Nexus FG 输入／Streamline 输出。**

| 阶段／后端 | 物理上屏 FPS | 物理 1% LOW | 平均物理输入至基础帧 PCL（ms） | 平均整卡功耗（W） | 峰值整卡显存（MiB） | 完整 3× 组 |
|---|---:|---:|---:|---:|---:|---:|
| 静止／CUDA | 116.00 | 99.63 | 49.36 | 342.37 | 16707 | 388/388 |
| 静止／DirectML | 116.00 | 105.53 | 49.73 | 348.77 | 14825 | 387/387 |
| 转镜／CUDA | 115.99 | 109.30 | 66.21 | 343.07 | 16476 | 69/69 |
| 转镜／DirectML | 116.03 | 95.43 | 69.99 | 350.04 | 14825 | 69/69 |

两组在所测阶段均约 116 FPS，补帧组均完整。DirectML 静止峰值整卡显存少近 2 GiB，但整卡功耗略高；短转镜样本中 1% LOW 较低、PCL 较高。仅 DirectML 组实际启动独立 worker。两组安装候选恰逢 Intel 准入改动，worker、声明文本、对应源码归档三文件存在差异且 CUDA 未加载；公共 add-on／temporal 及 CUDA 路径二进制哈希一致，并非整个安装包逐字节相同。本轮仅确认按 SDR 配置测试，未独立取得实际输出色彩空间读数。

### DX12 高负载组合：真实 SR、VSR 与双 Pass NR

**《女鬼桥》· RTX 5090D · DX12 · 实际 NGX 1440p→4K SR · VSR 模式 2 · 双 Pass NR · 高档 4× · Nexus FG 输入／Streamline 输出。** 两组候选文件身份相同、除推理后端外设置一致。两组均记录实际 1440p→4K NGX 特征；约 10 秒静止窗口内 SR 来源序列持续推进，并观察到两次一组的 NR 执行（CUDA／DirectML 分别为 190／237 组、380／474 次 NR 执行）。NGX 总评估次数包含 NR，不能直接视为独立 SR 帧数。最后一次 VSR 记录证实窗口前或窗口内的 SDR space=0 输入及双 Pass NR 链路；这属于有界环节证据，非逐帧色彩空间证明。

| 阶段／后端 | 物理上屏 FPS | 物理 1% LOW | 平均物理 PCL（ms；样本 N） | 平均整卡功耗（W） | 峰值整卡显存（MiB） | 已归属 4× 组／批次 |
|---|---:|---:|---:|---:|---:|---:|
| 静止／CUDA | 92.58 | 40.65 | 198.25（48） | 593.79 | 18048 | 232/232 |
| 静止／DirectML | 115.80 | 84.17 | 77.47（48） | 536.06 | 17380 | 290/291 |
| 转镜／CUDA | N/A | N/A | 200.56（9） | 580.88 | 17807 | 40/40 |
| 转镜／DirectML | 116.03 | 98.80 | 103.48（10） | 536.92 | 17380 | 51/51 |

**静止样本中 DirectML 物理 FPS 从 92.58 提升至 115.80，物理输入至基础帧 PCL 从 198.25 降至 77.47 ms，平均整卡功耗下降 57.73 W。** DirectML 静止及 CUDA 转镜的组归属不完整，不能推断未归属的一组被丢弃。CUDA 转镜 FPS／1% LOW 无可用读数；短转镜缺乏有界逐帧 SR 评估证据。同条件通过的 DX12 组合链路及本次收益不代表其他场景亦可获得同等帧率或延迟改善。
### 画质及场景切换（离屏）

使用《迷失》真实留出帧、3× 和光流短边 540 比较 CUDA 与 DirectML：HDR 快速转镜的 PSNR 中档提高 3.61 dB、高档提高 2.95 dB；SDR 慢速转镜分别相差约 −0.01 / +0.00 dB；合成 HUD 样本分别相差 −0.03 / −0.04 dB。以上为样本级指标，不能据此判定整体画质优劣。

后续切镜修订（`df2ecdaa`）在确认切镜后使用较近的端帧。真实 Stray HDR/SDR 与合成 HUD 双模型共 96 张非切镜插帧在修订前后像素完全一致；三种合成切镜时刻下，各模型、各时刻均有 11/12 张输出保持一致，唯一改变的一相在两种切镜时刻得到改善，在另一种则变差。实际切镜发生在两输入帧之间的时间点可能未知，选取较近端帧也不一定能复现正确场景。上表实机数据来自此修订之前。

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
