# Scene Feed capture analysis

[English](#offline-replay) · [简体中文](#离线回放)

## DX11 scene GPU fixtures

The UE4 decoder and TAA/Unity scene suites run on WARP by default. The same executables accept an
explicit `--hardware` argument to run the existing assertions on an enumerated NVIDIA adapter.
Both modes print the device's actual adapter identity. This is offscreen GPU evidence; TAA/SR uses
a mock SR evaluator, not game or DLSS runtime validation.

两个 DX11 场景测试默认使用 WARP；显式传入 `--hardware` 后在实际 NVIDIA GPU 上执行相同的
像素、状态和回退检查。日志记录实际设备身份；离屏 TAA/SR 使用替身评估器，不替代游戏或 DLSS 实测。

From the repository root, use PowerShell 7 and a dedicated D-drive test directory:

```powershell
$out = Join-Path $PWD.Path ('tmp/scene-tests/' + [guid]::NewGuid().ToString('N'))
./tools/run-tests.ps1 -Suite scene-ue4-dx11,scene-taa-dx11 -DevControlMode Off -BuildOnly -OutputDirectory $out -UiPreview None
& "$out/scene-ue4-dx11/scene_ue4_dx11_tests.exe" --hardware
& "$out/scene-taa-dx11/scene_taa_dx11_tests.exe" --hardware
```

Repeat with `-DevControlMode On` and a new output directory for DEV. Omitting `--hardware` runs WARP.
The build-only receipt identifies the compiled inputs; record each executable's output and exit code separately.

## Offline replay

Use Python 3.10+ with NumPy and Pillow. Point the analyzer at **one** sample directory, such as the
folder containing the D3D11 `<frame>-<pass>.json` records. A native Upscaled
`nr-nexus-upscaled-replay-v1` directory with `frame-0.meta` also works. Keep captures and receipts local.
For motion refinement on matched depth inputs, see [Motion A/B](MOTION_AB.md).

```powershell
python -B tools/scene-feed/analyze.py tmp/scene-feed/turn-a --out tmp/scene-feed/fit
python -B tools/scene-feed/analyze.py tmp/scene-feed/turn-b --out tmp/scene-feed/check --rules tmp/scene-feed/fit/rules.json
python -B tests/test_scene_feed.py -v
python -B tests/test_scene_feed_temporal_passes.py -v
./tests/run-scene-feed-dx11-tests.ps1
```

1. Capture movement with changing speed or direction. Use at least three consecutive frames for discovery
   and at least 13 for validation. A static sample is useful as a negative control.
2. Review `report.json` and the numbered previews. The first row shows previous, current and reprojected
   luminance. The second shows zero-displacement error, warp error and XY motion in RG. Purple marks
   invalid projections. The previews use relative brightness and nearest-neighbor upsampling.
3. Replay the frozen `rules.json` on disjoint frames. Validation does not fit another direction, scale or binding.
   Repeated RGB content or source-frame identities invalidate that test. Exit code 0 means discovery finished
   or at least one frozen motion rule passed. Exit code 1 means no rule passed replay. Code 2 indicates bad input.

| Report field | Interpretation |
| --- | --- |
| `motion` | One color and motion binding per track. The signed scale converts `(raw.xy - bias)` to **current-to-previous color pixels**. The UE-style RG hypothesis masks clear values. A declared scale takes precedence. `resolved_axes` lists directions supported by a sign-flip comparison. |
| `pairs`, `controls` | Compare bilinear reprojection with zero displacement on the same valid pixels. Separate controls use reversed motion, individual axis flips, one-frame-old vectors and optional depth. The ratio is warped MAE divided by unwarped MAE in the supplied color encoding. |
| `depth` | Unit-range support, percentiles and visible-edge agreement. Orientation stays unknown without a declared convention. The analyzer cannot certify scene depth solely from these statistics. |
| `frames`, `constant_buffers`, `temporal_passes` | Observed scope and bindings, possible jitter or projection offsets in the original buffer, and a read-only UE4 SM5 dispatch check. Structural hints alone do not assign camera semantics, identify a main view or enable pass replacement. |

The scan tests pixel, guide-pixel, UV, NDC and applicable packed interpretations on a regular grid.
Each informative pair needs at least 2,000 valid points, 12% grid coverage and four active tiles.
A win requires a ratio below 0.90 and at least 55% of active tiles improving by over 5%.
Two informative pairs, a median ratio at most 0.85 and 75% wins can produce a `candidate`.
Independent `pass` requires at least 12 informative pairs, a median ratio at most 0.72 and 75% wins.
For inferred motion, the previous-motion control must distinguish timing on at least two pairs.
These are screening thresholds for motion reprojection only. They do not qualify runtime consumption,
GPU completion, final image quality or a game's compatibility.

### D3D11 motion family replay

To check a shared engine hint on a saved `capture-review` sample, build the optional CPU reader
once with the prepared host and MSVC. Run the following from the project root. Set `$game` to
the recording directory and substitute the recorded sample name and frame numbers. Repeat for
other games with the same verified database snapshot.

```powershell
$reader = ./tools/scene-feed/build-motion-family.ps1
python -B tools/scene-feed/replay_motion_family.py --reader $reader --snapshot database/scene-feed.json `
    --receipt "$game/scene-feed.json" --sample "$game/capture-review/02-turn" --frames 100 101 --compare-gpu
```

Select a single motion SRV with `--slot` if needed. Supported views are RG16F, RG16 UNORM and
RGBA16 UNORM. The reader uses the recorded engine verdict and native DX11 route. An unknown
family leaves the cold selection empty. `--shader` takes original shader bytes matching the
captured size and CRC for a separate shader binding lookup. `--compare-gpu` reads saved UE4
coverage and motion planes when available. It runs no GPU work.

The command prints a new `tmp/scene-feed/family/<id>/result.json` path. Compare `cold.queries`
including rule IDs with `without_database`, which can select the same built-in decoding.
`temporal_queries` and optional `shader_binding` describe the recorded pass independently.
Pixel errors use the motion source grid. GPU differences cover only pixels marked game-written
by both readings. An empty mask is a negative sample. Replay cannot establish which rule ran
in the original session or qualify runtime delivery or image quality.

### D3D11 temporal dispatch

`temporal_passes` reports `read_only_match`, `unverified` or `incompatible` for the UE4 profile.
`view_identified` may be absent, and `suppress_original` is always false. The Python tests check
capture metadata and reprojection. The PowerShell command runs synthetic D3D11 WARP capture,
decoding and private output-write tests with DEV control on and off.

For the UE4 TAA and TAAU shaders also used by Stray, the analyzer checks history continuity, projection,
depth and jitter before evaluating a separate `stray-ue4-camera` rule. This rule uses positive device Z
and the clip-to-previous transform only where `t3.r == 0`. Comparing jittered input colors adds previous
minus current raster jitter. The timing, sign, jitter-only and reversed-jitter controls use matching pixels.
Jitter alone cannot establish camera motion. `motion_sources` counts game-written pixels over the full
captured region, including explicitly encoded zero. Residuals above half a pixel distinguish disagreement
with the camera prediction. A moving object needs separate evidence. A camera rule cannot verify it.

During a DEV [DX11 capture](../game-test/README.md#scene-feed-采集dev), a UE4 dispatch decoded by the active
Scene Feed path also saves `decoded.motion_plane` (RG16F, previous UV minus current UV) and
`decoded.coverage_plane` (R8_UINT, 2 game, 1 camera, 0 missing). Compare the same coordinates in the raw
`t3` crop and these planes. Both clips stop at the active render bounds. The `motion`, `coverage` and `depth`
identifiers refer to the private D3D11 textures in this process. `reference_frame` identifies the matched
history input, or is null. `camera_known` only reports CPU camera validation. Match the stream, frame,
pass and resource to a separate SDK receipt to establish consumption.

The UE4 shader with CRC32 `3DE48FAE` can run at 1:1 or upscale. Use the active input clamp and output
extent to distinguish them. The texture pool may add padding. For TAAU, scene color, depth, velocity
and jitter use the active render grid. The history texture uses the output grid.
Equal file dimensions may cover different regions of these grids. The analyzer
checks the input bounds, history allocation and output size against the bound constants. Replaying a rule
requires the same dimensions and shader signature. Record a separate moving sequence for each configuration.
Use a static sequence to check history continuity and rejection of jitter-only motion.

#### Native five-tap camera evidence

The read-only `ue4-sm5-native-gaussian5/1` profile checks a second UE4 SM5 layout observed in
*The Bridge Curse*. Discovery uses the dispatch and constants without a game
or shader allowlist. It requires a common native grid, six SRVs (DXGI 2/10/21/11/22/10), one
RGBA16F UAV, and matching scene, depth, velocity and history crops. In this layout `b0.c28` holds
the render extent. The normalized Gaussian weights in `b0.c10..14.x` (up, left, center, right,
down) must agree with a coefficient of 2.29 and match the raster and view phase to 0.00001 px.
The report includes `filter_phase_px` and the independently observed `jitter_px_candidate`.

The `ue4-native-gaussian5-camera/1` rule freezes the observed shader, resource bindings and
dimensions. On at least two distinguishable pairs it requires a median gain of at least 5% over
the earlier motion, jitter alone, omitted jitter and reversed jitter. The history must favor the
earlier unjittered transform over the current one (`history_lag`). Short windows, missing history,
other filter kernels and conflicting phase evidence cannot establish an independent pass.
The motion test covers the empty-red camera region. The game-written velocity encoding remains
a hypothesis until it has separate evidence.

### Hardware HDR and depth-row checks

From the repository root, use the existing test runner with the matching shader include directory and companion DLL from the candidate build. Set `$out` to this run's project temporary directory.

```powershell
./tools/run-tests.ps1 -Suite fg-native -NativeCase video-sr-hardware,sdr-hdr-hardware -OutputDirectory "$out/hdr"
./tools/run-tests.ps1 -Suite temporal-submission -SceneHardware -TemporalCompanionPath $companion -ShaderIncludeDirectory $includes -OutputDirectory "$out/rows"
./tests/cross_api/scene_audit_dx12.ps1 -Hardware -OutputDirectory "$out/audit"
```

The HDR cases report `NATIVE_GPU+MOCK`: actual shader/color checks and mocked SDK delivery. The two depth cases report `NATIVE_GPU` and check decoded row orientation, independent Z convention and motion. Default WARP cases remain unchanged. These tests are not game or display validation.

### D3D11 and D3D12 resource census

Use a DEV candidate with the census recorder and the [protected runner](../game-test/README.md).
This mode records a bounded sample without requiring an engine match or a shader filter.
Prepare the plan, then pass its directory to the runner for a verified gameplay scene. RE4 uses
`-Scene checkpoint -CapturePlan $plan` with the existing reference and isolated deployment.

```powershell
$plan = python -B tools/game-test/scene_feed_capture.py prepare --mode census --samples turn --frames 27 --output-root tmp/scene-feed/census
# After capture, set $run to the protected run directory.
python -B tools/scene-feed/analyze.py "$run/capture-review/01-turn" --out "$run/census-report"
```

The default 3 frames check the observation path. Choose a multiple of 3 through 48. Each group has
two frame pairs, so the upstream motion check needs at least 24 frames and 16 informative moving
pairs in one sample. Inspect `scene-feed.json` for the session, transfer and skip counts. Keep the raw
`census.jsonl` and SFDUMP1 files local under `capture-review/` until review and cleanup.

`analyze.py` accepts a sample directory or its `census.jsonl`. It runs the pinned upstream analyzer.
In `report.json`, `inventory` includes observed resources without dumps and records skipped reads by
resource. D3D12 shader read counts remain unknown. Inspect `sessions[0]` for timing, depth, velocity,
matrix and camera tests. Its verdict concerns the observed motion and depth combination only.
An unobserved field, a refused session or a short sample cannot establish that a game lacks guides.
The bounded secondary geometry candidate scan includes RGBA16 UNORM after its original two-channel and RGBA16F candidates. The saved RG values retain the typed view's normalization; the original signed direction and bias hypotheses are audited before assigning motion semantics.
Exit 0 means analysis completed. Use the separate dispatch capture for `--rules` validation and live
receipts to establish runtime consumption.

For an offline Layer View, choose a source frame number from the timeline. The command below uses
`$frame` for that number and a fresh output directory. The same option works with a regular dispatch capture.

```powershell
python -B tools/scene-feed/analyze.py "$run/capture-review/01-turn" --layers $frame --out "$run/layers-$frame"
```

`report.json` lists saved PNGs and per-plane results under `layers.planes`. A timeline-only resource
appears as `metadata_only`. The RG preview scales channels separately until the encoding is known.
Use the decoded motion and reprojection views for direction checks. `layers.constants` relates
64-byte matrix candidates to recorded binding ranges. DX11 samples the first work's slots. DX12
records root CBV updates and how many bytes were readable. An empty list can mean that the capture
predates this metadata. These images and binding records stay with the local test artifacts.

### MFG-Unlocker cross-check

For a recognized UE4 camera track the same command also runs the
[upstream census analyzer](../../third_party/mfg-unlocker/tests/analyze_scenefeed_census.py).
`dash.source` records the version, commit and script SHA-256 checked against
[upstream.lock.json](../../third_party/mfg-unlocker/upstream.lock.json). A missing or mismatched copy
leaves the cross-check unavailable. To run its original synthetic tests, use
`python -B third_party/mfg-unlocker/tests/analyze_scenefeed_census.py --self-test`.

Read `motion[].dash.windows` alongside the Nexus result. Each contiguous window keeps the upstream
block matches, depth statistics, observed dispatch and SRV counts, matrix ranking, motion hypotheses
and timing probes. The adapter transforms `b1.c122` into the captured scene crop using the active
render size, then applies the raster jitter delta. Camera holes, game-written vectors and the subset
differing from camera motion by more than 0.5 px are audited separately. The last subset alone cannot
identify moving objects. Only the captured dispatch is visible. Full-frame pass counts, the depth
change between first read and present, and the main view remain unknown.

`comparison` lists conflicts and missing evidence. Aim for at least 16 informative moving pairs per
window. An upstream rejection for too few pairs stays visible even if a 12-pair Nexus replay passes.
The upstream ratio measures filtered log-luminance error after exposure compensation. Its diagnostic
search never changes the frozen Nexus rule, replay status or exit code.

### Capture contract

The shared [reader](scene_feed.py) accepts one `scene-feed/1` JSON object per pass, a JSONL file,
or a manifest with `schema` and `frames`. Manifest-level fields can be shared. A minimal pass looks like this.

```json
{
  "schema": "scene-feed/1", "api": "d3d11", "session": "sample-a", "stream": "1",
  "frame": 42, "pass": 78, "stage": "cs", "shader": "0x12345678",
  "candidates": [
    {"frame": 42, "kind": "color", "binding": "cs.srv.1", "format": 26,
     "width": 1280, "height": 720, "file": "42-color.bin"},
    {"frame": 42, "kind": "motion", "binding": "cs.srv.3", "format": 35,
     "width": 1280, "height": 720, "file": "42-motion.bin"}
  ]
}
```

- Use relative paths under the capture directory. Store little-endian texels with a DXGI number or
  typed DXGI name. `row_pitch` is in bytes and defaults to tightly packed. For cropped captures, set
  `source_width`, `source_height`, `x`, `y` on each texture. `width` and `height` describe the file.
  Other APIs may supply equivalent storage explicitly while retaining their own `api` and binding identities.
- Set `view`, `reset`, `qpc`, `qpc_frequency`, `jitter` (xy in color pixels) and `camera` matrices when known.
  A declared top-level `color` takes precedence over color candidates. Optional motion metadata includes
  `previous_frame`, `motion_scale` and `jittered`. Optional depth metadata includes `reversed`.
  For declared jittered vectors, the analyzer adds current minus previous jitter. Native Upscaled replay
  also shifts guide sampling by current jitter on the input grid.
- Skip gaps, resets, ambiguous passes and possible previous-output color aliases. Use stable shader
  and binding metadata across samples. Resource IDs and pass order are transient. Raw CB files contain
  the bound slice and carry `slot`, original byte `offset`, `size` and `file`.

## 离线回放

使用安装了 NumPy 和 Pillow 的 Python 3.10 或更高版本。按[上方命令](#offline-replay)分别传入两段采集的单个样本目录。
支持每次调用一份 JSON 的 DX11 采集、同一协议的 JSONL 或清单，以及已有的原生 Upscaled 回放目录。
输入字段和裁剪示例见[采集契约](#capture-contract)。采集及分析产物留在本地。使用同一深度比较运动细化时见[运动 A/B](MOTION_AB.md)。

1. 先录制至少 3 帧连续且速度或方向有变化的画面，另录至少 13 帧用于验证。静止片段可作为反例。
2. 检查 `report.json` 和预览图。上排为前帧、当前帧、重投影亮度，下排为零位移误差、重投影误差和用 RG 表示的 XY 运动，紫色表示无效区域。预览使用相对亮度。
3. 用 `--rules` 在独立样本回放已固定的绑定、方向和尺度。重复的 RGB 内容或来源帧身份会导致验证失败。退出码 0 表示分析完成或至少一条规则通过独立回放，1 表示独立回放没有通过项，2 表示输入错误。

方向统一为当前像素指向前帧的颜色像素位移。`resolved_axes` 标明有符号对照支持的轴。
每对有效帧至少需要 2,000 个有效点、12% 网格覆盖和 4 个活跃区块。
以相同有效区域上重投影与零位移平均绝对误差之比为依据。比值低于 0.90 且至少 55% 活跃区块改善超过 5% 时计为胜出。
两对有效帧、比值中位数不高于 0.85 且胜率达到 75% 可成为候选。独立通过要求至少 12 对有效帧、比值中位数不高于 0.72、胜率达到 75%。
推断出的运动还需至少两对样本能区分当帧与上一帧运动。静止、重置、断帧、重复调用和疑似历史颜色会单独记录。

通过范围仅限该组运动重投影。深度范围和边缘、常量缓冲区中的抖动或投影矩阵偏移、UE4 SM5 时域调用结构分别记录。
缺少来源证据时保留未知，不据此认定主视图、深度方向、真实相机、游戏接管、GPU 完成或最终画质。

### D3D11 引擎运动先验复验

按[上方命令](#d3d11-motion-family-replay)用已准备的宿主和 MSVC 编译一次 CPU 读取器。
将 `$game` 设为实录目录，填写实际样本名和帧号。用同一份已核数据库快照逐个复验不同游戏。
支持 RG16F、RG16 UNORM 和 RGBA16 UNORM。多个运动候选可用 `--slot` 指定。
按回执中的引擎判定和原生 DX11 路径查询，引擎未知时保留空的冷启动选择。
`--shader` 可传与原始字节数及 CRC 一致的着色器，另查实际着色器绑定。
`--compare-gpu` 只读取已有的 UE4 同帧覆盖和运动平面，全程无需 GPU。

命令输出新建的 `tmp/scene-feed/family/<id>/result.json` 路径。用 `cold.queries` 的规则 ID
核对共享来源，`without_database` 的内置读法可能相同。独立查看 `temporal_queries`
及可选 `shader_binding`。像素误差按运动源尺寸换算，GPU 差值只统计双方均标记游戏写入的点，
无写入的样本作为负例。该复验不推断原实机实际采用的规则、交付或画质。

### D3D11 时域调用

`temporal_passes` 按 UE4 调用结构标注 `read_only_match`、`unverified` 或 `incompatible`。
`view_identified` 可能缺失，`suppress_original` 恒为 false。上方 Python 测试核对采集元数据和重投影，
PowerShell 入口在普通与 DEV 两种配置下用 D3D11 WARP 检查合成采集、解码和私有输出写回。

对《迷失》等游戏使用的 UE4 TAA 和 TAAU 着色器，先核对历史链、投影、深度和抖动，再单独评估 `stray-ue4-camera` 规则。
仅在 `t3.r == 0` 的空洞内使用正值设备深度和前帧变换矩阵。比较两张带光栅抖动的输入色时叠加前帧减当帧的抖动差，
同区域比较错帧、反向、仅抖动和抖动反向。仅抖动的帧对不计入相机运动。`motion_sources` 按整个采样区域统计游戏写入的速度，
包括显式编码的零速度。与相机预测相差半像素以上的数量单列，动态物体仍需独立验证。

使用 DEV [DX11 采集](../game-test/README.md#scene-feed-采集dev)时，若当前 Scene Feed 实际解码了该 UE4 调用，
同帧文件还会保存 `decoded.motion_plane`（RG16F，前帧 UV 减本帧 UV）和 `decoded.coverage_plane`
（R8_UINT，2 为游戏写入、1 为相机重建、0 为缺失）。两张裁片在有效渲染区边界截断，按相同坐标与原始 `t3` 对照。
`motion`、`coverage`、`depth` 是本进程内的私有 D3D11 纹理标识。`reference_frame` 记录匹配的历史输入帧，未匹配时为 null。
`camera_known` 只反映 CPU 相机校验结果。实际消费需用流、帧、Pass 及资源标识关联对应 SDK 回执。

CRC32 为 `3DE48FAE` 的 UE4 着色器既可等尺寸处理，也可上采样。应以有效输入边界和输出尺寸区分，资源池可能另有填充。
TAAU 的场景色、深度、速度及抖动按有效渲染尺寸计算，历史纹理使用输出尺寸。即使文件尺寸相同，裁片对应的画面范围也可能不同。
分析器会根据绑定常量核对输入边界、历史纹理分配尺寸和有效输出尺寸。规则回放要求尺寸和着色器签名一致，
每种配置需单独录制运动片段。静止片段用于检查历史连续性和排除仅有抖动的误判。

#### 原生分辨率五点滤波相机证据

在《女鬼桥》中观察到另一种 UE4 SM5 布局。`ue4-sm5-native-gaussian5/1` 根据调用与常量只读识别，
发现阶段不需要指定游戏或着色器。要求原生输入输出网格一致、六个 SRV（DXGI 2/10/21/11/22/10）、单个 RGBA16F UAV，
且场景色、深度、速度、历史裁片匹配。此布局的 `b0.c28` 存放渲染尺寸。由 `b0.c10..14.x` 的上、左、中、右、下五个归一化权重
核验高斯系数 2.29，并要求反推相位与光栅和视图相位误差不超过 0.00001 像素。报告分别列出 `filter_phase_px` 与 `jitter_px_candidate`。

`ue4-native-gaussian5-camera/1` 固定实际着色器、绑定及尺寸。与上一帧运动、仅抖动、忽略抖动和反向抖动分别对照，
每项至少要有两对能区分的样本，误差改善中位数至少 5%。历史色还应更符合前一帧的无抖动变换（`history_lag`）。
短窗口、历史缺失、其他滤波器及相位矛盾均无法通过独立验证。相机评估限于红通道为零的区域，游戏写入的速度编码仍需另证。

### 物理 GPU HDR 与深度行序验证

使用[硬件测试入口](#hardware-hdr-and-depth-row-checks)及候选构建匹配的着色器和 companion DLL。
HDR 输出 `NATIVE_GPU+MOCK`，区分实际 GPU 像素处理与模拟 SDK 交付；两个深度入口输出 `NATIVE_GPU`，
检查解码行序、独立 Z 方向与运动数据。原 WARP 入口不变，这些用例不代替实机和送显验收。

### D3D11 与 D3D12 资源普查

使用支持普查的 DEV 候选和[受保护执行器](../game-test/README.md)。按[英文示例](#d3d11-and-d3d12-resource-census)
生成计划，在已核实的关卡录制。无需预先指定 Shader、引擎或已命中的 UE4 Pass。《生化危机 4》沿用已核验参考图及
隔离部署，传入 `-Scene checkpoint -CapturePlan $plan`。

默认 3 帧用于探查采集链路，可选 3 至 48 帧的整组三帧。每组只有两对相邻帧，上游完整运动判断需要同一样本至少
24 帧且有 16 对有效运动帧。用 `scene-feed.json` 核对会话、传输及跳过数量。原始 `census.jsonl` 和 SFDUMP1 文件
仅留在本次 `capture-review/` 内，复核后按执行器规程收尾。

`analyze.py` 从样本目录或其 `census.jsonl` 调用锁定的上游分析器。`report.json` 的 `inventory` 包含只在时间线出现的资源，
按资源保留跳过原因。DX12 着色器读取次数记为未知。`sessions[0]` 分别保留时序、深度、速度、矩阵和相机测量，综合结论
仅适用于本次观察到的运动与深度组合。未观察到、采集被拒或短样本均无法断定游戏缺少该字段。
普查沿用有限候选预算，先检查二通道和 RGBA16F，再检查次级几何目标中的 RGBA16 UNORM。导出保留实际视图归一化 RG 数值，由原有有符号方向、偏置和重投影审核判断运动语义。退出码 0 表示分析完成。
冻结规则 `--rules` 仍走原调用采集回放，实际消费另查运行回执。

离线 Layer View 以时间线中的源帧号为准。把帧号赋给 `$frame`，按[英文示例](#d3d11-and-d3d12-resource-census)
使用 `--layers $frame` 和新的输出目录。普通调用采集也可沿用该参数。查看 `report.json` 中的 `layers.planes`
了解每个平面保存的 PNG 和读取结果。只有时间线记录时显示 `metadata_only`。未知编码的 RG 预览按通道分别拉伸，
判断方向时查看已解码运动和重投影图。`layers.constants` 将完整落在绑定范围内的 64 字节矩阵候选关联到常量缓冲。
DX11 记录首个绘制或计算的槽位，DX12 记录根 CBV 更新和实际可读字节数，旧样本可能没有这些记录。
图片和绑定信息随本地测试产物一同保护和收尾。

### MFG-Unlocker 交叉核验

识别到 UE4 相机轨迹后，同一命令会调用[上游分析器](#mfg-unlocker-cross-check)。`dash.source` 记录版本、提交和脚本 SHA-256。
脚本缺失或与仓库锁文件不符时跳过执行，报告会注明原因。上游原版合成自测命令见英文小节。

`motion[].dash.windows` 按连续帧分别列出区块匹配、深度统计、观测到的调用与 SRV 读取次数、矩阵排名、运动假设和时间对照。
适配层按有效渲染尺寸将 `b1.c122` 换算到场景色裁片，再叠加光栅抖动差。相机补洞、游戏写入及写入值与相机预测相差超过
0.5 像素的子集分别评估，后者无法单独证明物体运动。采集仅覆盖所选调用，全帧调用总数、首次读取到呈现间的深度变化和主视图仍未知。

`comparison` 分列冲突和不足。每个窗口建议至少录到 16 对有效运动帧。即使 Nexus 达到 12 对并通过独立回放，上游仍按自身门槛保留样本不足结论。
上游误差比使用滤波和曝光补偿后的对数亮度。诊断搜索不会改写 Nexus 冻结规则、回放状态或退出码。
