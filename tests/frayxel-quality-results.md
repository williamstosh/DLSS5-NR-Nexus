# Frayxel and VFG: held-out real frames, fixed 2×–6×

RTX 5090 D, driver 621.47. Actual full GPU frame-generation outputs, not the earlier central-ROI ordering probe. All 14 blocks completed: 58 real-game cases (1,072 held-out comparisons) and 16 deterministic analytic cases (128 held-out comparisons), 74 complete generation/score/reconstruction receipts. Use the [Nexus FG quality standard](fg-quality.md) to reproduce or extend the comparison.

## Sources and scope

Both inputs are true native 3840×2160 Stray gameplay with NR, independent Nexus guides/optical flow and FG disabled. The models receive identical decimated color frames; the withheld real source frame at each phase is the reference. No audio is captured. Each selected native image had a unique original and normalized pixel SHA, one-to-one native physical SyncDPC association and no accumulated-frame skip. Actual native rate was 120 Hz; maximum physical time mismatch between a nominal phase and its real held-out source across the scored gameplay cases was 0.1439 ms. Both games exited and protected originals were hash-verified on restoration.

| Scene | Exact true native frames | Captured / selected indices | Encoding |
|---|---:|---|---|
| Fast camera pan | 25 | 37 captured, 12–36 | Native scRGB-to-HDR10 PQ, 10-bit |
| Slow camera pan | 31 | 37 captured, 0–30 | Native SDR on HDR desktop, measured SDR white 202.96 nits, RGBA8 sRGB |

The unused HDR slow-motion and SDR fast-motion acquisitions had coalesced/skipped native updates. They did not enter the scores. Original qualifying scRGB frames are retained losslessly; rebuilding the shared input from them verified the same converted pixel hashes. The HDR source peak was about 366 nits for this scene, not an extreme-highlight/complete HDR appearance test. HDR conversion clipped 300 of 622,080,000 RGB channel samples; SDR conversion clipped zero of 771,379,200 channels.

Native capture/decoder receipts, physical timestamps, normalized source and per-case prediction/report SHA are in local tmp/frayxel-quality-native/sources, matrix, native-footage-retention.json and complete-quality-summary.json. Source transformation and selection are fixed independently of model outputs (tools/fg_quality_prepare.py).

## Metrics and times

The Frayxel three actual profile IDs are 0 Standard, 1 Balanced, 2 Performance at the Nexus interface; VFG is the production default Medium model 1, using the actual CIG/SDK producer and distinct output slots for its generated phases. The recorded VFG generator initializes Mode=1, source dimensions and its existing SDK settings; it does not override a separate shot-change mode. All matched actual gameplay windows use continuous original frames, not manually synthesized cuts. The source HDR transfer and output format are identical across each comparison.

- Higher PSNR/SSIM is better; lower LPIPS and temporal difference error is better. PSNR uses pooled RGB code-value MSE and SSIM full-frame 11×11 Gaussian valid windows. LPIPS uses genuine AlexNet v0.1 pretrained weights, fixed 512 longest-side display-referred processing. HDR uses the same fixed PQ-to-display transform for both models, not a photometric HDR perceptual calibration. Temporal error is mean absolute difference between candidate and real temporal RGB changes, including the edges to unchanged real endpoints. No SDR and HDR scores are pooled.
- Full batch time includes complete model, required input-to-producer copy, output transfer and completed GPU readback work from an already resident real frame, excluding initial texture upload, disk IO and host pixel mapping. Producer path times have different internal stage boundaries for FX and VFG. Warm distributions omit the first group (cold lazy setup; CUDA experiments omit first three slots). P95 on short samples is descriptive. Local VRAM is process-local peak including the same replay fixture, not whole-board or exclusive model allocation.
- All generated rows were scored before discarding reconstructible large predictions; exact identical-output cases reuse scores only with equal source, target indices, phases and full raw SHA, retaining independent timing CSV and model receipt. SDK success alone is not quality evidence.

### 4K HDR10, fast pan

