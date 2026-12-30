# Frayxel 0.9.1 upgrade: cached composition and edge reconstruction

The normal and DEV source use [Frayxel 0.9.1](https://github.com/shiquc/Frayxel-Frame-Generation/tree/5845ea0508b26f42474d9262772ceeeba88928e1), built from the locked MIT source. The Windows upstream prebuilt 0.8.1 release is not this source build. Nexus Enhanced HUD protection remains default Off, with explicit saved choices and hot switching preserved. The new cached estimate/compose contract retains motion and optional HUD support for the submitted pair; existing Streamline requests provide a full fixed count rather than a target display time and continue using one batch. Edge V4 retains the upstream SDR border-correction scope; experimental auto-HUD and history paths are not installed.

## Same-input GPU evidence

RTX 5090 D, D3D12, Standard 3×, original enhanced HUD arm (reused existing quality fixture), 512×256 analytic sequences, 8 generated images per row. PSNR and SSIM use known exact-time frames, edge MAE is normalized RGB code-value error in the outside 80-pixel strip. SSIM uses 11×11 Gaussian sigma 1.5, valid crop. These are isolated synthetic inputs, not visual game ratings.

| Sequence | PSNR dB 0.8.4 → 0.9.1 | SSIM | Edge MAE (0–255) |
|---|---:|---:|---:|
| SDR bandlimited | 34.904 → 35.006 | 0.994372 → 0.994357 | 0.70073 → 0.66910 |
| SDR occlusion | 16.31020 → 16.31037 | 0.467863 → 0.467868 | 27.83832 → 27.83622 |
| HDR10 PQ HUD | 16.69906 → 16.69906 | 0.521946 → 0.521946 | 24.03874 → 24.03874 |

HDR10 synthetic output and four generated 4K Mafia menu frames reconstructed from exactly the same retained original capture are byte-identical between versions. Small synthetic timing samples are not used to claim a performance gain. The upstream recorded T600 experiment independently reports its own Edge V4 results in [the original data](https://github.com/shiquc/Frayxel-Frame-Generation/blob/5845ea0508b26f42474d9262772ceeeba88928e1/experiments/edge091/README.md); Nexus independently verified the 740-file archive and recomputed its reported 1,750 game-frame edge error (MAE 6.1113→6.0359). This is upstream recorded evidence, not a Nexus physical-display test.

Native GPU acceptance: upstream realtime regression on both unmodified and Nexus-compatible SDKs, with enhancement enabled and disabled (all three exit 0); production Nexus consumer submits and retires actual GPU work across RGBA8, BGRA8, HDR10 PQ and scRGB, 22 phase images per format, plus exact separated UI composition, typed views, varying factors, and actual HUD toggle/retirement tests. 27/27 basic compiled kernels with enhancement off match stock upstream; 61/81 existing compatible kernels remain byte-identical to the 0.9.0 candidate, with the other 20 SDR fusion variants incorporating Edge V4.

## Actual display A/B

Portal 2 laser-intro, Vulkan 32-bit source → D3D12 Carrier, 3840×2160, same current Nexus DEV host and 6.9.1 ReShade, RTX 5090 D, fixed 3× Standard, HUD enhancement Off. Only loaded Frayxel SDK changes. Independent physical hardware-present events on one output swapchain; approximately 10.13 s per capture.

| SDK | Display FPS | Physical B / G / unknown | Complete 3× groups | P50 / P95 displayed interval |
|---|---:|---:|---:|---:|
| 0.8.4 | 119.061 | 400 / 802 / 4 | 397 | 8.3334 / 8.3438 ms |
| 0.9.1 | 119.052 | 401 / 803 / 2 | 399 | 8.3334 / 8.3461 ms |

DEV trace: both arms contain 401 accepted GPU batches, median producer GPU interval 0.538976 → 0.526656 ms (0.8.4 → 0.9.1). Actual source calls reported 0.8.4 / 0.9.1 respectively, HUD applied Off in 402 / 401 calls, with one warm-up per arm. PCL/Reflex marker frame IDs were observed (404 / 403); marker presence is not a direct absolute PCL latency measurement. Actual mapped SDK hashes verified and both capture windows completed. The protected runner terminated its owned game at cleanup rather than obtaining a normal game exit; original protected file hashes and collector shutdown verified. Older Tomb Raider 2013 comparison did not start its old host successfully before SDK load; it is not a demonstrated SDK regression. The current Vulkan Carrier route passes physical output. Subjective edge/HUD visual observation and other game environments remain separate verification items.

## Native DX11 and DX12 physical output

The same current Nexus DEV host and Frayxel 0.9.1 SDK were mapped into both native x64 game processes with official ReShade 6.9.1, at 3840×2160 on RTX 5090 D, Standard fixed 3× and enhanced HUD Off. The Forest is the native DX11 source with the internal D3D11/D3D12 interop bridge, after skipping the intro and reaching the interactive plane wreck. Resident Evil 4 is the native DX12 source after continuing Chapter 1 to the interactive wooden door. Both are independent Streamline Frayxel output, not engine-provided native FG conversions. NR was not evaluated successfully in the DX11 fixture (the shared NR model was not staged); NR was disabled in the DX12 fixture. The scope here is the actual Frayxel FG consumer.

| Native source | Present success | Scoped displayed B / G | Hardware B / G | Hardware display FPS | Accepted producer batches | Median producer GPU |
|---|---:|---:|---:|---:|---:|---:|
| The Forest, DX11 | 1167 / 1167 | 388 / 776 | 278 / 769 | 104.18 | 389 | 0.551008 ms |
| Resident Evil 4, DX12 | 1167 / 1167 | 388 / 776 | 285 / 773 | 105.25 | 389 | 0.722016 ms |

The approximately 10.05 s capture windows both have one identified output chain and exactly three displayed content frames per base frame; hardware-only events are separately counted rather than treating the non-hardware dispositions as physical events. The DEV trace has 389 successful source batches and 389 accepted GPU producer batches per game, with SDK version 589825 (0.9.1), HUD Off and SDK result zero throughout. Both game processes exited normally, both collectors stopped, and all 10 / 23 protected entries (including original RE4 mod files) were restored and hash-verified. The DX11 generated configuration migration backup was moved to the test evidence directory; no original game file was removed. This closes representative current-version native DX11, native DX12 and Vulkan Carrier delivery. These short capture windows are not a broad performance or all-game compatibility claim.
