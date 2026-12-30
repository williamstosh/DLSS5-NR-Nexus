# Frayxel 0.8.4: fixed HUD outlines and compatibility

**Development build, not a replacement download for the v2.3.0 runtime.** This update integrates the [0.8.4 source](https://github.com/shiquc/Frayxel-Frame-Generation/tree/ea8e3e5a688866ae757e3d17a2b884f34adbb737). Standard and Balanced now protect stationary HUD outlines in SDR even when the Nexus enhancement is off. The optional Nexus pass still reduces error on baked HUDs; in the current Nexus development source it defaults to off for lighter GPU cost. Saved explicit on/off choices and live switching remain available. The standalone SDK retains its own default-on contract. Performance and HDR use their existing kernels. There is no new motion-vector requirement, interpolation-rate limit, pacing backend or download for players to select.

## Where the change helps

![Mean absolute error of fixed HUD outlines in a synthetic SDR scene: upstream improves from 0.02966 to 0.02194; Nexus enhanced changes from 0.02028 to 0.02024. Lower is better.](../docs/images/benchmarks/frayxel-084-hud.svg)

RTX 5090 D; deterministic 1024×512 SDR motion, fixed opaque and translucent strokes, 3×. Same original images, intermediate targets, phases and scoring regions in all four arms. The unmodified upstream SDKs isolate the upstream change. The two Nexus variants measure the effect with the independent enhancement **on**. HUD mean absolute error is normalized to 0–1; lower is better.

| Profile | Upstream 0.8.3 → 0.8.4 | Nexus enhanced 0.8.3 → 0.8.4 |
|---|---:|---:|
| Standard | 0.029662 → 0.021945 | 0.020277 → 0.020239 |
| Balanced | 0.029683 → 0.021963 | 0.020269 → 0.020231 |
| Performance | 0.036493 → 0.036493 | 0.021840 → 0.021840 |

Upstream Standard's **26.0% reduction in HUD error** is a result on this fixture, not an FPS gain or a 26% improvement in overall game quality. On 0.8.4, adding Nexus enhancement still reduces this error another **7.8%** on Standard. All four Standard predictions match exactly in the no-HUD control, and the non-HUD world-edge error is unchanged in each matched profile. This is not a character-edge repair.

## Recorded game frames, compared offline on the GPU

Same 3840×2160 inputs, 3×, matched intermediate phases, enhancement on. Hold out the real intermediate frames for the Stray quality scores. This recorded-frame replay (including the producer times below) used a frozen 0.8.3 development SDK, SHA-256 `05e81808754cd92f3118353fe5fe0c3c56dc9349ba7cdc4b36a8b5b5f9afa1b2`. Its 71 embedded shader blobs are byte-identical to the shipped v2.3.0 DLL (`e3faa9b54f623a0e2465f405e1af423ba3abe58743abab067200475a819a2515`), but the PE executable-code section differs. The median duration of the synchronous producer after the first group is therefore the frozen-candidate timing, not the released DLL's timing, displayed frame time or input latency. The synthetic fixed-HUD comparison above used the actual released DLL.

| Stray sequence / profile | Generated frames per version | PSNR, dB: 0.8.3 → 0.8.4 | SSIM: 0.8.3 → 0.8.4 | Producer ms: 0.8.3 → 0.8.4 |
|---|---:|---:|---:|---:|
| SDR slow turn / Standard | 20 | 24.771352 → 24.771338 | .803803 → .803802 | 1.487 → 1.549 |
| SDR slow turn / Balanced | 20 | 24.771386 → 24.771373 | .803742 → .803741 | 1.296 → 1.332 |
| SDR slow turn / Performance | 20 | 24.828242 → 24.828242 | .802598 → .802598 | 1.088 → 1.112 |
| HDR10 fast turn / Standard | 16 | 24.866486 → 24.866486 | .673254 → .673254 | 1.734 → 1.700 |

The entire HDR fast-turn prediction sequence was byte-identical, including the character silhouette. Two Stray HUD clips (10 and 12 generated images) and a Mafia: Definitive Edition NR-on menu clip (4 images) also matched the previous enhanced SDK exactly. The [previous Mafia selection-state and Stray HUD acceptance](frayxel-hud.md) remains distinct from these shorter replays. Neither these results nor the small global SDR score changes establish an improvement in character shimmer.

**First-use latency:** In the first pass the new Standard and Performance producer each took about 1.1 s for their first 4K SDR group (1069 / 1182 ms). In two fresh-process repeats per version/profile using the actual released 0.8.3-enhanced DLL as the old arm, new first groups were **11.9–13.8 ms**, old **11.2–13.6 ms**, with identical prediction bytes. The initial stall did not repeat with warmed caches. The cause of that first-use stall was not isolated; steady-state figures above exclude it. No driver shader cache was cleared.

## Cost of the optional enhancement

4K SDR synthetic continuous motion, RTX 5090 D; median of 20 steady groups per cell, measured by GPU timestamps around the SDK batch (includes its history copy; excludes upload, readback, CPU waits and presentation). These are **0.8.4 off/on pairs**, not an upgrade speedup.

| Profile | 3× off → on (ms/group) | 6× off → on (ms/group) |
|---|---:|---:|
| Standard | 0.731 → 1.325 | 1.100 → 2.348 |
| Balanced | 0.546 → 1.113 | 0.923 → 2.135 |
| Performance | 0.320 → 0.829 | 0.579 → 1.666 |

## Real hardware display and scope

| Test | Evidence |
|---|---|
| Tomb Raider (2013) benchmark, 4K SDR, x86 DX11 → x64 Carrier; Frayxel Standard, fixed 3×, Streamline, NR and estimated guides off | At the physical output: **119.96 FPS**, 404 base + 810 generated over 10.120 s; all **403/403** complete base-to-base groups had exactly two generated frames. Display interval median / P95 **8.334 / 8.348 ms**. The sampling window cuts through groups at the ends. |
| Same game and machine, Auto requested (max 6), single-pass NR + RenoFX HDR10 | The live log confirmed 3840×2160 RGB10A2/PQ (color space 12). Hardware showed **119.87 FPS**, 607 base + 607 generated; **606/606** complete groups were 2×. P50/P95 intervals **8.334 / 8.347 ms**. No automatic change to another factor occurred in this window. ETW also recorded 51 Reflex PCL input events and 51 input-sample markers; this recording does not give an attributable input-to-display latency. |
| Candidate identity | The running game used the released v2.3.0 Windows add-on and the newly built Frayxel SDK; both were verified in the live process. Game exit was normal; collectors stopped and protected files were restored. This mixed test used enhancement on with the then-current released configuration, not the old add-on's ability to operate a new switch. |
| Current consumer | New ordinary and DEV-defined isolated production consumers discover and apply the new extension; the current ordinary consumer also works with the previous Nexus SDK and recognizes that stock 0.8.4 has no optional setter. The GPU test submitted and retired real work. |
| Switching and composition | On a D3D12 GPU, all **39/39** switched output phases matched the correct stock or enhanced reference in SDR, HDR10 and scRGB, at 2×/3×/4×/6×. Separate UI alpha composition and submitted typed-view slots passed. |
| Other paths | The producer/pacing contract and algorithms for original API inputs, Streamline Dynamic, Reflex and other supported backends are unchanged. Earlier game evidence is linked [here](frayxel-083-update.md). Other GPU generations, hybrid graphics, human shimmer/HDR impressions and further game-specific coverage still require their own evidence. |
| Newly built DEV host, same Tomb Raider (2013) 4K scene, fixed 3× with HUD protection toggled on → off → on | SDK version 0.8.4 and extension capability were observed in 382 verified GPU/producer groups. Applied-on: 199 accepted groups, 198 display groups; applied-off: 183 accepted groups, 182 display groups. Both setter calls returned success; 153 groups after the off receipt and 32 after the on receipt independently confirmed the setting. This was a segmented hot-transition window, not a steady-state FPS comparison. Normal benchmark exit and original file restoration verified. |

## Local integration and package validation

The same source candidate `4ce40b33630c7538605e70fb21718815600a70e6` completed serial ordinary and DEV Release builds (both exit 0) on 27 December 2026. Each built SDK matches SHA-256 `35ed136a4b9a2b1c0b89ef093f43ab44e8ac5e1ec0823f3157e4932a6823e31e`; the ordinary and DEV add-ons were separately identified. The ordinary unpublished Full/Core/Bridge and manifest were generated and checked with the existing packagers.

| Local unpublished asset | Bytes | Verification |
|---|---:|---|
| Full | 513,095,310 | SHA-256 `540678c99357c68cd32829f6d65dcad0d99ac80dae16dc8fec2e710fc35b65b5` |
| Core | 31,639,166 | SHA-256 `f943d7d5ea4b97ca6388c3e7f47c3ac75fb31bdf742bac2ebbf2163aded649bd` |
| Bridge | 5,913,471 | All 78 files verified; SHA-256 `1186ace4d2cc91ec78b2cb2973646a7f09be237bf73d721f3564f049481ee1db` |

All 120 Full/reassembled files were identical (104 Core, 16 shared dependencies); the Bridge archive is bound to this local package identity, not the published v2.3.0 assets. New integrated hot-toggle evidence comes from the DEV host; earlier fixed/Auto game results used the published ordinary host + new SDK. No new release was published.

## Provenance and reproduction

- 42 upstream files are pinned by source commit and content in the [source lock](../host/frayxel-source-lock.json). A source build is required: the independent upstream SDK download is still 0.8.1. The local enhanced D3D12 DLL is 4,030,976 bytes versus 3,450,880 bytes before. The package input checker accepted the new DLL, receipt and original MIT license. The local integration candidate above has been built and packaged; it remains unpublished.
- Upstream 0.8.4 introduces an optional Vulkan BGRA8 direct output and fixes a D3D11 return value. These are features of those upstream SDK backends. Nexus consumes Frayxel through D3D12, including on bridged paths, so it does not add a native Vulkan Frayxel DLL or claim that optimization in its D3D12 route.
- The 27 optional-enhancement-off compiled kernels match their unmodified 0.8.4 counterparts byte-for-byte. Between the two enhanced builds, all 61 unchanged shared kernels retained identical bytes; 10 existing SDR kernels changed. The five added legacy-path aliases match their former counterparts. All 71 compiled shader blobs in the 0.8.3 frozen local baseline also match the actual released v2.3.0 DLL.
- Use the [GPU verification](frayxel-gpu.md), [HUD scoring](frayxel-hud.md) and [quality metric specification](fg-quality.md) with the corresponding source revisions. Pair each SDK with its build receipt. A stock-vs-enhanced comparison must preserve identical endpoints and interpolation phases.
