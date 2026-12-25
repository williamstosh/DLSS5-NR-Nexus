# Frayxel full-pipeline score and CUDA experiment

This is an offline experiment, not a shipped backend. It retains the audited Frayxel 0.8.1 source build and its actual shader graph, resource formats, phase scheduling, HDR conversion, cut detection, and history. The main product, configuration, runtime and Streamline interfaces are unchanged.

## Controls

| Variant | Actual executed operations |
|---|---|
| Stock | Pinned source-compatible SDK, SAD patch score |
| HLSL L2 | Same SDK except patch score is N × RMS (same units as the original N × mean absolute difference); all HLSL passes |
| CUDA scalar | HLSL L2 SDK; coarsest ordinary paired flow replaced by CUDA scalar L2 on rounded FP16 samples, with the actual generated grid consumed by all subsequent SDK HLSL passes |
| CUDA WMMA | Same as CUDA scalar; initial integer candidate scoring uses 16×16×16 FP16 inputs and FP32 dot accumulators on Tensor Cores, with norms and selected half-pixel refinement calculated outside the matrix multiply |

The actual CUDA kernel intentionally treats each cell's candidate set separately, not the shared synthetic patches assumed by the earlier primitive test. Unused matrix cross-products are included in the measured cost. The special **wide** pass (including pan support) is not replaced; a run only counts as CUDA evidence when the log contains one real coarse dispatch per accepted input pair. The Performance profile uses the ordinary coarsest pass in the tested resolutions.

## Resource and timing boundary

The standalone test uses the physical D3D12 adapter LUID to select the same CUDA device. The original luma and scene-cut flag are copied to a D3D12 shared buffer, imported via `cudaImportExternalMemory`; the generated half-float vector grid is returned through another shared buffer. The real queue signals a shared D3D12 fence, CUDA waits and signals using `cudaWaitExternalSemaphoresAsync`/`cudaSignalExternalSemaphoresAsync`, and the D3D12 queue waits before executing the SDK suffix. This retains GPU residency and avoids CPU upload/download of intermediate grids. CUDA events measure only actual kernel work; the harness's independent wall-clock producer and full-path times include the copy operations, synchronization, and SDK composition. The full path also includes output readback.

The source-compatible SDK's stock public record interface accepts a borrowed command list that may already contain unsubmitted writes to the base frame. Executing a separate prefix on the queue can bypass those writes. The experiment is only valid when the offline fixture has already submitted and completed its inputs, and never installs this variant in games. An in-game asynchronous CUDA producer would have to explicitly own and order the producer submissions; no undocumented cubin dispatch is used.

## Reproduction

Build the audited historical 0.8.1 source snapshot explicitly, then use its manifest. The default source build now targets the current product SDK 0.8.3; the experiment uses the separate 0.8.1 lock:

```powershell
pwsh ./tools/build-frayxel-source.ps1 -Historical081 -OutputDirectory tmp/frayxel-source-081-repro
pwsh ./tools/build-frayxel-score-experiment.ps1 -SourceManifest tmp/frayxel-source-081-repro/manifest.json
```

The script writes separate L2 and CUDA DLLs into project `tmp/`, validates upstream source against the pinned lock and compatibility receipt, and retains the exact source/compiler/binary hashes. The CUDA fixture currently compiles **sm_120**, the local RTX 5090 D target. No RTX20/30/40 measurements are inferred; the kernel math uses FP16 WMMA available on those architectures but they require independent compiled/tested targets.

Use the actual `tests/frayxel_quality_gpu.cpp` harness and pass the experimental DLL instead of the stock DLL. For CUDA scalar, set process-only `FX_LAB_SCALAR=1`; otherwise the experimental DLL uses WMMA. Use identical real frames, native timestamps, multiplier, format, and `fx2` profile. Record log hits, every generated phase, exact DLL hashes, full and producer times, and the reported adapter memory. Evaluate held-out ground truth with `tools/fg_quality.py` as described in [the metric fixture](fg-quality.md).

Upstream's separate [v0.5 dev37](https://github.com/shiquc/Frayxel-Frame-Generation/blob/c521d94e5938d9e748e6fac88414f76c2985f93e/docs/benchmarks/v0.5/BENCHMARK-v0.5-dev37.md) CUDA prototype uses D3D11 mapped RGBA8 textures, one midpoint and no Tensor Cores. Its T600 measurements found very similar image metrics but slower total execution including interop. It is valuable prior evidence; it neither covers the V2 multi-phase HDR contract nor measures the present queue and GPU.

## Actual held-out game-frame results

RTX 5090 D, Stray, 3840×2160, 120Hz originals; 25 HDR fast-pan frames (scRGB FP16 captured, converted identically to RGB10A2 PQ for both inputs and held-outs) and 31 SDR slow-pan frames (RGBA8 sRGB). Frame identity is native display capture with actual timestamps; generated frames and dropped/coalesced presentation samples are excluded. The four variants use the same original frames, Performance profile, phase indices, and encoding within each block.

