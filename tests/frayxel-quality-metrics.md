# Held-out game-frame quality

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
& $py -B tools/frayxel-quality.py --source $t/frames.raw --predictions $t/predictions.raw --csv $t/predictions.csv --timestamps $t/timestamps.csv --width 1920 --height 1080 --layout RGBA8 --encoding srgb --scene example --variant example --out $t/report.json
```

- PSNR: RGB code values normalized to [0,1], pooled MSE then logarithm; identical images have zero MSE and an undefined finite PSNR (JSON null). SSIM uses RGB channel mean, 11×11 Gaussian window (sigma 1.5), valid interior, K1=.01 and K2=.03. PQ values remain PQ for PSNR/SSIM; do not aggregate with SDR.
- LPIPS: AlexNet/ImageNet with LPIPS calibrated v0.1, official PyTorch model file and BSD LPIPS package's calibrated weights validated by full SHA-256. Both frames use identical conversion. SDR code values directly serve as sRGB; PQ is decoded to nits, transformed BT.2020→BT.709, and Reinhard luminance-compressed with fixed 203-nit reference and sRGB transfer. No adaptive exposure or per-model fit. Longest dimension is reduced to 512 using identical antialiased bilinear resampling; LPIPS is a reduced-resolution perceptual score, not native-resolution HDR visibility. Native RGB PSNR and SSIM remain full-resolution.
- Temporal delta MAE: measured generated consecutive RGB-code differences minus exact true consecutive differences (including left and right endpoints), then absolute mean. Lower is better. It is a temporal fidelity measure, not a complete motion perception model. All summaries include individually generated phases only; separate edge metric includes endpoint transitions. Bootstrap intervals sample whole groups with replacement (1000 deterministic resamples); they are descriptive within this captured scene, not confidence for all games. Reported GPU times and VRAM are averaged by prediction row; refer to producer manifest for exact batch timing interpretation.

Weights and software are test-only, not shipped. Model sources: [torchvision AlexNet](https://download.pytorch.org/models/alexnet-owt-7be5be79.pth) (torchvision BSD code; pretrained ImageNet model) and [LPIPS](https://github.com/richzhang/PerceptualSimilarity) (BSD package). LPIPS calibration comes from pinned lpips 0.1.4. The evaluator validates both exact hashes at runtime, stores them and raw input hashes in each report.
