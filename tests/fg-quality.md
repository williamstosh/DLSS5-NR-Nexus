# Nexus FG quality standard and evaluator

This evaluator consumes a tightly packed native real-frame sequence and actual per-phase outputs produced from a decimated version of that sequence. Alpha is ignored. Input and predictions must match resolution, layout and encoding. The CSV columns are `left,right,target,phase,full_ms,producer_ms,local_vram_bytes`, with one prediction image per row and zero-based source indices. Declare the expected fixed multiplier with `--factor N`. For a sequence of F source frames the complete groups must be exactly (0,N), (N,2N), … through floor((F−1)/N) groups. Supply every interior hold-out in packed raw/CSV order, with phase j/N (six-decimal CSV round-off accepted); any missing group, missing phase, duplicate, reorder, overlap, wrong multiplier or wrong phase fails before scoring. Only an incomplete trailing source interval is omitted. Supply a native timestamp CSV `index,qpc` for real comparisons; the evaluator excludes entire groups with missing/uneven cadence (default tolerance 15% of median observed native interval) before computing scores. No synthetic reference or optical-flow extrapolation replaces a missing true frame.

Install into a D-only project test dependency directory (not a system environment); for example, under PowerShell 7:

```powershell
$t = (Resolve-Path tmp/frayxel-quality-metrics).Path
$env:TEMP = $env:TMP = $env:TMPDIR = $t
$env:PYTHONDONTWRITEBYTECODE = '1'
$env:TORCH_HOME = Join-Path $t 'torch'
$env:PIP_CACHE_DIR = Join-Path $t 'pip-cache'
$env:PYTHONPATH = Join-Path $t 'deps'
$py = '.local/game-compare-venv/Scripts/python.exe'
& $py -B -m pip install --target $env:PYTHONPATH --extra-index-url https://download.pytorch.org/whl/cpu 'torch==2.6.0+cpu' 'torchvision==0.21.0+cpu' 'lpips==0.1.4' 'scipy==1.15.3' 'numpy==2.4.6' 'opencv-python-headless==4.11.0.86'
& $py -B tests/test_fg_quality_manifest.py
& $py -B tests/test_frayxel_quality.py
& $py -B tools/fg_quality.py --source $t/frames.raw --predictions $t/predictions.raw --csv $t/predictions.csv --timestamps $t/timestamps.csv --factor 3 --width 1920 --height 1080 --layout RGBA8 --encoding srgb --scene example --variant example --out $t/report.json
```

- PSNR: RGB code values normalized to [0,1], pooled MSE then logarithm; identical images have zero MSE and an undefined finite PSNR (JSON null). SSIM uses RGB channel mean, 11×11 Gaussian window (sigma 1.5), valid interior, K1=.01 and K2=.03. PQ values remain PQ for PSNR/SSIM; do not aggregate with SDR. The optional pinned OpenCV Gaussian implementation evaluates the exact same local-window definition as SciPy; the valid interior excludes boundary behavior. On a two-frame 3840×2160 native PQ sample the SSIM computation improved from 1.378 s to 0.477 s (2.89×), absolute score difference 2.52e−8. Reports record the implementation; deterministic positive/negative equivalence checks cover random shifts, near-identical flat areas, impulses and identity.
- LPIPS: AlexNet/ImageNet with LPIPS calibrated v0.1, official PyTorch model file and BSD LPIPS package's calibrated weights validated by full SHA-256. Both frames use identical conversion. SDR code values directly serve as sRGB; PQ is decoded to nits, transformed BT.2020→BT.709, and Reinhard luminance-compressed with fixed 203-nit reference and sRGB transfer. No adaptive exposure or per-model fit. Longest dimension is reduced to 512 using identical antialiased bilinear resampling; LPIPS is a reduced-resolution perceptual score, not native-resolution HDR visibility. Native RGB PSNR and SSIM remain full-resolution.
- Temporal delta MAE: measured generated consecutive RGB-code differences minus exact true consecutive differences (including left and right endpoints), then absolute mean. Lower is better. It is a temporal fidelity measure, not a complete motion perception model. All summaries include individually generated phases only; separate edge metric includes endpoint transitions. Bootstrap intervals sample whole groups with replacement (1000 deterministic resamples); they are descriptive within this captured scene, not confidence for all games. Reported GPU times and VRAM are averaged by prediction row; refer to producer manifest for exact batch timing interpretation.