Source SHA-256: HDR fast `68b286eee83e456ee268f80c01c13fd32f490809d59333c38d4ea5a1374a3b9c`; SDR slow `ba91a1ad0396fbe33b32e1510640efd3eaf19b729586a7249490cb971393e15d`. Neither input is a synthetic proxy. Quality metrics follow [the full frame evaluation fixture](fg-quality.md), with RGB code PSNR, native 11×11 SSIM, calibrated spatial LPIPS and reference temporal change error including both endpoint edges. SDR/PQ scores are not pooled.

The six blocks contain 54 real source pairs and 108 withheld, generated images per variant. Every CUDA pair and timing is accounted for. All producer / full times below are wall-clock medians **after the first three input groups** (exclude the initial cold-start/slot allocation groups); full includes output readback. First producer timing is shown separately. CUDA events measure only the actual substituted coarse dispatch, which includes its candidate scoring and local refinement. Local memory is the reported process local allocation, not attributed exclusively to the shader. No display pacing or game-load inference is drawn from the standalone timings.

| Scene / factor | Algorithm | PSNR dB | SSIM ↑ | LPIPS ↓ | Temporal MAE ↓ | First producer ms | Warm groups | Warm producer ms | Warm full ms | Warm local MiB | CUDA coverage |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| hdr-fast 2× | SAD / Stock | 25.44657 | 0.693094 | 0.304281 | 0.037207 | 7.201 | 9 | 0.5688 | 1.2491 | 315.9 | — |
| hdr-fast 2× | HLSL L2 | 25.43072 | 0.690520 | 0.307402 | 0.037315 | 7.084 | 9 | 0.5571 | 1.2179 | 315.9 | — |
| hdr-fast 2× | CUDA Scalar L2 | 25.43095 | 0.690520 | 0.307435 | 0.037315 | 79.489 | 9 | 0.8952 | 1.5587 | 744.1 | 12/12 |
| hdr-fast 2× | WMMA L2 | 25.43095 | 0.690520 | 0.307435 | 0.037315 | 85.771 | 9 | 0.8907 | 1.5671 | 744.1 | 12/12 |
| hdr-fast 3× | SAD / Stock | 24.80795 | 0.677725 | 0.325061 | 0.044501 | 8.257 | 5 | 0.8056 | 2.0763 | 475.1 | — |
| hdr-fast 3× | HLSL L2 | 24.80716 | 0.676021 | 0.325544 | 0.044513 | 7.745 | 5 | 0.7892 | 2.0338 | 475.1 | — |
| hdr-fast 3× | CUDA Scalar L2 | 24.80583 | 0.675983 | 0.325747 | 0.044514 | 83.390 | 5 | 1.1286 | 2.3879 | 903.3 | 8/8 |
| hdr-fast 3× | WMMA L2 | 24.80583 | 0.675983 | 0.325747 | 0.044514 | 80.886 | 5 | 1.1429 | 2.3936 | 903.3 | 8/8 |
| hdr-fast 6× | SAD / Stock | 23.61435 | 0.653872 | 0.366473 | 0.050438 | 115.562 | 1 | 1.4589 | 4.4705 | 952.8 | — |
| hdr-fast 6× | HLSL L2 | 23.59943 | 0.652078 | 0.367570 | 0.050497 | 11.432 | 1 | 1.4617 | 4.4722 | 952.7 | — |
| hdr-fast 6× | CUDA Scalar L2 | 23.59892 | 0.652124 | 0.367816 | 0.050504 | 591.556 | 1 | 1.7611 | 4.9496 | 1380.9 | 4/4 |
| hdr-fast 6× | WMMA L2 | 23.59892 | 0.652124 | 0.367816 | 0.050504 | 84.397 | 1 | 1.8171 | 4.8268 | 1380.9 | 4/4 |
| sdr-slow 2× | SAD / Stock | 27.40600 | 0.860106 | 0.011781 | 0.014977 | 6.273 | 12 | 0.4037 | 1.0879 | 306.8 | — |
| sdr-slow 2× | HLSL L2 | 27.39555 | 0.862552 | 0.010947 | 0.014849 | 6.641 | 12 | 0.4178 | 1.1003 | 306.8 | — |
| sdr-slow 2× | CUDA Scalar L2 | 27.39590 | 0.862553 | 0.010957 | 0.014849 | 84.888 | 12 | 0.7032 | 1.3659 | 735.0 | 15/15 |
| sdr-slow 2× | WMMA L2 | 27.39590 | 0.862553 | 0.010957 | 0.014849 | 83.064 | 12 | 0.7275 | 1.3977 | 735.0 | 15/15 |
| sdr-slow 3× | SAD / Stock | 25.22964 | 0.808799 | 0.024658 | 0.024108 | 6.916 | 7 | 0.5081 | 1.7538 | 466.0 | — |
| sdr-slow 3× | HLSL L2 | 25.23990 | 0.811110 | 0.023063 | 0.023956 | 7.465 | 7 | 0.5021 | 1.7606 | 466.0 | — |
| sdr-slow 3× | CUDA Scalar L2 | 25.24073 | 0.811090 | 0.023070 | 0.023956 | 80.974 | 7 | 0.8375 | 2.0874 | 894.2 | 10/10 |
| sdr-slow 3× | WMMA L2 | 25.24073 | 0.811090 | 0.023070 | 0.023956 | 79.408 | 7 | 0.8402 | 2.0983 | 894.2 | 10/10 |
| sdr-slow 6× | SAD / Stock | 21.65855 | 0.670276 | 0.129618 | 0.042343 | 9.995 | 2 | 0.8866 | 3.9254 | 943.6 | — |
| sdr-slow 6× | HLSL L2 | 21.67142 | 0.670668 | 0.129863 | 0.042283 | 125.296 | 2 | 0.8651 | 3.8707 | 943.5 | — |
| sdr-slow 6× | CUDA Scalar L2 | 21.67111 | 0.670664 | 0.129762 | 0.042284 | 81.066 | 2 | 1.1905 | 4.3861 | 1371.7 | 5/5 |
| sdr-slow 6× | WMMA L2 | 21.67111 | 0.670664 | 0.129762 | 0.042284 | 87.225 | 2 | 1.4281 | 4.4523 | 1371.7 | 5/5 |

