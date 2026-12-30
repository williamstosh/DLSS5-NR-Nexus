# Frayxel native D3D12 verification

`-Production` checks whether the production consumer discovers the optional HUD setter on its actual SDK and, when present, applies the Nexus default-off preference before recording the first group and exercises explicit switching while submitted frame slots are in flight. Supply `-SdkPath` to compare the 0.8.3, 0.8.4, 0.9.1 extension or an unmodified upstream SDK. `-HudProtection` supports either enhanced SDK when the matching unmodified version is supplied in `-StockSdkPath`; it checks the named export and the version-specific capability bit. See the [0.8.4 fixed-HUD, GPU cost and real-display measurements](frayxel-084-update.md).

Run from the NR Nexus source directory after preparing the locked redistributable SDK with `tools/setup-frayxel.ps1`. The isolated executable is built and retired using the existing fixture lifecycle. Its input identity, GPU and output are recorded under the selected project `tmp` directory.

~~~powershell
pwsh ./tools/test-frayxel-gpu.ps1
pwsh ./tools/test-frayxel-gpu.ps1 -Production
pwsh ./tools/test-frayxel-gpu.ps1 -Performance
pwsh ./tools/test-frayxel-gpu.ps1 -UHD
~~~

The SDK tests submit synthetic original frames to a physical NVIDIA D3D12 direct queue. They verify real-frame IDs, output masks, one history update per original frame, factors 2× through 6×, zero-output 1× history recording, arbitrary ordered phase times, reset and subsequent valid outputs. Actual generated GPU images are copied to readback memory. Each interpolated moving-pattern image has to be closer to its continuous ground truth than either source frame.

The production fixture exercises `frayxel::Stream` directly through Begin, its real phase provider Acquire, GPU submission and input fence, End, TrackBase on an actual 1× group and Drain. The receiver copies actual images or the BGRA row-padded buffer returned by the provider. A real game or Streamline physical display receiver is not part of these fixtures.

## Integration choices

