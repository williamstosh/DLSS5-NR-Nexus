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

Build an audited original source snapshot via `tools/build-frayxel-source.ps1`, then use its manifest:

```powershell
pwsh ./tools/build-frayxel-score-experiment.ps1 -SourceManifest tmp/<audited-build>/manifest.json
```

The script writes separate L2 and CUDA DLLs into project `tmp/`, validates upstream source against the pinned lock and compatibility receipt, and retains the exact source/compiler/binary hashes. The CUDA fixture currently compiles **sm_120**, the local RTX 5090 D target. No RTX20/30/40 measurements are inferred; the kernel math uses FP16 WMMA available on those architectures but they require independent compiled/tested targets.

Use the actual `tests/frayxel_quality_gpu.cpp` harness and pass the experimental DLL instead of the stock DLL. For CUDA scalar, set process-only `FX_LAB_SCALAR=1`; otherwise the experimental DLL uses WMMA. Use identical real frames, native timestamps, multiplier, format, and `fx2` profile. Record log hits, every generated phase, exact DLL hashes, full and producer times, and the reported adapter memory. Evaluate held-out ground truth with `tools/frayxel-quality.py` as described in [the metric fixture](frayxel-quality-metrics.md).

Upstream's separate [v0.5 dev37](https://github.com/shiquc/Frayxel-Frame-Generation/blob/c521d94e5938d9e748e6fac88414f76c2985f93e/docs/benchmarks/v0.5/BENCHMARK-v0.5-dev37.md) CUDA prototype uses D3D11 mapped RGBA8 textures, one midpoint and no Tensor Cores. Its T600 measurements found very similar image metrics but slower total execution including interop. It is valuable prior evidence; it neither covers the V2 multi-phase HDR contract nor measures the present queue and GPU.