### Scoring change versus actual CUDA execution

The four-value deltas below are ΔPSNR dB / ΔSSIM / ΔLPIPS / Δwhole-edge temporal MAE (target minus source variant). Changing SAD to L2 is distinct from changing the implementation of L2. CUDA scalar and WMMA use the same sampled FP16 inputs and candidate ordering; exact output hashes verify whether this introduced any difference.

| Scene / factor | Stock → HLSL L2 | HLSL L2 → scalar CUDA | Scalar → WMMA | Scalar/WMMA exact output | CUDA kernel median ms (scalar / WMMA) |
|---|---|---|---|---|---:|
| hdr-fast 2× | -0.0159 / -0.002574 / +0.003120 / +0.000108 | +0.0002 / -0.000000 / +0.000034 / -0.000001 | +0.0000 / +0.000000 / +0.000000 / +0.000000 | all generated bytes identical | 0.07283 / 0.09270 |
| hdr-fast 3× | -0.0008 / -0.001704 / +0.000483 / +0.000012 | -0.0013 / -0.000038 / +0.000204 / +0.000000 | +0.0000 / +0.000000 / +0.000000 / +0.000000 | all generated bytes identical | 0.07291 / 0.09270 |
| hdr-fast 6× | -0.0149 / -0.001794 / +0.001097 / +0.000058 | -0.0005 / +0.000046 / +0.000246 / +0.000007 | +0.0000 / +0.000000 / +0.000000 / +0.000000 | all generated bytes identical | 0.07440 / 0.09288 |
| sdr-slow 2× | -0.0104 / +0.002446 / -0.000833 / -0.000128 | +0.0003 / +0.000001 / +0.000010 / -0.000000 | +0.0000 / +0.000000 / +0.000000 / +0.000000 | all generated bytes identical | 0.06240 / 0.08118 |
| sdr-slow 3× | +0.0103 / +0.002311 / -0.001596 / -0.000151 | +0.0008 / -0.000020 / +0.000008 / -0.000000 | +0.0000 / +0.000000 / +0.000000 / +0.000000 | all generated bytes identical | 0.07282 / 0.09274 |
| sdr-slow 6× | +0.0129 / +0.000392 / +0.000245 / -0.000059 | -0.0003 / -0.000005 / -0.000101 / +0.000001 | +0.0000 / +0.000000 / +0.000000 / +0.000000 | all generated bytes identical | 0.07402 / 0.09293 |

### Decision

- Maximum absolute PSNR changes across these held-outs: stock→HLSL L2 0.01586 dB; HLSL L2→scalar 0.00133 dB. Scalar/WMMA full generated byte parity holds in 6/6 blocks. The earlier 32.72% different winners refers only to a synthetic patch matching decision, not a demonstrated loss of interpolated picture quality.
- Neither implementation improved warm producer time in any of the six blocks. Relative to stock, scalar increased warm producer time by 20.71%–74.18% and full time by 10.72%–25.54%; WMMA increased them by 24.55%–80.19% and 7.97%–28.47%, respectively. Each increased reported process-local GPU allocation by approximately 428.2 MiB. The actual WMMA coarse kernel median was slower than scalar in each block. Keep the stock HLSL implementation: the measured resource and latency costs, rather than picture-quality loss, rule out a product benefit for this experiment. This conclusion covers the tested coarsest-pass replacement, not every possible future CUDA algorithm.
- Rebuilt both isolated variants through the reproducibility script; normalized source identical and the actual DXIL bundle hash identical in both builds. The PE hash can differ from the original test binary due to build path/time; the matrix used the actual frozen input DLLs throughout.
