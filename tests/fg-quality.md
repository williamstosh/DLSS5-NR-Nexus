# Nexus FG quality standard and evaluator

This evaluator consumes a tightly packed native real-frame sequence and actual per-phase outputs produced from a decimated version of that sequence. Alpha is ignored. Input and predictions must match resolution, layout and encoding. The CSV columns are `left,right,target,phase,full_ms,producer_ms,local_vram_bytes`, with one prediction image per row and zero-based source indices. Each group must contain exactly all interior hold-outs. Supply a native timestamp CSV `index,qpc` for real comparisons; the evaluator excludes entire groups with missing/uneven cadence (default tolerance 15% of median observed native interval) before computing scores. No synthetic reference or optical-flow extrapolation replaces a missing true frame.

Install into a D-only project test dependency directory (not a system environment); for example, under PowerShell 7:

```powershell
$t = (Resolve-Path tmp/frayxel-quality-metrics).Path
$env:TEMP = $env:TMP = $env:TMPDIR = $t
$env:PYTHONDONTWRITEBYTECODE = '1'
$env:TORCH_HOME = Join-Path $t 'torch'
$env:PIP_CACHE_DIR = Join-Path $t 'pip-cache'
$env:PYTHONPATH = Join-Path $t 'deps'
$py = '.local/game-compare-venv/Scripts/python.exe'
& $py -B -m pip install --target $env:PYTHONPATH --extra-index-url https://download.pytorch.org/whl/cpu 'torch==2.6.0+cpu' 'torchvision==0.21.0+cpu' 'lpips==0.1.4' 'scipy==1.15.3' 'numpy==2.4.6'
& $py -B tests/test_frayxel_quality.py
& $py -B tools/fg_quality.py --source $t/frames.raw --predictions $t/predictions.raw --csv $t/predictions.csv --timestamps $t/timestamps.csv --width 1920 --height 1080 --layout RGBA8 --encoding srgb --scene example --variant example --out $t/report.json
```

- PSNR: RGB code values normalized to [0,1], pooled MSE then logarithm; identical images have zero MSE and an undefined finite PSNR (JSON null). SSIM uses RGB channel mean, 11×11 Gaussian window (sigma 1.5), valid interior, K1=.01 and K2=.03. PQ values remain PQ for PSNR/SSIM; do not aggregate with SDR.
- LPIPS: AlexNet/ImageNet with LPIPS calibrated v0.1, official PyTorch model file and BSD LPIPS package's calibrated weights validated by full SHA-256. Both frames use identical conversion. SDR code values directly serve as sRGB; PQ is decoded to nits, transformed BT.2020→BT.709, and Reinhard luminance-compressed with fixed 203-nit reference and sRGB transfer. No adaptive exposure or per-model fit. Longest dimension is reduced to 512 using identical antialiased bilinear resampling; LPIPS is a reduced-resolution perceptual score, not native-resolution HDR visibility. Native RGB PSNR and SSIM remain full-resolution.
- Temporal delta MAE: measured generated consecutive RGB-code differences minus exact true consecutive differences (including left and right endpoints), then absolute mean. Lower is better. It is a temporal fidelity measure, not a complete motion perception model. All summaries include individually generated phases only; separate edge metric includes endpoint transitions. Bootstrap intervals sample whole groups with replacement (1000 deterministic resamples); they are descriptive within this captured scene, not confidence for all games. Reported GPU times and VRAM are averaged by prediction row; refer to producer manifest for exact batch timing interpretation.

