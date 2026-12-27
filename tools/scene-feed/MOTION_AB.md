# Offline motion A/B

[简体中文](#运动向量离线-ab)

Run the commands below from the repository root with Python 3.11+ and NumPy. The input is one continuous [Scene Feed](README.md) stream or a complete Upscaled replay directory. Each invocation writes a new JSON report. Use `captured` for a declared estimate and its confidence. To regenerate estimates from endpoint colors, compile the helper once and run `amd` or `nvof` separately. The helper reads the production Release library and compiled shaders from `--build`, which defaults to `build/`. Its default GPU vendor is NVIDIA. Use `--vendor 0x1002` for AMD hardware.

Supply current color, oriented `reference-depth` and explicit frame identities. GPU replay accepts `encoding` 0 for SDR RGBA8 upload or 1 for linear RGBA16F. The optional native motion reference uses the same current-to-previous pixel convention as captured estimates. Each vector field requires `previous_frame`, two-axis `motion_scale` and boolean `jittered`. A is the unchanged estimate. B uses the same flow and up to four nearby seeds with current and previous surface checks and a lower luminance residual. Per-sample means use the same support in both arms. The warp score shares input with candidate selection. Check the independent reference and held-out midpoint scores for regressions.

`--midpoint` uses only even endpoints for estimation. The evaluator compares a symmetric half-displacement blend with the original intervening frame, skipping irregular timestamps and resets. `--step N` subsamples scoring on a fixed grid. Sampling can miss thin edges. GPU output is read back before CPU refinement and scoring. Results do not measure real-time GPU overhead, FG provider output or visual acceptance.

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
