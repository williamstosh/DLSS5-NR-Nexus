# Frayxel 0.8.3 — version update and same-input comparison

This is an unreleased Nexus development update. It adopts the official [Frayxel 0.8.3 source revision](https://github.com/shiquc/Frayxel-Frame-Generation/commit/c521d94e5938d9e748e6fac88414f76c2985f93e) in place of the initial 0.8.1 integration. See the [general quality standard](fg-quality.md) and [earlier full backend/CUDA study](frayxel-quality-results.md). The upgrade has been implemented irrespective of a universal performance improvement; the results describe actual changes and player tradeoffs.

## What changed

| Area | 0.8.3 integration |
| --- | --- |
| Source / distribution | The pinned MIT source is built with a static CRT, current version metadata and the existing device-identity compatibility patch. The compiled shader bundle is byte-identical to 0.8.1. |
| D3D12 input compatibility | The new typed-view export lets Nexus process compatible RGBA8, BGRA8, HDR10 and scRGB typeless resources without turning them into an intermediate typed copy. Actual sRGB conversions and cross-queue ownership handoffs retain their necessary copies. |
| Profiles and output | Standard, Balanced and Performance remain available. The same Streamline sessions, fixed multipliers, Native Dynamic MFG, Reflex and existing inputs are used. No new toggle is needed for typed views. |
| Upstream D3D11 changes | These apply to the upstream native backend; Nexus DX11 and Vulkan already bridge its color input into the existing D3D12 compute/Streamline flow. No parallel D3D11 runtime or second display path is introduced. |

## How to read the results

RTX 5090 D; same GPU/driver, one source-bound D3D12 test executable and independently verified SDK 0.8.1 / 0.8.3 / VFG inputs. Both native source sequences are reused from the original protected 4K 120 Hz Stray capture: HDR fast movement (25 consecutive real images) and SDR slower movement (31). NR, extra Nexus guides/optical flow and native frame generation were off at capture; the model's own motion estimation remains on. For each factor N, use identical original endpoints spaced N native frames apart and compare generated j/N phases to the actual intervening frame. Both source encodings, timestamps and exact predicted sequence hashes are checked before metrics. All 70 native cases actually ran on the GPU; the 1,309 held-out images were produced again. Where output matched the complete previous prediction byte-for-byte, the corresponding previously verified four image scores were reused exactly. Current timing and memory were independently measured for every case.

The two real sequences differ in content as well as encoding. In the HDR fast-motion scene all 15 current Frayxel quality/rate combinations had higher PSNR and SSIM and lower temporal-difference error than VFG, while VFG had lower LPIPS in all 15. In the SDR slow-motion scene VFG had better results in all four metrics for all 15 matched combinations. Frayxel had lower complete synchronized production/readback P50 and lower additional process-local VRAM than matched VFG in all 30 comparisons. This is not an HDR-versus-SDR causal comparison; the separate same-linear-motion paired test provides that control. The two SDK versions produced exactly the same images in all 30 ordinary typed Frayxel comparisons. There is no consistent global typed-input performance improvement in this measurement; the new typeless-view transport has its own paired test.

Each native table row is one short sequence/cohort, not repeated full game FPS sampling. `First ms` includes the first generated group and may include cold setup or runtime scheduling. The subsequent P50/P95 are measured after that group; sample count depends on original sequence length and factor. Source upload is excluded; complete timing includes production, destination copy/readback and completion wait. Additional VRAM is the process-local GPU budget increment above its initialized baseline, not model-only allocation. No artificial stabilization or discarded timing outliers are used. Missing hardware remains distinct from the physical RTX 5090 D results, and subjective ghosting, shimmer, lighting changes and HDR appearance still await human evaluation.

## Native 4K scene comparison

### hdr-fast

| Factor | Profile | Holdouts | PSNR dB | SSIM | LPIPS | Temporal error | First ms | Post-first P50 / P95 ms | Peak additional MiB |
|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|
| 2 | 0.8.1 Standard | 12 | 25.572 | 0.69224 | 0.27189 | 0.03606 | 643.526 | 1.601 / 4.732 | 404.7 |
| 2 | 0.8.1 Balanced | 12 | 25.572 | 0.69224 | 0.27189 | 0.03606 | 9.936 | 1.649 / 4.276 | 404.7 |
| 2 | 0.8.1 Performance | 12 | 25.447 | 0.69309 | 0.30428 | 0.03721 | 243.623 | 1.250 / 3.017 | 295.1 |
| 2 | 0.8.3 Standard | 12 | 25.572 | 0.69224 | 0.27189 | 0.03606 | 9.789 | 1.693 / 3.983 | 404.7 |
| 2 | 0.8.3 Balanced | 12 | 25.572 | 0.69224 | 0.27189 | 0.03606 | 9.474 | 1.614 / 4.009 | 404.7 |
| 2 | 0.8.3 Performance | 12 | 25.447 | 0.69309 | 0.30428 | 0.03721 | 7.413 | 1.261 / 3.258 | 295.2 |
| 2 | VFG | 12 | 24.673 | 0.67703 | 0.22584 | 0.03833 | 7.957 | 3.087 / 3.439 | 2742.1 |
| 3 | 0.8.1 Standard | 16 | 24.867 | 0.67326 | 0.31217 | 0.04437 | 11.143 | 2.490 / 5.361 | 563.9 |
| 3 | 0.8.1 Balanced | 16 | 24.867 | 0.67326 | 0.31217 | 0.04437 | 10.671 | 2.445 / 5.672 | 564.0 |
| 3 | 0.8.1 Performance | 16 | 24.808 | 0.67772 | 0.32506 | 0.04450 | 9.881 | 2.043 / 4.753 | 454.4 |
| 3 | 0.8.3 Standard | 16 | 24.867 | 0.67326 | 0.31217 | 0.04437 | 11.437 | 2.472 / 5.202 | 563.9 |
| 3 | 0.8.3 Balanced | 16 | 24.867 | 0.67326 | 0.31217 | 0.04437 | 10.518 | 2.443 / 5.498 | 564.0 |
| 3 | 0.8.3 Performance | 16 | 24.808 | 0.67772 | 0.32506 | 0.04450 | 8.865 | 2.111 / 4.555 | 454.4 |
| 3 | VFG | 16 | 23.213 | 0.61301 | 0.30161 | 0.05714 | 11.751 | 6.098 / 6.246 | 2869.0 |
| 4 | 0.8.1 Standard | 18 | 24.241 | 0.66149 | 0.34226 | 0.04716 | 12.053 | 3.331 / 7.004 | 723.2 |
| 4 | 0.8.1 Balanced | 18 | 24.241 | 0.66149 | 0.34226 | 0.04716 | 12.317 | 3.732 / 6.829 | 723.1 |
| 4 | 0.8.1 Performance | 18 | 24.160 | 0.66653 | 0.35250 | 0.04706 | 10.983 | 2.905 / 6.344 | 613.6 |
| 4 | 0.8.3 Standard | 18 | 24.241 | 0.66149 | 0.34226 | 0.04716 | 12.456 | 3.318 / 7.062 | 723.2 |
| 4 | 0.8.3 Balanced | 18 | 24.241 | 0.66149 | 0.34226 | 0.04716 | 11.841 | 3.356 / 7.144 | 723.2 |
| 4 | 0.8.3 Performance | 18 | 24.160 | 0.66653 | 0.35250 | 0.04706 | 10.742 | 2.918 / 6.087 | 613.6 |
| 4 | VFG | 18 | 22.680 | 0.60010 | 0.33566 | 0.05643 | 15.695 | 8.521 / 8.958 | 2996.0 |
| 5 | 0.8.1 Standard | 16 | 24.061 | 0.65519 | 0.35267 | 0.04740 | 14.108 | 6.183 / 8.570 | 882.4 |
| 5 | 0.8.1 Balanced | 16 | 24.061 | 0.65519 | 0.35267 | 0.04740 | 13.635 | 6.143 / 8.518 | 882.3 |
| 5 | 0.8.1 Performance | 16 | 23.980 | 0.65852 | 0.36200 | 0.04727 | 11.816 | 5.191 / 7.888 | 772.8 |
| 5 | 0.8.3 Standard | 16 | 24.061 | 0.65519 | 0.35267 | 0.04740 | 13.414 | 6.599 / 8.781 | 882.4 |
| 5 | 0.8.3 Balanced | 16 | 24.061 | 0.65519 | 0.35267 | 0.04740 | 14.143 | 6.113 / 8.511 | 882.4 |
| 5 | 0.8.3 Performance | 16 | 23.980 | 0.65852 | 0.36200 | 0.04727 | 12.755 | 5.417 / 8.090 | 772.8 |
| 5 | VFG | 16 | 22.723 | 0.60002 | 0.33286 | 0.05275 | 19.512 | 11.514 / 11.823 | 3122.9 |
| 6 | 0.8.1 Standard | 20 | 23.610 | 0.64820 | 0.36202 | 0.05077 | 16.715 | 7.248 / 10.343 | 1041.6 |
| 6 | 0.8.1 Balanced | 20 | 23.610 | 0.64820 | 0.36202 | 0.05077 | 15.671 | 7.221 / 10.206 | 1041.6 |
| 6 | 0.8.1 Performance | 20 | 23.614 | 0.65387 | 0.36647 | 0.05044 | 14.906 | 5.917 / 8.732 | 931.9 |
| 6 | 0.8.3 Standard | 20 | 23.610 | 0.64820 | 0.36202 | 0.05077 | 15.730 | 7.148 / 9.785 | 1041.6 |
| 6 | 0.8.3 Balanced | 20 | 23.610 | 0.64820 | 0.36202 | 0.05077 | 15.046 | 6.886 / 9.972 | 1041.5 |
| 6 | 0.8.3 Performance | 20 | 23.614 | 0.65387 | 0.36647 | 0.05044 | 13.902 | 6.000 / 8.856 | 931.9 |
| 6 | VFG | 20 | 22.467 | 0.61528 | 0.33634 | 0.05412 | 23.892 | 14.388 / 14.673 | 3249.8 |

### sdr-slow

| Factor | Profile | Holdouts | PSNR dB | SSIM | LPIPS | Temporal error | First ms | Post-first P50 / P95 ms | Peak additional MiB |
|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|
| 2 | 0.8.1 Standard | 15 | 27.372 | 0.86161 | 0.01039 | 0.01485 | 9.300 | 1.385 / 3.687 | 404.7 |
| 2 | 0.8.1 Balanced | 15 | 27.371 | 0.86162 | 0.01037 | 0.01485 | 159.866 | 1.222 / 3.207 | 369.6 |
| 2 | 0.8.1 Performance | 15 | 27.406 | 0.86011 | 0.01178 | 0.01498 | 115.771 | 1.094 / 2.685 | 286.0 |
| 2 | 0.8.3 Standard | 15 | 27.372 | 0.86161 | 0.01039 | 0.01485 | 26.074 | 1.408 / 3.826 | 404.7 |
| 2 | 0.8.3 Balanced | 15 | 27.371 | 0.86162 | 0.01037 | 0.01485 | 8.994 | 1.232 / 3.382 | 369.6 |
| 2 | 0.8.3 Performance | 15 | 27.406 | 0.86011 | 0.01178 | 0.01498 | 7.618 | 1.101 / 2.988 | 286.0 |
| 2 | VFG | 15 | 27.760 | 0.86354 | 0.00693 | 0.01460 | 7.833 | 3.122 / 3.388 | 2742.1 |
| 3 | 0.8.1 Standard | 20 | 25.155 | 0.81010 | 0.02155 | 0.02404 | 10.579 | 2.176 / 5.116 | 563.9 |
| 3 | 0.8.1 Balanced | 20 | 25.155 | 0.81004 | 0.02162 | 0.02405 | 9.383 | 2.096 / 4.941 | 528.9 |
| 3 | 0.8.1 Performance | 20 | 25.230 | 0.80880 | 0.02466 | 0.02411 | 8.272 | 1.755 / 4.326 | 445.2 |
| 3 | 0.8.3 Standard | 20 | 25.155 | 0.81010 | 0.02155 | 0.02404 | 10.695 | 2.137 / 4.732 | 563.9 |
| 3 | 0.8.3 Balanced | 20 | 25.155 | 0.81004 | 0.02162 | 0.02405 | 9.294 | 1.978 / 4.625 | 528.9 |
| 3 | 0.8.3 Performance | 20 | 25.230 | 0.80880 | 0.02466 | 0.02411 | 8.693 | 1.817 / 4.178 | 445.2 |
| 3 | VFG | 20 | 25.419 | 0.81928 | 0.01471 | 0.02319 | 11.776 | 6.000 / 6.382 | 2869.0 |
| 4 | 0.8.1 Standard | 21 | 25.157 | 0.79300 | 0.03126 | 0.02659 | 11.192 | 2.823 / 6.326 | 723.1 |
| 4 | 0.8.1 Balanced | 21 | 25.157 | 0.79300 | 0.03122 | 0.02660 | 11.596 | 2.703 / 6.009 | 688.1 |
| 4 | 0.8.1 Performance | 21 | 24.611 | 0.78427 | 0.05835 | 0.02822 | 10.120 | 2.481 / 5.355 | 604.4 |
| 4 | 0.8.3 Standard | 21 | 25.157 | 0.79300 | 0.03126 | 0.02659 | 11.641 | 2.872 / 6.650 | 723.1 |
| 4 | 0.8.3 Balanced | 21 | 25.157 | 0.79300 | 0.03122 | 0.02660 | 11.502 | 2.759 / 6.422 | 688.1 |
| 4 | 0.8.3 Performance | 21 | 24.611 | 0.78427 | 0.05835 | 0.02822 | 11.002 | 2.551 / 5.658 | 604.4 |
| 4 | VFG | 21 | 25.515 | 0.81007 | 0.01556 | 0.02521 | 15.620 | 8.804 / 9.548 | 2996.0 |
| 5 | 0.8.1 Standard | 24 | 22.791 | 0.70576 | 0.05081 | 0.03612 | 13.308 | 3.603 / 7.886 | 882.3 |
| 5 | 0.8.1 Balanced | 24 | 22.789 | 0.70584 | 0.05086 | 0.03612 | 13.269 | 3.483 / 7.557 | 847.2 |
| 5 | 0.8.1 Performance | 24 | 22.226 | 0.69412 | 0.10602 | 0.03840 | 11.544 | 3.209 / 6.820 | 763.6 |
| 5 | 0.8.3 Standard | 24 | 22.791 | 0.70576 | 0.05081 | 0.03612 | 12.872 | 4.020 / 8.230 | 882.2 |
| 5 | 0.8.3 Balanced | 24 | 22.789 | 0.70584 | 0.05086 | 0.03612 | 12.488 | 3.481 / 7.577 | 847.2 |
| 5 | 0.8.3 Performance | 24 | 22.226 | 0.69412 | 0.10602 | 0.03840 | 10.971 | 3.615 / 7.592 | 763.6 |
| 5 | VFG | 24 | 23.061 | 0.72891 | 0.02898 | 0.03424 | 19.673 | 11.618 / 11.885 | 3122.9 |
| 6 | 0.8.1 Standard | 25 | 22.713 | 0.70014 | 0.06315 | 0.03713 | 14.686 | 5.240 / 8.729 | 1041.5 |
| 6 | 0.8.1 Balanced | 25 | 22.712 | 0.70020 | 0.06330 | 0.03713 | 15.216 | 5.134 / 8.791 | 1006.4 |
| 6 | 0.8.1 Performance | 25 | 21.659 | 0.67028 | 0.12962 | 0.04234 | 12.133 | 4.637 / 7.902 | 922.8 |
| 6 | 0.8.3 Standard | 25 | 22.713 | 0.70014 | 0.06315 | 0.03713 | 14.230 | 5.590 / 9.165 | 1041.5 |
| 6 | 0.8.3 Balanced | 25 | 22.712 | 0.70020 | 0.06330 | 0.03713 | 14.315 | 5.228 / 8.801 | 1006.4 |
| 6 | 0.8.3 Performance | 25 | 21.659 | 0.67028 | 0.12962 | 0.04234 | 13.643 | 4.782 / 8.258 | 922.8 |
| 6 | VFG | 25 | 23.047 | 0.73075 | 0.03399 | 0.03457 | 22.983 | 14.383 / 14.753 | 3249.8 |

## Version changes on fixed native scene/factor

| Scene | Profile | Paired rates | Exact pixel matches | PSNR delta dB | SSIM delta | LPIPS delta | Temporal delta | New/old P50 ratio |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| hdr-fast | Standard | 5 | 5 | +0.00000…+0.00000 | +0.00000…+0.00000 | +0.00000…+0.00000 | +0.00000…+0.00000 | 0.986…1.067 |
| hdr-fast | Balanced | 5 | 5 | +0.00000…+0.00000 | +0.00000…+0.00000 | +0.00000…+0.00000 | +0.00000…+0.00000 | 0.899…0.999 |
| hdr-fast | Performance | 5 | 5 | +0.00000…+0.00000 | +0.00000…+0.00000 | +0.00000…+0.00000 | +0.00000…+0.00000 | 1.005…1.043 |
| sdr-slow | Standard | 5 | 5 | +0.00000…+0.00000 | +0.00000…+0.00000 | +0.00000…+0.00000 | +0.00000…+0.00000 | 0.982…1.116 |
| sdr-slow | Balanced | 5 | 5 | +0.00000…+0.00000 | +0.00000…+0.00000 | +0.00000…+0.00000 | +0.00000…+0.00000 | 0.944…1.021 |
| sdr-slow | Performance | 5 | 5 | +0.00000…+0.00000 | +0.00000…+0.00000 | +0.00000…+0.00000 | +0.00000…+0.00000 | 1.007…1.126 |

## Interleaved 4K Standard typed/typeless input path

The four-arm same-source, same-profile 4× tests retain exactly the same generated pixel bytes. The old typeless path `1` is an actual intermediate copy; 0.8.3 uses the new explicit typed view (`2`). Its additional peak process-local memory fell from 818.81 to 723.12 MiB on HDR (−95.69 MiB) and 818.75 to 723.12 MiB on SDR (−95.63 MiB). The complete post-first P50 changed by +0.0564 ms and +0.0183 ms, respectively; P95 by −0.0641 ms and −0.5351 ms. These short held-out sequences do not establish a broadly applicable speedup. They do establish the eliminated copy, pixel equivalence and lower process memory for compatible typeless input. Ordinary already-typed sources need no such conversion and retain the direct path.

| Scene | Version | Source resource | Actual input path (0 direct/1 copy/2 explicit) | Pixel identity vs native typed | PSNR dB | Post-first P50 / P95 ms | Peak extra MiB |
|---|---|---|---:|---|---:|---:|---:|
| hdr-fast | 081 | typed | 0 | True | 24.241 | 3.370 / 6.750 | 723.1 |
| hdr-fast | 081 | typeless | 1 | True | 24.241 | 3.534 / 7.594 | 818.8 |
| hdr-fast | 083 | typed | 0 | True | 24.241 | 3.323 / 6.879 | 723.2 |
| hdr-fast | 083 | typeless | 2 | True | 24.241 | 3.591 / 7.530 | 723.1 |
| sdr-slow | 081 | typed | 0 | True | 25.157 | 2.993 / 6.588 | 723.1 |
| sdr-slow | 081 | typeless | 1 | True | 25.157 | 2.854 / 6.938 | 818.7 |
| sdr-slow | 083 | typed | 0 | True | 25.157 | 2.935 / 6.580 | 723.1 |
| sdr-slow | 083 | typeless | 2 | True | 25.157 | 2.872 / 6.403 | 723.1 |

## Analytic tests (not aggregated with native games)

The 12 deterministic four-scene runs (96 truth images) and six common-linear-source PQ/SDR runs (54 truth images) produced exactly the original 0.8.1 prediction bytes. The paired color runs independently recalculated the fixed common-linear-space quality metrics. Example: Standard at 4× is 12.761 dB / .22181 SSIM / .31946 LPIPS for SDR and 12.784 dB / .17003 / .34178 for PQ; the 0.8.1 pair had the same results. Neither these synthetic values nor the two different Stray scenes imply that HDR universally improves or harms interpolation.

| Scene | Profile | Factor | Holdouts | PSNR dB | SSIM | LPIPS | Temporal error | Post-first P50 ms |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| analytic-bandlimited | 0.8.3 Standard | 3 | 8 | 34.904 | 0.99437 | 0.00491 | 0.00227 | 1.123 |
| analytic-bandlimited | 0.8.3 Balanced | 3 | 8 | 35.309 | 0.99482 | 0.00444 | 0.00213 | 1.222 |
| analytic-bandlimited | 0.8.3 Performance | 3 | 8 | 35.088 | 0.99332 | 0.00650 | 0.00482 | 1.115 |
| analytic-hud | 0.8.3 Standard | 3 | 8 | 16.312 | 0.50075 | 0.33305 | 0.10484 | 1.588 |
| analytic-hud | 0.8.3 Balanced | 3 | 8 | 16.312 | 0.50075 | 0.33305 | 0.10484 | 1.617 |
| analytic-hud | 0.8.3 Performance | 3 | 8 | 15.898 | 0.44178 | 0.36353 | 0.11700 | 1.239 |
| analytic-illumination | 0.8.3 Standard | 3 | 8 | 16.562 | 0.36261 | 0.30933 | 0.11838 | 1.253 |
| analytic-illumination | 0.8.3 Balanced | 3 | 8 | 16.541 | 0.36117 | 0.30895 | 0.11862 | 1.184 |
| analytic-illumination | 0.8.3 Performance | 3 | 8 | 16.573 | 0.35716 | 0.31306 | 0.11971 | 1.180 |
| analytic-occlusion | 0.8.3 Standard | 3 | 8 | 16.310 | 0.46792 | 0.40408 | 0.11060 | 1.215 |
| analytic-occlusion | 0.8.3 Balanced | 3 | 8 | 16.322 | 0.47111 | 0.40130 | 0.11107 | 1.152 |
| analytic-occlusion | 0.8.3 Performance | 3 | 8 | 16.000 | 0.42315 | 0.41929 | 0.12242 | 1.228 |
| analytic-paired-pq | 0.8.3 Standard | 4 | 9 | 12.784 | 0.17003 | 0.34178 | 0.17720 | 2.140 |
| analytic-paired-pq | 0.8.3 Balanced | 4 | 9 | 12.784 | 0.17003 | 0.34178 | 0.17720 | 1.734 |
| analytic-paired-pq | 0.8.3 Performance | 4 | 9 | 12.886 | 0.17085 | 0.34473 | 0.17500 | 1.614 |
| analytic-paired-sdr | 0.8.3 Standard | 4 | 9 | 12.761 | 0.22181 | 0.31946 | 0.17379 | 1.924 |
| analytic-paired-sdr | 0.8.3 Balanced | 4 | 9 | 12.762 | 0.22249 | 0.31855 | 0.17374 | 1.849 |
| analytic-paired-sdr | 0.8.3 Performance | 4 | 9 | 12.842 | 0.21577 | 0.32279 | 0.17330 | 1.911 |

**Completed:** 96 actual GPU cases, 1,615 held-out predictions (1,309 native + 96 analytic + 54 same-source color + 156 typed-path). All 96 complete prediction SHA-256 values matched their corresponding recorded prior prediction; every new timing and resource result was measured separately.

## 0.8.3 game integration regression

The ordinary and DEV product builds both use the same 0.8.3 runtime and production source revision `65d615b8`. The tested board is RTX 5090 D. Each test used the existing protected game runner; actual SDK binaries were matched by SHA-256, game inputs and settings were verified, and the original files were restored after the owned game and capture processes ended.

| Game / input | Actual mode and complete display groups | SDK or physical evidence |
| --- | --- | --- |
| Stray / Nexus DX11 Bridge, DEV | Driver-native Dynamic, selected 2× throughout; 1,393 complete groups (2,786 displayed frames). | All 1,393 have matching SDK batches. Cap 6→2→6 and NR on/off/on were applied; the driver selected the same 2×, at about 116 FPS. Input-to-base PCL medians 39.25–43.13 ms across measured windows. |
| The Witcher 3 / native DLSS-G, DX12 DEV | Dynamic maximum 6→2→6 yielded real 3×→2×→3×. | 167 / 169 / 165 complete groups strictly matched actual SDK outputs, with native Dynamic enabled in each window. |
| Baldur's Gate 3 / Vulkan Bridge, ordinary Release | Fixed 3×; still / pan 116 / 74 complete groups, 570 displayed frames. | Actual ordinary add-on, temporal runtime and 0.8.3 binary mapping; 116.02 / 115.98 displayed FPS; median PCL 41.02 / 45.25 ms. |
| The Witcher 3 / native FSR FG, DX12 DEV | Fixed 3×; 167 complete groups. | All 167 match actual SDK output; 166 uniquely join the native input packet through SDK to physical display. |
| The Witcher 3 / native XeSS-FG, DX12 DEV | Fixed 3×; 168 complete groups. | All 168 match actual SDK output; 167 uniquely join the native input packet through SDK to physical display. |
| Like a Dragon: Infinite Wealth / native FSR 3.0, DX12 DEV | Fixed 3×; 193 complete groups, 579 displayed frames. | 193/193 native source→SDK→host→physical groups and actual GPU completion receipts; 115.995 displayed FPS; median PCL 53.75 ms. |

These representative product runs verify 2,612 complete physical groups, with the actual input/provider distinguished from the output scheme and the previously validated 0.8.1 2×–6× / dynamic integration evidence retained for unchanged pacing code. This upgrade's controlled 2×–6× quality matrix and real fixture output coverage are separate from its current in-game 2×/3× samples. The three measured native Witcher 3 traces specifically reported 0.8.3 (`SdkVersion=524291`), HDR10 RGB10A2 typed source `InputPath=0`, and a direct D3D12 list. The new 0.8.3 typeless route is therefore a demonstrated input-compatibility and memory improvement, not a claimed performance gain in those already-typed games. Actual game PCL here describes matched input-to-base display, not a model's inference latency. These protected smoke runs are not a same-condition old/new game-performance experiment; the paired version comparisons above are the valid cost comparisons.

RTX 20/30/40 hardware and physical mixed-GPU configurations remain to be tested. Human subjective verification of HDR appearance, lighting changes, ghosting and shimmer also remains open. This is a local development build, not a public release.

## Build and RHI package verification

Both ordinary and DEV builds completed from production source `65d615b8`; both load the same actual 0.8.3 runtime binary (SHA-256 `6B1244F69BA771E94F2762BC42E081BE736F2A6AF7267369B43F8F26CDE3895F`). The DLL is 700,416 bytes, 136,192 bytes larger uncompressed than the earlier 0.8.1 source build. The preceding development package also differs in unrelated Nexus implementation details; whole-package changes are therefore not attributed solely to the library.

| Local development package | Size (bytes) | Difference vs official v2.1.0 | Difference vs prior Frayxel 0.8.1 development package |
| --- | ---: | ---: | ---: |
| Complete | 492,125,970 | +410,580 | +83,682 |
| Core | 10,673,340 | +410,618 | +83,688 |

The actual RHI 2.9.7.3 Stage implementation was replayed using an empty cache (manifest + complete ZIP) and an independent warm cache reconstructed from the official v2.1.0 assets (manifest + Core ZIP). Both deployed 90/90 hash-identical entries; the warm path reused all 16 shared runtime files. Frayxel's DLL and original MIT license are in Core, so an already matching runtime installation needs no extra runtime download. The local developer copy-out contains 74 verified files. These are unpublished packages; the official v2.1.0 release is unchanged.

With the same production source, the independent monitor regression also passed three targeted native cases (including the late-group fallback at unchanged multiplier), DEV Control 572 checks and ordinary MonitorSession 1,637 checks.
