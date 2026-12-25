# Frayxel patch-matching acceleration experiment

Run `pwsh ./tools/test-frayxel-cuda-patch.ps1` with the project's existing pinned CUDA 13.2 toolchain. It builds native CUDA binaries for SM 75/86/89/120 (the exact-architecture selections also supply compatible families on supported cards) and tests one graphics adapter. The source uses CUDA WMMA and GPU events, not an emulated Tensor Core.

The test gives matrix multiplication a favorable workload: 4,096 independent groups of 16 reference patches × 16 shared candidate patches, each with 25 samples padded to 32. It compares direct FP32 accumulation of absolute differences (SAD) and squared differences (L2), and actual FP16-input/FP32-accumulating Tensor Core calculation of L2 using norms and dot products. Input data, accumulation conventions, output winners and GPU timing are recorded independently.

## RTX 5090 D result

Driver 621.47; 1,048,576 comparisons per kernel invocation; median of 15 rounds of 20 launches after warmup, rotating order:

| Method | GPU time |
| --- | ---: |
| CUDA SAD | 0.018622 ms |
| CUDA L2 | 0.018741 ms |
| Tensor Core L2 | 0.010270 ms |

Tensor Core and direct L2 selected the same winner in all 65,536 rows; maximum absolute difference in scores was 0.00000733. But L2 and SAD selected **different winners in 21,441 rows (32.72%)**.

The public Frayxel development source at [c521d94](https://github.com/shiquc/Frayxel-Frame-Generation/blob/c521d94e5938d9e748e6fac88414f76c2985f93e/frayxel/midpoint.hlsl), `patchCosts` and `pairedCoarse`, performs bidirectional luma texture sampling and absolute-difference aggregation over 9, 13, or 25 taps with subpixel sampling, motion-vector displacement penalties, and local/coarse candidate selection. Matrix-friendly L2 changes that scoring. Using a fixed shared candidate set is especially favorable to WMMA here: actual inter-frame motion search has center-specific candidates selected from previous coarse levels.

The measurement identifies a mathematical acceleration opportunity, but also establishes concrete motion-selection changes. It excludes interpolation of texture taps, pyramid generation, adaptive search, occlusions, HUD/color processing, fusion, packing and D3D12/CUDA synchronization. A CUDA rewrite needs an independent resource-sharing/submission contract for the application-owned D3D12 queue, not the existing XeSS-specific kernel module. The pinned Frayxel SDK exposes a complete batch instead of a replaceable stage interface. The different winners are not a measurement of generated-picture quality. The later [full-pipeline experiment](frayxel-cuda-full.md) uses identical real 4K game inputs and 108 withheld images across HDR/SDR and 2×/3×/6×. It isolates SAD→HLSL L2 from actual CUDA scalar and WMMA L2. Maximum absolute PSNR changes were 0.01586 dB for SAD→HLSL L2 and 0.00133 dB for HLSL L2→CUDA; all generated scalar/WMMA images were byte-identical. Neither CUDA implementation improved complete warm producer time in any of the six tested blocks, and GPU allocation increased about 428 MiB. The stock HLSL path remains the product implementation on the strength of those end-to-end cost measurements, not the primitive winner statistic.
