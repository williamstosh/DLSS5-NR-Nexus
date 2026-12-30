# Offline motion A/B

[简体中文](#运动向量离线-ab)

Run the commands below from the repository root with Python 3.11+ and NumPy. The input is one continuous [Scene Feed](README.md) stream or a complete Upscaled replay directory. Each invocation writes a new JSON report. Use `captured` for a declared estimate and its confidence. To regenerate estimates from endpoint colors, compile the helper once and run `amd` or `nvof` separately. The helper reads the production Release library and compiled shaders from `--build`, which defaults to `build/`. Its default GPU vendor is NVIDIA. Use `--vendor 0x1002` for AMD hardware.

Supply current color, oriented `reference-depth` and explicit frame identities. GPU replay accepts `encoding` 0 for SDR RGBA8 upload or 1 for linear RGBA16F. The optional native motion reference uses the same current-to-previous pixel convention as captured estimates. Each vector field requires `previous_frame`, two-axis `motion_scale` and boolean `jittered`. A is the unchanged estimate. B uses the same flow and up to four nearby seeds with current and previous surface checks and a lower luminance residual. Per-sample means use the same support in both arms. The warp score shares input with candidate selection. Check the independent reference and held-out midpoint scores for regressions.

`--midpoint` uses only even endpoints for estimation. The evaluator compares a symmetric half-displacement blend with the original intervening frame, skipping irregular timestamps and resets. `--step N` subsamples scoring on a fixed grid. Sampling can miss thin edges. GPU output is read back before CPU refinement and scoring. Results do not measure real-time GPU overhead, FG provider output or visual acceptance.

## XeFG replay

The [XeFG fixture](../test-xefg-tensor.ps1) can run the Intel SDK offscreen on a D3D12 NVIDIA adapter. Prepare the host, shader compiler and locked Intel runtime as described in the script. Use `-ReplayDirectory` with `-BaselineOnly -Multiplier 2`, matching `-Width` and `-Height`, default offscreen output and `-SourceFps 0`. This mode skips synthetic scenes, warmup and timing. It reads a prepared directory. Ordinary Scene Feed captures need independent evidence for the camera, motion convention, color mapping and frame timing before conversion.

Supply one continuous view without resets, 3–64 consecutive frames (F), width 64–3840 and height 64–2160. These are fixture bounds. The SDK and GPU must support the original dimensions. Keep all planes registered to the same viewport, top row first, little-endian, tightly packed, four bytes per pixel. Include these six files and one UTF-8 `manifest.json`.

| File | Frames | Contents |
| --- | --- | --- |
| `source.r10` | F | R10G10B10A2 UNORM, R in the low bits, full-range BT.2020 PQ. Apply the same recorded exposure, gamut and luminance mapping to source and reference. |
| `depth.f32` | F | Float32 reverse device Z in [0,1], matching the projection. |
| `adjacent-ue4.rg16`, `adjacent-nvof.rg16` | F each | Game motion with camera reconstruction, and NVOF, each relative to the preceding frame. |
| `holdout-camera.rg16`, `holdout-nvof.rg16` | ceil(F/2) each | Camera reprojection and fresh NVOF history on indices 0,2,4,…, each relative to the preceding even endpoint. Keep odd frames out of both estimates. |

Use `schema="xefg-pq-reverse-z-v1"`, integer `width`, `height`, positive `qpc_hz`, and `sha256` mapping all six exact filenames to hex SHA-256. Each ordered `frames` item needs a consecutive integer `frame`, strictly increasing integer `qpc`, `jitter=[x,y]` in pixels (each within ±0.5), unjittered `view` and `projection` (16 finite numbers each, row-major, adjusted for any crop). A relative clip transform alone cannot supply both matrices. Use finite RG16F motion in pixels from current to previous, positive Y down, with jitter removed. Start each stream with a zero field for history reset.

For identical NVOF input bytes, the Python [motion_ab.replay](motion_ab.py) worker interface accepts `encoding=2` with packed `<u4` PQ and `<f4` reverse Z arrays of shape (height, width). The ordinary CLI above still uses 0 or 1. Reset at each stream's first frame. Subtract previous minus current raster jitter from measured raster displacements. Check the source hashes, adapter and motion provenance before interpreting the labels. The fixture verifies file sizes, identities and callback order. It cannot establish the origin of a supplied motion field.

The adjacent runs measure actual output differences without an intermediate reference. Only the holdout runs have original odd frames for scoring. The SDK phase is nominally 0.5. Check capture-time offsets and `base_comparison` separately. This measures the supplied sequence and mapping with the offscreen SDK, without measuring physical presentation or game performance.

### Scoring

From the repository root, set `$replay` to the prepared directory. Follow the [FG quality setup](../../tests/fg-quality.md) for `$py`, dependencies and weights. Omit `-AnalyzeReplay $score` for receipts and hashes only. The callback receives the output directory first, then the read-only input directory. It runs before cleanup of the generated-only `<variant>.r10` files. The [evaluator](../fg_quality.py) checks all complete groups, excludes irregular timing at the default 15% tolerance and reports PSNR, SSIM, LPIPS and temporal errors.

```powershell
$metadata = Get-Content -Raw -LiteralPath (Join-Path $replay 'manifest.json') | ConvertFrom-Json
$score = {
    param($outputDir, $sourceDir)
    $times = Join-Path $outputDir 'timestamps.csv'
    $rows = for ($i = 0; $i -lt $metadata.frames.Count; ++$i) {
        [pscustomobject]@{ index = $i; qpc = $metadata.frames[$i].qpc }
    }
    $rows | Export-Csv -NoTypeInformation -LiteralPath $times
    foreach ($arm in 'holdout-camera', 'holdout-nvof') {
        $receipt = Get-Content -Raw -LiteralPath (Join-Path $outputDir "$arm.json") | ConvertFrom-Json
        $phases = Join-Path $outputDir "$arm.csv"
        $receipt.generated | ForEach-Object {
            [pscustomobject]@{
                left = $_.left
                right = $_.right
                target = $_.left + 1
                phase = $_.phase.ToString([cultureinfo]::InvariantCulture)
            }
        } | Export-Csv -NoTypeInformation -LiteralPath $phases
        & $py -B ./tools/fg_quality.py --scene replay --variant $arm --factor 2 `
            --width $metadata.width --height $metadata.height --layout RGB10A2 --encoding pq `
            --source (Join-Path $sourceDir 'source.r10') --predictions (Join-Path $outputDir "$arm.r10") `
            --csv $phases --timestamps $times --out (Join-Path $outputDir "$arm-quality.json")
        if ($LASTEXITCODE -ne 0) { throw "Scoring failed for $arm" }
    }
}.GetNewClosure()
./tools/test-xefg-tensor.ps1 -ReplayDirectory $replay -BaselineOnly -Multiplier 2 `
    -Width $metadata.width -Height $metadata.height -AnalyzeReplay $score
```