When two variants generate byte-for-byte identical complete predictions, `--reuse-report` may name an earlier report. It verifies source, prediction and timestamp SHA-256, all ordered phase keys, metric backend/weights and settings before reuse, retains pixel/temporal scores exactly and recomputes each current CSV's independent GPU timing and VRAM summaries. No score reuse on approximate or differently ordered outputs. For CPU-only parallel scoring, use bounded workers with explicit `NEXUS_FG_METRIC_THREADS`, and do not overlap GPU performance measurement.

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

For controlled version or transport comparisons, build once and run the exact same executable with each verified runtime path (the SDKs and VFG runtime stay read-only). This also avoids needless recompiling between measured cases:

```powershell
./tools/test-frayxel-quality.ps1 -BuildOnly -OutputDirectory tmp/fg-quality/fixture
$fixture = (Resolve-Path tmp/fg-quality/fixture/quality_gpu.exe).Path
# $runtime is the exact locked source-built Frayxel DLL; $vfg is the actual VFG runtime directory.
# Use a fresh per-case output directory under project tmp, and the same source/timestamps across variants.
& $fixture "$dataset/frames.raw" $case $width $height RGBA8 4 fx0 $runtime $vfg
```

`RGBA8_TYPELESS` and `RGB10A2_TYPELESS` exercise the corresponding input resource views without changing the encoded source pixels; use the typed format as the paired control and inspect the actual recorded `input_path`, SDK version and capability values. The extra input copy is excluded neither from the complete production/readback timing nor from the resource accounting. For a requested upstream version upgrade, paired quality and cost measurements characterize the new version and its consequences; they do not condition whether that explicitly requested upgrade is implemented. Resolve actual functional regressions separately.
Upstream reference: Frayxel pinned research source `docs/benchmarks/half_luma` and batch benchmark. Its 26 SDR clip, 2×/4× SSE and GPU randomized interleaving method informs this standard, but upstream narrow GPU timing excludes history/copies and its relative comparisons are not treated as Nexus native-image or end-to-end performance measurements.
For a focused HUD regression, [the exact-time panning HUD fixture](frayxel-hud.md#objective-fixture) supplements the general `hud` scene with real alpha, thin antialiased dark/color strokes and separately scored displaced HUD and moving world regions. The same fixture can compare different actual color-frame generators, with a matching no-HUD control and identical GPU phase inputs.

For fixed and moving interaction prompts, appearance/disappearance, and independent world motion, run the exact-time event fixture and its companion scoring tool. Use the same source for every actual generator; no game-specific mask is supplied to the generator.

```powershell
& $py -B tools/fg_quality_hud_events.py create --out tmp/fg-quality/prompt-sdr --layout RGBA8
& $py -B tools/fg_quality_hud_events.py create --out tmp/fg-quality/prompt-pq --layout RGB10A2
# Actual model outputs have the same packed phase/manifest contract as above.
& $fixture tmp/fg-quality/prompt-pq/frames.raw tmp/fg-quality/prompt-pq-output 1024 512 RGB10A2 3 fx0 $runtime $vfg
& $py -B tools/fg_quality_hud_events.py score --source tmp/fg-quality/prompt-pq --case tmp/fg-quality/prompt-pq-output --factor 3
& $py -B tests/test_fg_quality_hud_prompts.py
```

A discrete-menu companion, `tools/fg_quality_hud_state.py`, creates exact 1024×512 RGBA8 samples with a dark or light menu selection transition, continuously fading glyphs, and a genuinely moving object on a flat background. Capture the whole source in the same real GPU producer; the scorer reports actual held-out image error plus the error relative to each real endpoint and the phase-nearest complete menu state. Selection-event timing between two observed real endpoints is unknowable from the pair alone, so the separate endpoint-state metric complements, rather than replaces, the held-out reference error.

```powershell
& $py -B tools/fg_quality_hud_state.py create --out tmp/fg-quality/menu-dark --scene flat-state-dark
& $fixture tmp/fg-quality/menu-dark/frames.raw tmp/fg-quality/menu-dark-output 1024 512 RGBA8 2 fx0 $runtime $vfg
& $py -B tools/fg_quality_hud_state.py score --source tmp/fg-quality/menu-dark --case tmp/fg-quality/menu-dark-output --factor 2
& $py -B tests/test_fg_quality_hud_state.py
```

The game-prompt companion `tools/fg_quality_hud_native.py` accepts a prepared contiguous, uniformly sampled native RGB10A2/PQ source in a project `tmp/` directory. It expects `frames.raw`, `timestamps.csv` (`index,qpc`), and `source.json` with `width`, `height`, `num_frames`, `layout: "pq"`, `converted_sha256` and one actual reference prompt ROI `[x,y,width,height]` per source frame (additional annotation fields are permitted). Annotate the true frames, not either generator's output. If a stable screen-fixed ink mask can be independently confirmed from the entire reference interval, optionally supply Boolean `ink-mask.npy` of the common ROI dimensions and `ink_sha256` in `source.json`; otherwise use the moving per-frame ROI. The source must retain physical clock/sample provenance separately. Use `--source <reference> --case <actual-model-output> --factor N`; it validates source hashes, expected complete phase coverage, permitted timing variation and the ROI/mask geometry, then writes `native-prompt-score.json` and a compact review crop. Its metrics include normalized code-domain true ink/ROI MAE, surrounding halo, moving-background MAE, false neutral-white pixels and their excess intensity. The event and native prompt metrics supplement, rather than replace, the pooled quality standard. They do not classify arbitrary game UI or convert synthetic samples into native truth. Detailed [real Stray comparison](frayxel-hud.md#baked-game-hud-pair-level-correction-and-results).

## Capturing and preparing real native references

### Reproduce the protected native capture and decode

Use the registered [native capture runner](../tools/game-test/README.md#原生补帧画质参考帧fg-quality). From an existing verified game profile, PowerShell 7 on the D-drive project:

```powershell
$task = (New-Item -ItemType Directory -Path tmp/fg-quality-native-run-01).FullName
$env:TEMP = $env:TMP = $env:TMPDIR = $task
$py = (Resolve-Path .local/game-compare-venv/Scripts/python.exe).Path
./tools/game-test/build-native-frame-sequence.ps1
$reader = Join-Path $task 'read-vfg-etl.exe'
./tools/game-test/build-filtered-reader.ps1 -OutputPath $reader
# $refs/$pad are the locally verified Stray slot-2 references and controller.
$native = @{
  Game='stray'; Scene='inside-wall-slot-2'; ReferenceDirectory=$refs
  ControllerPath=$pad; InputMode='controller'; LaunchArgument=@('-novsync')
  NativeCaptureEncoding='pq'; CaptureSeconds=125; OutputRoot=(Join-Path $task 'runs')
}
./tools/game-test/run-steam-game.ps1 @native -Preflight
./tools/game-test/run-steam-game.ps1 @native
# Set $run to this run's exact RUN_DIRECTORY=, after verified exit/restoration.
& $py -I -B tools/game-test/decode-native-quality.py --capture-receipt "$run/vfg-capture-receipt.json" --reader $reader --out "$task/decoded"
& $py -B tools/fg_quality_prepare.py --capture-receipt "$run/fast-native.json" --decoded "$task/decoded" --scene real-fast --encoding pq --out "$task/reference-fast"
```

Choose `srgb` for the actual SDR scene and `pq` for HDR; the capture runner does not change the game's HDR mode or Windows display setting. It temporarily stages native-only Nexus settings **inside** the normal protected configuration backup/restoration, including disabling the monitor, uses the current installed candidate and verifies the actual loaded module. Disable game-native frame generation and any third-party interpolation before capture. The current native sampler is full-size 3840×2160 client area, up to 37 samples in each of two camera-motion bursts, bounded by the actual desktop size, clock and a 192 MiB display trace. The sampler and decoder are not dependent on privately retained historical test scripts.

The public offline decoder binds the stopped ETL and protected owner, associates the actual target HWND's native submits with physical SyncDPC, and checks successful application DXGI Present evidence and absence of extra Nexus/Intel generation markers. The existing reference prep then selects consecutive unique physical samples and scores the same actual truth. The runner's guard, staged INI and restored terminal receipts are verified before preparation. Its former privately deployed capture receipts remain supported. On the original two Stray captures the public decoder preserved **1,419/1,122** physical frame records and **3,058/2,402** DXGI events exactly; reconstructing the first 13 selected HDR and SDR native pixels through the public decoder and existing prep produced identical original normalized SHA-256 values. The new registered runner preflight and offline guarded configuration restoration were verified without modifying the player's settings or relaunching those already valid game captures.

The native source adapter uses the existing protected gameplay runner and `tools/game-test/native-frame-sequence.cpp`. It retains actual full-frame Desktop Duplication images with QPC, accumulated-frame count, adapter/monitor identity, DXGI format and Windows SDR white level. The copy list is submitted without a per-frame readback wait. Readback and writing happen after the captured interval. No audio or generated frames belong in the reference sequence. Capture settings disable Nexus NR, independent FG, Scene Feed, unified DLSS SR, VSR and the monitor. Earlier captures are checked against the original guide setting in their sealed receipts. An ETW decode must independently associate the original game's physical scan sequence. Offline preparation rejects missing, repeated or coalesced updates.

Use the protected game's native capture receipt and the corresponding verified decoded observations:

```powershell
& $py -B tools/fg_quality_prepare.py --capture-receipt $nativeReceipt --decoded $decodedDirectory --scene example --encoding pq --out tmp/fg-quality/real-example
# If only the qualifying original frames were losslessly retained:
& $py -B tools/fg_quality_prepare.py --capture-receipt $nativeReceipt --decoded $decodedDirectory --retention $retainedOriginalReceipt --scene retained-example --encoding pq --out tmp/fg-quality/retained-example
```

The inputs include the capture's original file/CSV identity and the protected-run restoration, plus matching ETW frame/feature records. By default require at least 13 and retain at most 31 frames, actual consecutive game SyncDPC scans, distinct real images, no coalescing (AccumulatedFrames=1), nearest desktop-present identity within 3.5 ms and native physical cadence within 12% of the selected 120/60 Hz nominal rate. These bounds are explicit CLI parameters; choose them for the actual monitor and test rate. The output includes both original and converted per-frame hashes, physical timestamps and the exact conversion applied. The GPU producer can use that source clock and the evaluator checks the actual held-out positions again.

Native scRGB display samples are extended linear BT.709 with code 1.0 representing 80 nits. Convert HDR to BT.2020 ST2084 PQ10, and SDR-on-HDR-desktop to relative linear using the **measured Windows SDR white level**, then sRGB RGBA8. Report clipped channels; a shared normalized source is used for both input and reference, without converting only one backend. Preserve selected original float pixels losslessly and their full original capture hash. Rebuilding the first 13 frames of both the real 4K HDR fast-motion and SDR slow-motion Stray sources from retained scRGB verified exactly the same normalized pixel hashes. Reconstructed duplicate raw was then released.

The completed [Frayxel/VFG full-grid comparison](frayxel-quality-results.md) uses both native 4K and four analytic source scenes with these same metric rules (74 actual algorithm/rate cases, 1,200 held-out comparisons total). The [separate observed nonuniform phase replay](frayxel-phase-timing.md) provides a controlled, exact-time oracle for explicit SDK methods; it intentionally does not feed an irregular real interval into the equal-phase metric contract.
## Same-content SDR / PQ control (4×)

The actual Stray HDR fast-motion and SDR slow-motion sets have different scene
motion. To isolate the **encoding** difference, use the companion
`tools/fg_quality_color_pair.py` and pass both generated sequences through the
same native GPU producer. It generates the same continuous linear BT.709
occlusion trajectory, samples exact times, and encodes either sRGB RGBA8 or
BT.2020 ST2084 RGB10A2 at a shared 203-nit maximum reference. Decode both outputs
back to relative linear BT.709, comparing against the same independent
unquantized analytic reference. Common linear PSNR/SSIM and temporal delta MAE
are unclamped; LPIPS is evaluated with one shared sRGB display mapping (values
outside its gamut clipped, counted separately in each report). Record source
quantization PSNR, shared ideal-reference hash, model inputs and output hashes.

```powershell
& $py -B tools/fg_quality_color_pair.py prepare --out tmp/fg-quality/pair-sdr --encoding srgb
& $py -B tools/fg_quality_color_pair.py prepare --out tmp/fg-quality/pair-pq --encoding pq
# Generate the actual matching 4x phase outputs with tools/test-frayxel-quality.ps1.
& $py -B tools/fg_quality_color_pair.py score --source tmp/fg-quality/pair-sdr --predictions $predictions --csv $phaseCsv --factor 4 --out tmp/fg-quality/pair-sdr-score.json
& $py -B tests/test_fg_quality_color_pair.py
```

The common-linear score uses the same complete fixed-factor contract and verifies the prepared linear oracle and exact re-encoded source bytes, even when metric-only implementation changes after input generation.

The full [paired comparison](frayxel-quality-results.md#same-content-color-encoding-control)
uses the same occlusion trajectory, 13 frames at 512×256, 4×, all three Frayxel
profiles and VFG. This control holds light intensity/gamut content constant
while varying encoding/precision and algorithm color mode. It does not test
expanded HDR highlight headroom or claim a universal HDR/SDR ranking.