| Factor | Model | Scored frames/groups | PSNR dB ↑ | SSIM ↑ | LPIPS ↓ | Temporal MAE ↓ | Warm full P50/P95 ms ↓ | Warm producer P50 ms ↓ | Peak local MiB |
|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|
| 2× | Frayxel Standard | 12/12 | 25.572 | 0.69224 | 0.27189 | 0.03606 | 1.581/3.999 | 0.908 | 425.5 |
| 2× | Frayxel Balanced | 12/12 | 25.572 | 0.69224 | 0.27189 | 0.03606 | 1.589/3.859 | 0.908 | 425.5 |
| 2× | Frayxel Performance | 12/12 | 25.447 | 0.69309 | 0.30428 | 0.03721 | 1.260/3.096 | 0.571 | 315.9 |
| 2× | NVIDIA VFG | 12/12 | 24.673 | 0.67703 | 0.22584 | 0.03833 | 3.066/3.443 | 2.259 | 2762.8 |
| 3× | Frayxel Standard | 16/8 | 24.867 | 0.67326 | 0.31217 | 0.04437 | 2.457/5.865 | 1.199 | 584.7 |
| 3× | Frayxel Balanced | 16/8 | 24.867 | 0.67326 | 0.31217 | 0.04437 | 2.491/5.526 | 1.207 | 584.8 |
| 3× | Frayxel Performance | 16/8 | 24.808 | 0.67772 | 0.32506 | 0.04450 | 2.103/4.675 | 0.815 | 475.1 |
| 3× | NVIDIA VFG | 16/8 | 23.213 | 0.61301 | 0.30161 | 0.05714 | 5.816/5.922 | 4.326 | 2889.8 |
| 4× | Frayxel Standard | 18/6 | 24.241 | 0.66149 | 0.34226 | 0.04716 | 3.293/7.036 | 1.434 | 743.9 |
| 4× | Frayxel Balanced | 18/6 | 24.241 | 0.66149 | 0.34226 | 0.04716 | 3.294/6.742 | 1.447 | 743.9 |
| 4× | Frayxel Performance | 18/6 | 24.160 | 0.66653 | 0.35250 | 0.04706 | 2.870/6.161 | 1.012 | 634.3 |
| 4× | NVIDIA VFG | 18/6 | 22.680 | 0.60010 | 0.33566 | 0.05643 | 8.559/8.968 | 6.432 | 3016.7 |
| 5× | Frayxel Standard | 16/4 | 24.061 | 0.65519 | 0.35267 | 0.04740 | 6.336/8.860 | 3.872 | 903.1 |
| 5× | Frayxel Balanced | 16/4 | 24.061 | 0.65519 | 0.35267 | 0.04740 | 6.856/8.779 | 4.288 | 903.1 |
| 5× | Frayxel Performance | 16/4 | 23.980 | 0.65852 | 0.36200 | 0.04727 | 5.505/8.066 | 3.074 | 793.5 |
| 5× | NVIDIA VFG | 16/4 | 22.723 | 0.60002 | 0.33286 | 0.05275 | 11.265/11.314 | 8.540 | 3143.6 |
| 6× | Frayxel Standard | 20/4 | 23.610 | 0.64820 | 0.36202 | 0.05077 | 8.772/10.572 | 5.462 | 1062.3 |
| 6× | Frayxel Balanced | 20/4 | 23.610 | 0.64820 | 0.36202 | 0.05077 | 6.868/10.149 | 3.857 | 1062.3 |
| 6× | Frayxel Performance | 20/4 | 23.614 | 0.65387 | 0.36647 | 0.05044 | 6.333/8.949 | 3.020 | 952.8 |
| 6× | NVIDIA VFG | 20/4 | 22.467 | 0.61528 | 0.33634 | 0.05412 | 14.074/14.075 | 10.697 | 3270.6 |

Across these five matched factors, Frayxel Standard has the better value than VFG in 5/5 PSNR, 5/5 SSIM, 0/5 LPIPS, and 5/5 temporal comparisons in this scene. These samples do not establish a universal quality ranking.

### 4K SDR, slow pan