Weights and software are test-only, not shipped. Model sources: [torchvision AlexNet](https://download.pytorch.org/models/alexnet-owt-7be5be79.pth) (torchvision BSD code; pretrained ImageNet model) and [LPIPS](https://github.com/richzhang/PerceptualSimilarity) (BSD package). LPIPS calibration comes from pinned lpips 0.1.4. The evaluator validates both exact hashes at runtime, stores them and raw input hashes in each report.

## Acceptance standard

1. **Inputs and provenance.** Prefer consecutive real native-rendered frames with all interpolation disabled, drawn from identical scene, camera trajectory, native resolution, source format/color encoding, exposure and frame interval. Keep the source manifest, original frame IDs and clock timestamps, capture method, frame hashes, GPU/driver/runtime versions, exact generator parameters and output hashes. Different algorithms receive exactly the same decimated source frames and phases; never score a result against a separately replayed game. Native high-rate capture is not inferred from FPS or a recording container. If capture only demonstrates compositor sampling or has gaps, label the evidence accordingly.
2. **Held-out truth.** Factor N uses real indices 0,N,2N,…; evaluate actual outputs at left+j for each real hold-out j=1,…,N−1, and validate actual execution order, timestamps and format. Exclude all algorithm comparisons for a group whose cadence or truth is invalid. Missing generated phases/runtime failures are reported separately; do not substitute endpoints or treat fallback as successful interpolation.
3. **Scores.** Report absolute PSNR, SSIM, LPIPS and temporal-difference MAE by scene, phase and actual multiplier; record identical/pinned frames, temporal artifacts and unsupported cohorts separately. Report native GPU-complete generated group time, actual producer GPU time (if measured distinctly), upload/copy and synchronisation costs, first-call initialization, steady-state P50/P95, and peak/additional VRAM if available. Prefer randomly interleaved variants with the same explicit warm-up/sample count and record actual order. The upstream benchmark's 8 warm-ups and 32 runs for 2×–6× are a useful steady-state default; report departures for focused offline runs. A synthetic/isolated timestamp is not full game frame latency or actual scanout. Keep kernel, SDK batch and complete renderer path timings distinct.
4. **Comparison/decision.** Same scene, phase, dimensions, encoding and factor only. Pair candidate vs baseline and report both absolute scores and paired changes; report sample count, within-scene variation and known visual observations. Do not average SDR and PQ metrics or infer global quality from one scene or a relative score. No universal PSNR/SSIM cutoff applies to all generators. A performance optimization is a product candidate only if it actually improves complete execution while delivering acceptable measured quality, memory and stability under the intended input. Model or scoring changes must be separated from hardware acceleration. For true fidelity and compatibility still verify actual game outputs and physical frames independently with existing game probes; record subjective ghosting, flicker, HUD/readability, HDR appearance and perceived smoothness as visual acceptance rather than declaring them solved from numeric metrics alone.

## Reusable analytic test set (no game)

Generate exact known frame positions with the shared generator. Its bandlimited pattern matches the mathematical fixture already used by `tests/frayxel_gpu.cpp`, with additional fast occlusion and reveal, screen-fixed HUD, and smooth brightness-change scenes. These are deterministic analytic code values, not game captures or photometric HDR models. Select SDR RGBA8 or PQ RGB10A2 containers, never substitute one for the other.

```powershell
& $py -B tools/fg_quality_fixture.py --out tmp/fg-quality/occlusion --scene occlusion
& $py -B tools/fg_quality_fixture.py --out tmp/fg-quality/hud --scene hud --layout RGB10A2
& $py -B tests/test_fg_quality_fixture.py
```

Available scenes: `bandlimited` (translation), `occlusion` (fast translation, moving foreground and reveal), `hud` (same moving scene with static checker/bar/crosshair), `illumination` (moving texture plus exposure-like change). Default 512x256, 13 exact samples; alter dimensions and sample count explicitly when needed. Generator writes packed raw frames, synthetic equal-tick timestamps and hashed provenance. Run the normal model-calling native GPU producer on these sequences (for Frayxel/VFG see `tools/test-frayxel-quality.ps1`), then score with the identical evaluator. Input/metrics alone do not establish actual model execution. Short analytic tests are suitable for frequent regression; representative held-out native scenes remain the quality acceptance reference.

Upstream reference: Frayxel pinned research source `docs/benchmarks/half_luma` and batch benchmark. Its 26 SDR clip, 2×/4× SSE and GPU randomized interleaving method informs this standard, but upstream narrow GPU timing excludes history/copies and its relative comparisons are not treated as Nexus native-image or end-to-end performance measurements.