## 运动向量离线 A/B

用同一批端点检验一次局部修正。A 为已有的估算向量，B 只在 A 周围选取同一估算器已经输出的候选。光流可以直接读入，也可以用编译好的生产伴随库在 DX12 上逐帧生成。选择、分组与评分都在 CPU 上执行。工具不修改游戏或默认算法。

## 运行

从项目根目录使用 Python 3.11+ 和 NumPy。输入可为 [Scene Feed](README.md) 清单或包含完整 `frame-*.meta` 的 Upscaled 回放目录。每次写入新的 JSON 报告，父目录应已存在。通过受保护的采集流程保存实机原始输入，完成复核后沿用采集器的收尾流程。

```powershell
python -B tests/test_motion_ab.py
python -B tools/scene-feed/motion_ab.py $capture $report --estimator captured

# 需要已经构建的普通 Release、同一构建树的着色器和对应 DX12 GPU。
$gpu = ./tools/scene-feed/build-motion-ab.ps1
python -B tools/scene-feed/motion_ab.py $capture $nvofReport --estimator nvof --gpu $gpu
python -B tools/scene-feed/motion_ab.py $capture $amdReport --estimator amd --gpu $gpu
python -B tools/scene-feed/motion_ab.py $capture $middleReport --estimator amd --gpu $gpu --midpoint
```