| Factor | Model | Scored frames/groups | PSNR dB ↑ | SSIM ↑ | LPIPS ↓ | Temporal MAE ↓ | Warm full P50/P95 ms ↓ | Warm producer P50 ms ↓ | Peak local MiB |
|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|
| 2× | Frayxel Standard | 15/15 | 27.372 | 0.86161 | 0.01039 | 0.01485 | 1.379/3.669 | 0.701 | 425.5 |
| 2× | Frayxel Balanced | 15/15 | 27.371 | 0.86162 | 0.01037 | 0.01485 | 1.248/3.361 | 0.549 | 390.4 |
| 2× | Frayxel Performance | 15/15 | 27.406 | 0.86011 | 0.01178 | 0.01498 | 1.091/2.888 | 0.411 | 306.8 |
| 2× | NVIDIA VFG | 15/15 | 27.760 | 0.86354 | 0.00693 | 0.01460 | 3.162/3.441 | 2.292 | 2762.8 |
| 3× | Frayxel Standard | 20/10 | 25.155 | 0.81010 | 0.02155 | 0.02404 | 2.114/5.098 | 0.867 | 584.7 |
| 3× | Frayxel Balanced | 20/10 | 25.155 | 0.81004 | 0.02162 | 0.02405 | 1.976/4.853 | 0.719 | 549.6 |
| 3× | Frayxel Performance | 20/10 | 25.230 | 0.80880 | 0.02466 | 0.02411 | 1.755/4.037 | 0.510 | 466.0 |
| 3× | NVIDIA VFG | 20/10 | 25.419 | 0.81928 | 0.01471 | 0.02319 | 5.916/5.974 | 4.428 | 2889.8 |
| 4× | Frayxel Standard | 21/7 | 25.157 | 0.79300 | 0.03126 | 0.02659 | 2.835/6.401 | 0.991 | 743.9 |
| 4× | Frayxel Balanced | 21/7 | 25.157 | 0.79300 | 0.03122 | 0.02660 | 2.741/6.250 | 0.883 | 708.8 |
| 4× | Frayxel Performance | 21/7 | 24.611 | 0.78427 | 0.05835 | 0.02822 | 2.476/5.603 | 0.632 | 625.2 |
| 4× | NVIDIA VFG | 21/7 | 25.515 | 0.81007 | 0.01556 | 0.02521 | 8.731/9.228 | 6.630 | 3016.7 |
| 5× | Frayxel Standard | 24/6 | 22.791 | 0.70576 | 0.05081 | 0.03612 | 3.620/9.183 | 1.155 | 903.1 |
| 5× | Frayxel Balanced | 24/6 | 22.789 | 0.70584 | 0.05086 | 0.03612 | 3.444/7.137 | 0.999 | 868.0 |
| 5× | Frayxel Performance | 24/6 | 22.226 | 0.69412 | 0.10602 | 0.03840 | 3.670/6.920 | 1.139 | 784.4 |
| 5× | NVIDIA VFG | 24/6 | 23.061 | 0.72891 | 0.02898 | 0.03424 | 11.567/11.924 | 8.791 | 3143.6 |
| 6× | Frayxel Standard | 25/5 | 22.713 | 0.70014 | 0.06315 | 0.03713 | 5.370/8.941 | 2.281 | 1062.2 |
| 6× | Frayxel Balanced | 25/5 | 22.712 | 0.70020 | 0.06330 | 0.03713 | 5.106/8.762 | 2.080 | 1027.2 |
| 6× | Frayxel Performance | 25/5 | 21.659 | 0.67028 | 0.12962 | 0.04234 | 4.689/8.520 | 1.620 | 943.6 |
| 6× | NVIDIA VFG | 25/5 | 23.047 | 0.73075 | 0.03399 | 0.03457 | 14.377/14.606 | 11.008 | 3270.6 |

Across these five matched factors, Frayxel Standard has the better value than VFG in 0/5 PSNR, 0/5 SSIM, 0/5 LPIPS, and 0/5 temporal comparisons in this scene. These samples do not establish a universal quality ranking.

## Deterministic offscreen standard in actual model execution

Four exact analytic source sequences at 512×256, each 13 evenly timed analytic samples and fixed 3× (4 groups, 8 heldouts per variant). The same actual Frayxel profiles and VFG SDK ran every scene. This is a controlled benchmark for frequent regression, not additional game testing. Occlusion/reveal, translucent/static HUD and exposure-like changes have independent exact-time references, with same endpoints for each model. The HUD set uses analytic PQ container code values rather than a photometric HDR model.

| Analytic scene | Encoding | Model | Frames/groups | PSNR dB ↑ | SSIM ↑ | LPIPS ↓ | Temporal MAE ↓ |
|---|---|---|---:|---:|---:|---:|---:|
| analytic-bandlimited | SDR | Frayxel Standard | 8/4 | 34.904 | 0.99437 | 0.00491 | 0.00227 |
| analytic-bandlimited | SDR | Frayxel Balanced | 8/4 | 35.309 | 0.99482 | 0.00444 | 0.00213 |
| analytic-bandlimited | SDR | Frayxel Performance | 8/4 | 35.088 | 0.99332 | 0.00650 | 0.00482 |
| analytic-bandlimited | SDR | NVIDIA VFG | 8/4 | 57.559 | 0.99994 | 0.00002 | 0.00038 |
| analytic-occlusion | SDR | Frayxel Standard | 8/4 | 16.310 | 0.46792 | 0.40408 | 0.11060 |
| analytic-occlusion | SDR | Frayxel Balanced | 8/4 | 16.322 | 0.47111 | 0.40130 | 0.11107 |
| analytic-occlusion | SDR | Frayxel Performance | 8/4 | 16.000 | 0.42315 | 0.41929 | 0.12242 |
| analytic-occlusion | SDR | NVIDIA VFG | 8/4 | 18.088 | 0.50404 | 0.17674 | 0.08529 |
| analytic-hud | PQ10 | Frayxel Standard | 8/4 | 16.312 | 0.50075 | 0.33305 | 0.10484 |
| analytic-hud | PQ10 | Frayxel Balanced | 8/4 | 16.312 | 0.50075 | 0.33305 | 0.10484 |
| analytic-hud | PQ10 | Frayxel Performance | 8/4 | 15.898 | 0.44178 | 0.36353 | 0.11700 |
| analytic-hud | PQ10 | NVIDIA VFG | 8/4 | 16.859 | 0.39096 | 0.25261 | 0.10234 |
| analytic-illumination | SDR | Frayxel Standard | 8/4 | 16.562 | 0.36261 | 0.30933 | 0.11838 |
| analytic-illumination | SDR | Frayxel Balanced | 8/4 | 16.541 | 0.36117 | 0.30895 | 0.11862 |
| analytic-illumination | SDR | Frayxel Performance | 8/4 | 16.573 | 0.35716 | 0.31306 | 0.11971 |
| analytic-illumination | SDR | NVIDIA VFG | 8/4 | 15.185 | 0.32966 | 0.37149 | 0.12832 |