The development build uses the [upstream 0.9.1 source revision](https://github.com/shiquc/Frayxel-Frame-Generation/tree/5845ea0508b26f42474d9262772ceeeba88928e1) and its real-time V2 contract. It supplies images to the active Streamline session; it does not present additional frames itself. The historical 0.8.1 measurements below describe the initial Nexus integration. The recorded-image benchmark (test-frayxel-quality.ps1) explicitly retains the enhanced arm for reproducibility across product defaults.

| Upstream feature | How Nexus uses it |
|---|---|
| Three flow qualities | Standard is the default. Balanced reduces work at full motion resolution; Performance uses half-resolution motion with full-size output. |
| Cached flow / Edge V4 (0.9.1) | The SDK supports reuse of a submitted source pair for later composition. Existing Streamline phase callbacks deliver the full count but no target timestamp; Nexus retains its single fixed batch for them. Edge V4 corrects SDR border reconstruction in upstream-supported profiles; the optional HUD extension preserves the same motion and HUD support when composing cached pairs. |
| Fixed HUD edges (0.8.4) | Standard and Balanced SDR retain upstream fixed-edge protection even when the separate Nexus enhanced HUD option is off. HDR and Performance retain their own paths. The Vulkan BGRA output option belongs to the upstream Vulkan SDK; Nexus uses its D3D12 SDK even when game input is Vulkan. |
| Typed D3D12 input views (0.8.3) | The SDK can consume an explicit compatible view of a typeless color resource directly. Nexus keeps its existing copies when inputs require a color conversion or a queue-ownership transfer, and retains compatibility with SDKs that do not export the view API. The actual format and ownership determine the route. |
| HUD, occlusion edges and fast pans | When ReShade supplies a real separate GUI layer, Frayxel estimates motion from the clean scene and composites the current premultiplied FP16 GUI onto each generated phase. Baked game HUD and other overlays use the locked screen-space edge-protection shader. New targeted GPU and in-game HUD validation are pending. |
| Scene cuts / arbitrary phases | The three profiles retain upstream cut detection; the caller also resets on actual input discontinuity. The provider generates the phase count the real output group requested. The separate [nonuniform phase study](#explicit-nonuniform-phase-study) measures the value of a real timing request and the missing production scheduler contract. |
| HDR | The SDK accepts HDR10 PQ and scRGB; active Streamline output format and color space still have to agree. The real game tests below use HDR10; accepting a 16F texture in the SDK alone is not a scRGB display result. |
| Pixel art / 2× learned fusion | Pixel art is incompatible with the SDK's arbitrary-phase flow interface and HDR. The separate 2× fusion network cannot provide the requested variable multi-phase groups. Neither has a product toggle for this path. |
| Prewarm, allocation budget and timing | Three fenced slots are reused. GPU timing is collected only during developer capture. Allocation and timing benchmarks are provided below; eager prewarm and an additional memory-reservation option have no measured end-to-end benefit here. |
| CUDA / Tensor Cores | The actual full-generation CUDA scalar and WMMA L2 experiments produce identical output to each other. Relative to the original Frayxel Performance profile the quality differences are small, but all six matched real 4K cases incur greater warm complete generation cost and about 428 MiB extra process-local memory. Retain the original HLSL product path; see [full real-frame study](frayxel-cuda-full.md). |
| Multipliers above 6× | The pinned API and the active Streamline receiver each carry up to five intermediate images. More would require real producer **and** complete display-group support, not an extra menu entry. |

## 0.8.3 typed-input regression

See the [0.8.3 full 96-case quality/transport comparison](frayxel-083-update.md) for real and deterministic held-out image metrics, timing and resource accounting.

On the RTX 5090 D, the actual source-built 0.8.3 library reports version `0x00080003`, exports `fxRecordViewsD3D12`, and reports the Balanced capability. The production GPU fixture exercised RGBA8, BGRA8, HDR10 PQ and scRGB 16F with typed and typeless resources: 88 typeless-view outputs were byte-identical to the typed-input images (22 per format). Both sRGB input conversions retained their copy route and all 44 images matched. With the previous 0.8.1 library the optional export is absent; the existing copy paths passed all 132 typeless/sRGB comparisons. The same run exercised actual queue fences, three busy output slots and the nonblocking fourth-slot refusal, including cross-queue failed-record retirement and the subsequent correctly generated image. The separate device-identity fixture also verified the source-built runtime only accepts the same underlying COM device and rejects foreign resources, lists and fences.

The active SDK now links its own static CRT; its PE imports are the system D3D12 and Kernel32 libraries. The historical pinned 0.8.1 and original 0.8.3 device-identity builds contained byte-identical shader bundles. The newer HUD patch changes the active shader bundle; the historical 0.8.3 lock is retained for exact comparison. The three quality choices and D3D12 interpolation dispatch remain unchanged; the new view route avoids the additional typed copy only where the actual source requires it. Nexus's DX11 and Vulkan bridges use D3D12 inference, so upstream changes confined to the native D3D11 backend do not change those bridges.
## Initial 0.8.1 physical hardware evidence

Tested NVIDIA GeForce RTX 5090 D, driver 621.47, Frayxel D3D12 SDK v0.8.1 (historical source and binary build identity are in the retained 0.8.1 lock and test receipts). Board/API capabilities: five output images, arbitrary phases, timing and both HDR encodings.

- Three profiles (Standard, Balanced, Performance), RGBA8 SDR, HDR10 PQ and scRGB 16F at 512×256: **261 generated moving-pattern images passed the phase-position oracle**.
- Production provider: 88 generated images across RGBA8, BGRA8, HDR10 and scRGB; 22 per format. BGRA restored the same color results as RGBA8. Group count changes, one 1× group without phase requests, explicit reset and continued slot reuse all passed.
- At the synthetic scene cut, all SDR/PQ profiles selected the correct two adjacent real endpoints without blending. scRGB profiles did not recognize this specific hard cut; their generated images were mixed. Explicit history reset was successful in all profiles/formats. Treat built-in scene detection as useful but imperfect; use known real resets and preserve the format-specific limitation in visual testing.

Steady 6× SDR GPU time (20 measured frames after warmup, identical alternating input pattern):

| Resolution | Standard | Balanced | Performance |
| --- | ---: | ---: | ---: |
| 1920×1080 | 0.343 ms | 0.288 ms | 0.206 ms |
| 3840×2160 | 1.023 ms | 0.843 ms | 0.582 ms |

At 4K, Standard spends about 0.464 ms on optical flow and 0.539 ms on five-phase composition; Balanced, 0.259 and 0.564 ms; Performance, 0.146 and 0.416 ms. The measured whole batch includes SDK history copy and other recorded work. It excludes source upload, readback, queue wait time, CPU submission, Streamline and monitor display. SDK internal images after all three slots are initialized: 181.5, 146.4 and 62.8 MiB respectively; excludes caller-owned input and output images. There is no implication that the complete game will see these same costs.

Quality on this synthetic input is consistent with using Standard as the quality-first default, Balanced as a full-resolution reduced-cost profile and Performance as a half-resolution motion option. Game-scene visual comparison remains separate from this deterministic pixel oracle, and other GPUs require corresponding real-machine evidence.

## Streamline display in a real game

RTX 5090 D, Stray, DX11 Bridge, 3840 × 2160 HDR, one NR pass, Standard Frayxel. Complete physical base/interpolation groups were linked by Streamline markers, per-frame NVIDIA flip requests and display events. FPS and the 1% low describe the displayed frames, not application submissions.

| Mode | Scene | Complete displayed groups | FPS / 1% low | P95 interval | Mean generation GPU time | Median PCL |
|---|---|---:|---:|---:|---:|---:|
| Fixed 3× | Still | 194 × (1 base + 2 generated) | 116.07 / 99.98 | 9.29 ms | 0.774 ms | 75.61 ms |
| Fixed 3× | Camera pan | 69 × (1 + 2) | 116.07 / 65.00 | 9.66 ms | 0.864 ms | 58.45 ms |
| Native Dynamic | Still | 291 × (1 + 1) | 116.06 / 99.35 | 9.20 ms | 0.544 ms | 40.33 ms |
| Native Dynamic | Camera pan | 104 × (1 + 1) | 116.00 / 57.52 | 9.73 ms | 0.554 ms | 39.08 ms |

The driver reported native Dynamic enabled and selected 2× throughout this capture. It is not a fixed-vs-Dynamic cost comparison: the fixed sample above generated a different number of frames per base. GPU timing covers completed SDK batches. PCL here is the matched input-to-base-display measurement, not GPU generation time or a click-to-photon measurement. Captures: `fixed3e`, `dynamic3a`.

### Four actual backends, one game scene

Stray, Steam build 12863654; RTX 5090 D, 4K HDR, same save, one NR pass, fixed 3×, the same Streamline output and frame cap. Each row is a separate run of the same instrumented binaries. Values are **still / camera pan**. Every algorithm produced **194 / 69 complete physical 3× groups** in the two measured windows.

| Algorithm | Display FPS | 1% low (FPS) | P95 interval (ms) | Median input-to-base PCL (ms) | Whole-board power (W) | Peak board memory (MiB) |
|---|---:|---:|---:|---:|---:|---:|
| Frayxel | 116.08 / 116.05 | 98.22 / 73.74 | 9.23 / 9.42 | 53.39 / 52.23 | 396 / 394 | 14,449 / 14,467 |
| DLSS-G | 116.08 / 115.99 | 92.61 / 65.43 | 9.53 / 9.77 | 61.34 / 82.89 | 453 / 451 | 15,184 / 15,202 |
| XeSS-FG | 116.09 / 116.17 | 87.23 / 61.62 | 9.50 / 9.32 | 62.74 / 79.71 | 462 / 461 | 15,969 / 15,988 |
| NVIDIA VFG | 116.07 / 116.10 | 100.43 / 72.15 | 9.29 / 9.25 | 56.34 / 72.72 | 424 / 422 | 17,577 / 17,596 |

FrameView was recorded concurrently. It reported 3× on every captured row of each run. The independent physical reduction links the NVIDIA frame group and display scan, rather than inferring the ratio from aggregate FPS. The ordinary (non-instrumented) Frayxel build was also run: FrameView recorded 592 / 219 displayed rows, all at 3×, averaging 116.070 / 116.041 FPS. Physical display yielded 194 / 69 complete groups and 116.075 / 116.037 FPS in the matching scene windows.

These are complete player routes, not an isolated interpolation-kernel comparison. DLSS-G and XeSS-FG used the existing guide estimation required by their Stray configuration; Frayxel and VFG used color only. Steam's manifest hashes differed across launches although the build ID, save, game and driver configuration, host binaries and display mode matched. Board memory and power are totals, not memory allocated or power consumed by the algorithm alone. The physical PCL medians use 23–24 still samples and 10 pan samples per run; the short pan window is not a broad latency ranking. Frayxel's completed SDK batches averaged 0.775 / 0.864 ms. No equivalent completed GPU timer was exposed for the other three in this capture.

### Fixed vs native Dynamic at the same displayed rate

The next two Stray runs differed in only one persisted Nexus setting: native Dynamic off/on. Both actually displayed 2× throughout, with 291 complete groups while still and 104 during the pan. Streamline reported the native driver mode on in the Dynamic run. FrameView independently reported 2× in both runs.

| Mode | Display FPS, still / pan | 1% low (FPS) | Median PCL (ms) | Mean generation GPU (ms) | Mean board power (W) |
|---|---:|---:|---:|---:|---:|
| Fixed 2× | 116.07 / 116.00 | 93.48 / 62.77 | 39.92 / 43.49 | 0.543 / 0.554 | 532.51 / 526.39 |
| Native Dynamic, actual 2× | 116.08 / 116.06 | 95.46 / 63.91 | 42.76 / 38.62 | 0.544 / 0.555 | 532.20 / 527.41 |

At matched output, Dynamic used 0.31 W less in the still window and 1.01 W more during the pan. The approximately 140 W gap seen when comparing **3× fixed to 2× Dynamic** was not reproduced at matched 2×. This is a short, scene-specific comparison; it does not characterize other games, architectures or multiplier transitions.

### Real NR and maximum settings during native Dynamic

In the same Stray save, changing the native Dynamic maximum 6× → 2× → 6× updated the live Nexus setting. All 1,392 matched game/SDK/display groups across the five short periods were 2×. Because the driver was already choosing 2×, this run shows continuity through a cap edit, not that the low cap suppressed a higher chosen rate.

The Witcher 3 supplied the complementary case: the driver was already generating **3×** in native Dynamic before lowering the cap. With live maxima **6× → 2× → 6×**, 164 complete 3× groups, 165 complete 2× groups, and 161 complete 3× groups reached the display. All 490 matched a native submission and a Frayxel SDK batch. Separate successful driver-state reads reported Dynamic enabled throughout (19 / 19 / 18 observations). The corresponding display rates were 104.10 / 69.94 / 102.43 FPS and each window had 24 matched PCL samples. Capture: `w3fxcap`. This establishes a binding cap and its release on this game-owned session, not on every game or GPU.

After adding the game-owned NGX history and pause handling, the ordinary product build again displayed 92 complete 6× groups (116.03 FPS, 1% low 94.65; 26 PCL observations, `w3finalprod6`). With the same compiled source the instrumented build repeated the native Dynamic cap test: 164 complete 3× groups, 165 complete 2× groups, then 162 complete 3× groups; all 491 were tied to their native submissions and Frayxel batches (`w3finalcap`).

A separate on/off/on run exercised the actual NR toggle. Successful NR source frames advanced from 2,416 to 2,694, stayed at 2,700 throughout the off window, and then advanced from 2,816 to 3,094 after re-enabling. Stationary board power followed 532.5 → 239.9 → 531.9 W (15 samples per window). Native Dynamic stayed on and all 835 matched static/motion groups displayed the expected 2×. The earlier test’s integer off request was rejected; these figures come from the corrected Boolean toggle and measured NR work.


### Inputs owned by the game

The following DX12 captures used the original game integration as the input, the actual Frayxel SDK as the producer and the existing Streamline output. The middle column counts only complete **3× groups** whose corrected physical display times all fall inside the sample window. The next column additionally requires an unambiguous native input, original resource owner, SDK and display chain. The two cohorts have slightly different window-edge coverage.

| Game / actual input | Complete physical 3× groups | Full source-to-display matches | Display FPS / 1% low | Matched PCL samples |
|---|---:|---:|---:|---:|
| The Witcher 3 / native XeSS-FG | 164 | 163 | 103.94 / 85.29 | 24 |
| The Witcher 3 / native FSR FG (FFX API) | 165 | 164 | 103.89 / 87.85 | 26 |
| Like a Dragon: Infinite Wealth / native FSR 3.0 FG | 192 | 192 | 115.94 / 67.01 | 24 |

The Witcher 3 probes verified the selected FG switch, while the native per-frame SDK events independently identified XeSS-FG versus FFX API. In Like a Dragon the native legacy FSR 3.0 callbacks, input ownership, Frayxel GPU completion and physical scan matched for all 192 base and 384 generated images. The first Like a Dragon run had native presents only. Those were not counted: the successful rerun followed the fix that retires actual Streamline callbacks independently of how many images ultimately reach the display.

Captures: `w3fxxess3`, `w3fxfsrapi3x`, `lad8-product-v2`. These source-specific results do not certify a different game's integration or an untested GPU generation.

## Vulkan Bridge under a real two-pass NR load

Baldur’s Gate 3, 4K HDR, RTX 5090 D. The runtime confirmed two full-resolution NR passes in the game; 327 successful NR source frames were processed during the Dynamic capture. The driver reported native Dynamic, V-Sync and VRR active. **44 groups** matched a valid Frayxel-generated GPU phase, the same Streamline token and a complete physical 2× display group. **222** other groups had one source frame and one physical display.

There were also 30 valid GPU batches whose token had only one actual display, and 30 transition groups where NGX explicitly requested reset, Frayxel generated nothing, and the driver displayed twice. Counting either category as complete interpolation would overstate the result. The reset updated the source history; the following valid batch used that exact source. In total the 74 valid generated GPU batches averaged 0.578 ms; the overall displayed stream measured 80.85 FPS, 1% low 40.36 FPS and median input-to-base PCL 41.87 ms (23 samples). Capture: `bg3dynp2`. This is a Vulkan game using the D3D12 Streamline bridge, not a native Vulkan Streamline Dynamic session.

The same two-pass configuration with the ordinary product binaries and fixed 3× produced 190 complete 3× display groups at 116.00 FPS, 1% low 102.27 FPS and median PCL 49.18 ms (27 samples; `bg3fixedp2`). The ordinary build does not emit the DEV-only per-batch SDK trace. Fixed 3× and this native Dynamic run did not generate the same number of frames, so the difference is not a fixed-versus-Dynamic overhead measurement.

## Native pause and resume in The Witcher 3

With a true game-owned DX12 DLSS-G input at fixed 3×, two independent OCR reads confirmed the real pause menu and two confirmed its disappearance. The paused interval had no NGX evaluator groups. On return, the first reset group seeded only the current source frame: the SDK received zero phase requests, generated no valid image, and accepted this frame as new history. The stable windows before and after the pause each had 163 fully matched 3× display groups. Capture: `w3pause3b`.

The game stopped calling NGX rather than explicitly toggling `NotRenderingGameFrames` or `DLSSG.EnableInterp` during this test. Those explicit flags and signed/unsigned values are exercised in the native ordering fixture; they were not observed changing in this game.

## Generated images during actual camera movement

Stray, 4K HDR10, RTX 5090 D, fixed 3×. Each backend ran the same save and camera script with the same developer build. A readback captured the same central 192 × 96 region of the 10-bit output for each real image and the two intermediate images. The group counts below require the producing backend, GPU completion and the complete physical display group to match. Consecutive groups supply both real endpoints of a pair. The first two numeric columns are **slow pan / fast pan**; the other counts combine both speeds.

| Algorithm | Matched 3× groups | Generated samples with both endpoints | Copies of either real endpoint | Identical adjacent generated samples | Expected order / tie / reverse |
|---|---:|---:|---:|---:|---:|
| Frayxel | 4 / 4 | 6 / 6 | 0 | 0 | 6 / 0 / 0 |
| DLSS-G | 4 / 4 | 6 / 6 | 0 | 0 | 6 / 0 / 0 |
| XeSS-FG | 4 / 4 | 6 / 6 | 0 | 0 | 6 / 0 / 0 |
| NVIDIA VFG | 4 / 4 | 6 / 6 | 2 | 0 | 6 / 0 / 0 |

Order compares the two possible assignments of the intermediate images to the earlier and later real endpoints using mean absolute RGB code-value difference. This detects repeated frames and phase reversals in this region and sample; it does not score optical-flow accuracy, HUD artifacts, whole-frame HDR appearance or perceived smoothness. The synthetic GPU tests above use known intermediate ground truth. Captures: `qfx3c`, `qdlss3`, `qxess3`, `qvfg3`.

## HUD and overlay protection

See [the targeted HUD regression](frayxel-hud.md) for the real source-built SDK comparison, fixed HUD/ghost/partial-alpha/world-edge accuracy and cost, the actual Stray three-model phase capture, and independent host/game layer integration status. The reusable analytic HUD fixture uses exact intermediate reference images.

## Cross-queue history retirement

Run `pwsh ./tools/test-frayxel-gpu.ps1 -CrossQueue`. The regression uses the real SDK and the physical RTX 5090 D with a compute evaluator on the same device as the presenting direct queue. The SDK's actual format query rejects the selected source format. Holding the direct owner queue behind a controlled fence keeps all three submitted 1× staging copies in flight, even when the caller supplies an unrelated completed compute fence. The failed batches must pin their source, copy and direct allocator until their own owner signal; a fourth nonblocking Begin must decline the unavailable slots. After releasing the gate, the slots retire. A valid 1× history update then produces an actual next-frame midpoint closer to the ground-truth intermediate than either source. No game or display-pacing claim is made for this targeted queue-type fixture.

## Held-out gameplay images (same input across color-only models)

Use `tools/test-frayxel-quality.ps1` with an uncompressed, tight-row `RGBA8` or `RGB10A2` (PQ) file of consecutive real game frames under `tmp/`. Each invocation accepts a factor 2–6 and `fx0` (Standard), `fx1` (Balanced), `fx2` (Performance), or `vfg` (NVIDIA VFG model 1); it runs the actual Nexus producers on one physical NVIDIA D3D12 device. Retain identical input frames, frame order, source encoding and factor across comparisons. Feed every Nth real frame, predict the held-out frames at phases j/N, and record the true capture timing separately to identify nonuniform sample intervals. The first source frame seeds history only. When real capture QPC timestamps are available, supply <input>.timestamps-ns.txt (one strictly increasing integer nanosecond value for every original frame). Frayxel receives the actual normalized source time; the output phases remain j/N for both algorithms. Without this optional sidecar the fixture labels the nominal source clock.

The fixture records `predictions.raw` in the original color encoding; `predictions.csv` maps each row to zero-based source left/right/target indices and phase. `full_ms` is wall elapsed from the resident source texture through actual producer execution, all generated phases, synchronization and GPU readback copies. It excludes file I/O, CPU mapping and the initial source upload. Times are repeated for each phase of a group; aggregate by unique left/right pair. First inference may include lazy resource/pipeline construction; report it separately. `producer_ms` is an inner producer interval, includes the Frayxel destination copy but not VFG's final D3D12 import-to-texture copy, and is therefore diagnostic rather than the primary cross-model comparison. Local video-memory usage is a process/adapter budget query, including fixture resources, not algorithm-only allocation; `result.log` records the initial baseline.

XeSS-FG also consumes motion/depth guides; RGB-only color inputs are insufficient for a like-for-like XeSS integration. Test actual matching guides separately instead of representing neutral guides as real game geometry.

## Explicit nonuniform phase study

Run `pwsh ./tools/test-frayxel-gpu.ps1 -ExplicitPhaseStudy`. Each case submits the same analytically defined moving RGB source pair to the real Frayxel SDK on RTX 5090 D. One stream requests the standard 4× phases **0.25 / 0.50 / 0.75**, the other uses `fxRecordPhasesD3D12` with **0.15 / 0.60 / 0.86**. These are nonuniform adjacent time intervals, not merely an overall phase shift. All outputs are compared with the exact analytic references at the latter three times. MAE uses the native encoded RGB numerical range used by the existing fixture (linear extended values for scRGB); compare within each row only.

| Profile | Encoding | Uniform output MAE against requested references | Explicit nonuniform MAE |
|---|---|---:|---:|
| Standard | SDR | 0.036557 | 0.007759 |
| Standard | HDR10 PQ | 0.038986 | 0.009428 |
| Standard | scRGB | 0.148923 | 0.043143 |
| Balanced | SDR | 0.036202 | 0.007229 |
| Balanced | HDR10 PQ | 0.038986 | 0.009428 |
| Balanced | scRGB | 0.148923 | 0.043143 |
| Performance | SDR | 0.040182 | 0.012204 |
| Performance | HDR10 PQ | 0.042739 | 0.015093 |
| Performance | scRGB | 0.149904 | 0.049198 |

For each of the nine profile/encoding cases, search actual GPU image differences against a separate 0.02-step analytic time grid. The uniform outputs consistently best matched 0.24 / 0.50 / 0.76, whereas explicit outputs best matched **0.16 / 0.60 / 0.86**. All nine cases reduced MAE against the intended nonuniform references. This verifies phase-position behavior in this controlled moving pattern and the potential to reduce apparent motion-speed errors when real output positions are unequal. It is not a game-wide visual quality or frame-pacing result. The earlier fixture also tests shifted phases; this case tests genuine nonuniform spacing.

**When the capability is useful.** Given the actual time identities of the consecutive real inputs `t0` and `t1`, and intended output time `ti` inside that interval, the phase is `(ti - t0) / (t1 - t0)`. Uniform phases are correct only when intended intermediate times are equally spaced. Irregular base-frame periods or output targets can change the required phase; fixed phase positions under real unequal intervals can present motion at the wrong intended time. The intended times and both source times must share a trustworthy timeline; after-the-fact scanout timestamps are useful to evaluate such a mismatch, not to provide the next batch's advance target.

**Production decision.** Nexus's current Streamline `PhaseRequest` supplies resource/list, count, index and reset, but no reliable preannounced target-time per output image. The game-owned and private Streamline evaluators own their pacing, including native Dynamic selection. The current Frayxel production provider therefore generates the requested number of uniformly spaced images, once per input group; it uses the explicit SDK entry for zero-output history updates. The exact nonuniform generation ability is supported by the SDK and measured above, but it is not active for production sendout. See [the actual downstream implementations, production telemetry replay and causal phase/pixel comparison](frayxel-phase-timing.md) for the tested alternative; its benefits are local rather than a consistent physical-clock improvement. A scheduler that actually owns or exposes per-phase target timestamps before evaluation could provide useful explicit times, provided those are paired with actual input-frame identities. A future supported Streamline timing contract is such a candidate. Past output intervals from ETW/PresentMon/FrameView, FPS ratios, Reflex cap or user sliders alone cannot determine the next physical targets. Nexus software pacing is outside this Frayxel integration. Keep current Streamline pacing, and revisit actual product adoption once those authoritative target timestamps exist and a same-condition physical delivery/phase-quality benefit can be tested. No separate phase option is needed.