- `--build` 缺省为 `build/`，直接加载其中的伴随库与编译好的着色器。默认 NVIDIA 适配器，`--vendor 0x1002` 可选择 AMD 适配器。AMD 路径使用常规质量，NVOF 使用 Balanced 和默认网格请求。单次回放只调用一个估算器，回退会报错。程序逐帧等待 GPU 完成并读回 RG16F 运动与 R16F 置信度，不适合计时。原始帧在内存中传递。
- `--step N` 每 N 行、每 N 列取一个网格中心作为评分点，默认逐像素。上传和运动估算保留整帧，候选仍在原像素网格选择。较大步长会漏掉细线。
- 仅比较一条连续的流和视图。重置及预热帧列在 `skipped`。空结果会写出原因并以非零码退出。报告记录逐帧输入哈希、采样数、生产库与着色器身份、驱动和分析网格。

## 输入约定

Scene Feed 需要明确绑定 `color`，每项纹理都要有匹配的 `frame`。仅使用已确认的 `candidates[].role`。Upscaled 回放已有原生运动、裁剪、缩放、深度方向与 jitter 信息，可直接用于 GPU 估算。Scene Feed 的导引须已对齐到颜色视口，异尺寸采用点采样。GPU 模式要求帧上声明 `encoding`，0 为 SDR，上传 RGBA8，1 为线性，上传 RGBA16F。评分保留原输入的 RGB 数值，不跨编码合并。

| role | 用途与字段 |
| --- | --- |
| `reference-depth` | 必填。设备深度，`kind=depth` 并声明布尔 `reversed`。按反向 Z 统一，排除清屏、越界、非有限样本，拒绝无深度变化的平面。 |
| `estimated-motion`、`confidence` | `captured` 必填。两项的 `previous_frame` 都需等于前一帧。运动的 `kind=motion`，`motion_scale=[x,y]` 将原通道值乘为当前到前帧的颜色像素偏移，向下为正 Y。`jittered=true` 时需要两帧以颜色像素表示的 `jitter`，否则明确填 `false`。 |
| `native-motion` | 可选，与估算运动使用相同坐标约定，仅用于独立评分。 |
| `dynamic-mask`、`disocclusion-mask` | 可选，需来自独立标注或渲染真值，全尺寸单通道，以 0.5 为阈值。缺失时不推测物体或相机运动。 |

相机只作独立对照。在帧的 `camera` 中声明 `convention="d3d-row-vector-unjittered-reversed-z"`、`previous_frame` 和 16 元素的 `clip_to_previous_clip`。该约定使用无抖动的反向 Z 坐标，行向量右乘按行排列的矩阵。输入应有独立的视口和矩阵证据，工具不会从原始常量自动认定矩阵。投影结果的上一帧深度须与实际读取位置相符。

## 指标与局限

一次只检查相距两像素的上下左右四个种子。仅当当前近邻、该候选投到上一张深度图的位置均与当前表面相符，置信度足够且归一化亮度残差降低时才替换。局部修正每轴上限为八个源像素，以减少重复纹理的远距离误配。阈值是待检验的实验参数。深度直接比较无法补偿相机前后移动和物体的轴向运动。

| 报告项 | 含义 |
| --- | --- |
| `summary`、`pairs` | 分别为逐样本加权汇总、逐对数据。`count` 为分组点数，`changed` 为向量改写数，`seed_trials` 是通过预筛后实际检测的候选数。分组可能重叠。每项指标的 `n` 为共同有效样本数，`a`、`b` 为均值，`worse` 为 B 的误差较 A 增加超过 1e-6 的点数。 |
| `warp_rgb_mae` | 前帧向当前帧重投影的 RGB 平均绝对误差。选种也用了这对颜色，因此该项下降有选择偏差。 |
| `native_distance_px` | 与通过深度、颜色及投影范围检查的原生向量的平均欧氏距离，单位为源像素。`native_consistent` 仅表明这些检查一致，重复纹理和低纹理区域仍有歧义。`native_unverified` 不能作为运动真值。 |
| `camera_distance_px` | 估算向量与相机重投影之间的平均距离，仅统计深度投影相符的点。`camera_native_agree` 和 `camera_native_diverge` 按相机与原生运动相差是否超过 1.5 像素分组。差异也可能来自配准或输入误差，动态物体仍需独立标注。 |
| `matched`、`possible_reveal`、`edge`、`thin` | 按 A 的对应、前帧更近的表面、当前深度边缘和相对两侧均有深度跳变的细结构分组。疑似显露与独立反遮挡标注分列。 |
| `midpoint_rgb_mae` | `--midpoint` 只提交序号 0、2、4 等端点，使用两端各半个位移采样并取平均，与被留出的原始奇数帧比较。只接收单调的 `source_ns` 或 `qpc`，任一相邻间隔偏离全序列中位数超过 15% 时跳过该组。原生 M 指向相邻帧，不能给两帧跨度作真值。 |