## Product decision

Frayxel and VFG remain independent options; these two different real inputs and the analytic fixtures characterize tradeoffs rather than a universal best algorithm. Standard remains the reference/default. Balanced preserves near-identical or identical results in these tests; Performance reduces motion work with scene-dependent quality tradeoffs.

The [full CUDA/Tensor Core comparison](frayxel-cuda-full.md) covers original SAD, HLSL L2, genuine CUDA scalar L2 and WMMA L2 on these actual HDR/SDR sources at 2×/3×/6×. Output quality differences are small; scalar/WMMA final output is identical. Neither CUDA path yields a useful whole-generation speed or memory improvement here. Retain production HLSL. The earlier candidate winner difference is not a quality metric.

These tests do not change the established [native game and physical Streamline validation](frayxel-gpu.md). The separate [nonuniform phase and causal forecast study](frayxel-phase-timing.md) measures actual SDK phase position under known target times; that study does not alter this equal-phase baseline. Offline quality and batch cost are independent from PCL, display rate, power, subjective ghosting/flicker and HDR appearance. RTX 20/30/40 real hardware remains untested locally. No additional production CUDA dependency or software pacing is introduced.

## Same-content color encoding control

A focused 4× follow-up isolates the effect of SDR versus PQ encoding: one
512×256 exact analytic moving/occluding scene, 13 equally timed reference
frames, 3 complete input pairs and 9 generated phases per case. The shared
unquantized linear BT.709 reference SHA-256 is
`2ec16b8d435b2908cbf4f0ace5f69012665f0709859b6dfa642c640f47a0c6f1`.
Encode the identical light into sRGB8 or BT.2020 PQ10 with the same 203-nit
reference. Source quantization PSNR alone is 55.35 dB (SDR) and 54.10 dB (PQ).
Compare both model outputs in identical **linear BT.709 / 203 nit** units and
calculate LPIPS using the same sRGB mapping. These numbers are not mixed with
the native code-space PSNR/SSIM tables above. All eight actual GPU cases
finished with all 72 held-out comparisons and hash-matched score receipts;
the same deterministic source is readily regenerated.

| Algorithm | Encoding | PSNR dB ↑ | SSIM ↑ | LPIPS ↓ | Temporal all-edge MAE ↓ |
|---|---|---:|---:|---:|---:|
| Frayxel Standard | SDR | 12.7612 | 0.22181 | 0.31946 | 0.17379 |
| Frayxel Standard | PQ | 12.7844 | 0.17003 | 0.34178 | 0.17720 |
| Frayxel Balanced | SDR | 12.7616 | 0.22249 | 0.31855 | 0.17374 |
| Frayxel Balanced | PQ | 12.7844 | 0.17003 | 0.34178 | 0.17720 |
| Frayxel Performance | SDR | 12.8422 | 0.21577 | 0.32279 | 0.17330 |
| Frayxel Performance | PQ | 12.8864 | 0.17085 | 0.34473 | 0.17500 |
| NVIDIA VFG | SDR | 16.6483 | 0.35438 | 0.30866 | 0.12997 |
| NVIDIA VFG | PQ | 18.6936 | 0.56043 | 0.21633 | 0.10255 |

Within this controlled scene Frayxel's PSNR changes little; the PQ mode has
lower SSIM and slightly higher perceptual/temporal errors. VFG improves on all
four common-space scores in PQ and is ahead in both encodings. This demonstrates
that encoding/mode does affect the generated image, not merely the score's
numeric scale. The small source quantization error cannot explain the large
output errors. Different matching, pre/post processing and color handling may
contribute; the test does not identify a single internal cause. The source
stays within common SDR luminance/gamut so this is **not** a test of HDR-only
highlights or visual HDR appearance. In the two real Stray captures,
motion/scene and encoding vary together; their different algorithm ranking
cannot be attributed to HDR versus SDR alone. No production change follows from
this single controlled condition.