中点指标仅评估固定的简单双侧采样器。真实录制的端点可能已有 TAA 历史，合成输入需独立渲染中间帧。报告不能推导实际 FG 输出画质、运行开销或视觉验收结果。

## XeFG 离屏回放

[原生夹具](../test-xefg-tensor.ps1) 可在 NVIDIA D3D12 设备上离屏调用 Intel SDK。按脚本要求准备宿主、着色器编译器和锁定的 Intel 运行库。指定 `-ReplayDirectory`、`-BaselineOnly -Multiplier 2` 和匹配的 `-Width`、`-Height`，保留默认离屏接收器和 `-SourceFps 0`。此模式跳过合成场景、预热和计时。普通 Scene Feed 采集须有独立相机、运动约定、颜色映射和时间证据，才能转换为此目录。

输入同一视角连续 3–64 帧，记为 F，期间无重置。夹具允许宽 64–3840、高 64–2160，实际尺寸须由 SDK 与 GPU 支持。所有平面对齐同一视口，自上而下、小端、紧密排列，每像素四字节。目录中提供以下六个文件和 UTF-8 的 `manifest.json`。

| 文件 | 帧数 | 内容 |
| --- | --- | --- |
| `source.r10` | F | R10G10B10A2 UNORM，R 位于低位，全范围 BT.2020 PQ。端点和留出图使用同一套有记录的曝光、色域和亮度映射。 |
| `depth.f32` | F | 与投影匹配的 Float32 反向设备深度，范围 [0,1]。 |
| `adjacent-ue4.rg16`、`adjacent-nvof.rg16` | 各 F | 游戏运动结合相机重建、NVOF，分别指向上一帧。 |
| `holdout-camera.rg16`、`holdout-nvof.rg16` | 各 ceil(F/2) | 仅取 0、2、4 等偶数端点，以相机重投影或独立重建的 NVOF 历史指向上一偶数端点。两臂均不使用奇数帧估计运动。 |

清单填 `schema="xefg-pq-reverse-z-v1"`、整数 `width` 和 `height`、正整数 `qpc_hz`。`sha256` 以六个完整文件名为键，值为对应 SHA-256 十六进制字符串。`frames` 按序逐帧提供连续整数 `frame`、严格递增整数 `qpc`、像素单位的 `jitter=[x,y]`（每轴 ±0.5 内）、无抖动的 `view` 和 `projection`（各 16 个有限值，行主序，已按裁剪区域校正）。仅凭跨帧裁剪空间变换无法恢复这两份矩阵。运动使用有限 RG16F，当前至前帧的像素位移，Y 向下为正，去除抖动。每条流首帧用零场重置历史。

要向 NVOF 送入与 SDK 相同的字节，可在 Python [motion_ab.replay](motion_ab.py) 使用 `encoding=2`，输入形状均为 (高,宽)，颜色为打包的 `<u4` PQ，反 Z 为 `<f4`。上方常规 CLI 仍用 0 或 1。每条流从首帧重置，光栅位移减去前帧抖动与当前抖动之差。夹具核对文件长度、身份和回调次序，所提供运动的来源仍须采集方核实，比较前检查哈希与设备身份。

在仓库根目录将 `$replay` 设为输入目录，按[画质规程](../../tests/fg-quality.md) 准备 `$py`、依赖和权重，运行[评分示例](#scoring)。省略 `-AnalyzeReplay $score` 时只保留回执与哈希。回调先接收输出目录，再接收只读输入目录，在仅含生成帧的 `<variant>.r10` 退役前运行。[评分器](../fg_quality.py) 核对全部完整组，按默认 15% 容差排除时间异常组，输出 PSNR、SSIM、LPIPS 和时域误差。

相邻帧组没有实录中间参考，只能比较输出差异。隔帧组用真实奇数帧评分。SDK 名义相位为 0.5，须另查采集时间偏差和 `base_comparison`。结果仅覆盖此输入和映射下的离屏 SDK 输出，不涵盖物理送显和游戏性能。
