# Frayxel phase timing and Streamline integration

**Scope:** timestamps of intermediate images, not model quality or achieved FPS. Frayxel can generate images at arbitrary increasing time fractions between consecutive real source images. This is particularly useful when a variable-rate source feeds a fixed-rate display or when a presentation target falls between the usual equally spaced interpolation positions.

For real content timestamps A and B, an intermediate image for target T should represent phase (T − A)/(B − A). For example, with a 34 ms source interval and a 10 ms target period, targets 5, 15 and 25 ms after A require phases 0.147, 0.441 and 0.735. A three-image batch does not generally imply phases 0.25, 0.50 and 0.75. A correct phase can reduce apparent motion-speed error when the intended image times are unequal; choosing an arbitrary phase without a target time can introduce that error instead.

The [native GPU verification](frayxel-gpu.md) includes actual nonuniform-phase tests of the Frayxel SDK on an RTX 5090 D. This document establishes which scheduler information the game integration actually has.

## Upstream and downstream evidence

[Frayxel's integration guide, lines 46–74](https://github.com/shiquc/Frayxel-Frame-Generation/blob/c521d94e5938d9e748e6fac88414f76c2985f93e/docs/integration.md#L46-L74) describes the three V2 explicit-phase functions, including fxRecordPhasesD3D12. Up to five distinct phases in (0,1) may be requested at once; the input's fixed multiplier and mask are zero. A zero-phase request advances history without generating an image. The caller supplies the target times, guarantees the recorded work's lifetime and retires each group. The [public realtime sample](https://github.com/shiquc/Frayxel-Frame-Generation/blob/c521d94e5938d9e748e6fac88414f76c2985f93e/samples/realtime_native/main.cpp#L43-L61) requests 0.18, 0.47 and 0.76 on one batch and prints its generation results. It does not present to a display.

### FluxScale: a complete, public example

At [FluxScale 040965a4](https://github.com/kldhsh123/FluxScale/tree/040965a432602255351f8f4460be448b2ede4d25), the adaptive source and display scheduler is implemented as follows:

| Responsibility | Source |
|---|---|
| Obtain source time | [DXGI LastPresentTime](https://github.com/kldhsh123/FluxScale/blob/040965a432602255351f8f4460be448b2ede4d25/engine/capture/dxgi.rs#L79-L123) or [WGC SystemRelativeTime](https://github.com/kldhsh123/FluxScale/blob/040965a432602255351f8f4460be448b2ede4d25/engine/capture/wgc.rs#L197-L207). |
| Set output rate | [Target rate selection](https://github.com/kldhsh123/FluxScale/blob/040965a432602255351f8f4460be448b2ede4d25/engine/render/mod.rs#L180-L186) and [interval between accepted inputs](https://github.com/kldhsh123/FluxScale/blob/040965a432602255351f8f4460be448b2ede4d25/engine/render/mod.rs#L869-L875). |
| Plan intermediate times | [PhaseScheduler](https://github.com/kldhsh123/FluxScale/blob/040965a432602255351f8f4460be448b2ede4d25/engine/render/frayxel/mod.rs#L46-L114) carries the time of the next target across source intervals and computes its fraction of the current pair. It can skip a real-frame presentation or switch to equally spaced capped outputs when demand exceeds five generated images. |
| Execute actual interpolation | [D3D12 Frayxel adapter](https://github.com/kldhsh123/FluxScale/blob/040965a432602255351f8f4460be448b2ede4d25/engine/render/frayxel/dx12.rs#L227-L298) passes the planned times and source timestamp to the SDK; the [common adapter](https://github.com/kldhsh123/FluxScale/blob/040965a432602255351f8f4460be448b2ede4d25/engine/render/frayxel/mod.rs#L273-L288) dispatches to D3D11, D3D12 or Vulkan. |
| Deliver the images | [Adaptive render loop](https://github.com/kldhsh123/FluxScale/blob/040965a432602255351f8f4460be448b2ede4d25/engine/render/mod.rs#L937-L985) evaluates validity and lateness, schedules its own waits, and decides when to present generated and real images through [its own queue](https://github.com/kldhsh123/FluxScale/blob/040965a432602255351f8f4460be448b2ede4d25/engine/render/mod.rs#L318-L322). |

FluxScale's software scheduler is a concrete application of nonuniform interpolation. Its own target tells it what phase to generate, and it also controls which image to present. Its schedule is distinct from the physical display timing of an NVIDIA Streamline swapchain.

Two other public examples establish distribution and integration, not the exact phase schedule of their shipped binaries:

- The Frayxel author's [OptiScaler GameFrame v2026.12.25 example](https://github.com/shiquc/Frayxel-Frame-Generation/releases/tag/v2026.12.25) distributes a ZIP containing v0.8.3. The [general GameFrame instructions](https://github.com/shiquc/Frayxel-Frame-Generation/blob/c521d94e5938d9e748e6fac88414f76c2985f93e/docs/integration.md#L219-L237) describe the adapter and recommend full, equally spaced batches for simple hosts. The exact adaptation's scheduler was not found in the public source trees of Frayxel or [OptiScaler d2fd6af9](https://github.com/optiscaler/OptiScaler/tree/d2fd6af9882fe1207a6ebf215c3fc630a380b868). The release itself does not establish whether it uses arbitrary phases.
- [FrameGen Manager Next 80af9429](https://github.com/XiaoQAQ10086/FrameGen-Manager-Next/tree/80af9429ee0f271ced6500cce19fd8fd1ffe473e) is a deployment manager. Its [behavior specification](https://github.com/XiaoQAQ10086/FrameGen-Manager-Next/blob/80af9429ee0f271ced6500cce19fd8fd1ffe473e/docs/behavior/frayxel.md), [package manifest](https://github.com/XiaoQAQ10086/FrameGen-Manager-Next/blob/80af9429ee0f271ced6500cce19fd8fd1ffe473e/packs/frayxel.optiscaler/pack.json), and [Rust service](https://github.com/XiaoQAQ10086/FrameGen-Manager-Next/blob/80af9429ee0f271ced6500cce19fd8fd1ffe473e/rust/crates/fgm-infra/src/frayxel/frayxel_service.rs) deploy OptiScaler with the three Frayxel runtimes and update its configuration, including FXFG. They do not implement the renderer's phase scheduling. The project documents its update from Frayxel 0.7.5 to 0.8.1 on December 24.

## Existing Nexus and Streamline contracts

- [The private provider](../temporal/xefg_streamline_provider.hpp#L28) receives the real requested count and phase ordinal, command list, source/output texture and reset state. The [game-native adapter](../game_native_frayxel.hpp#L318) similarly reads the incoming MultiFrameCount and MultiFrameIndex. Both already associate generation with actual sources. Neither receives the intended output time of each phase.
- [Frayxel's production stream](../temporal/frayxel_stream.hpp#L84) already passes a monotonic source timestamp to the SDK, using the actual source clock where it is available. Its nonempty batches currently use the fixed-spacing record function. The zero-output history updates use the explicit-phase entry point.
- NVIDIA's public [DLSSGOptions](https://github.com/NVIDIA-RTX/Streamline/blob/625db07d4bca5abc67d781c42af7e7fb0761f1b6/include/sl_dlss_g.h#L72-L122) provides fixed count, Dynamic target rate and other mode options. [DLSSGState](https://github.com/NVIDIA-RTX/Streamline/blob/625db07d4bca5abc67d781c42af7e7fb0761f1b6/include/sl_dlss_g.h#L149-L183) supplies aggregate present counts, capabilities and resource-retirement synchronization. The examined public API has no per-generated-image preannounced time or phase list.
- [Reflex reports](https://github.com/NVIDIA-RTX/Streamline/blob/625db07d4bca5abc67d781c42af7e7fb0761f1b6/include/sl_reflex.h#L65-L110) give past marker times; [ReflexSleep](https://github.com/NVIDIA-RTX/Streamline/blob/625db07d4bca5abc67d781c42af7e7fb0761f1b6/include/sl_reflex.h#L158-L166) controls the application-frame start. Neither supplies the next physical output group's targets. The [DLSS-G pacing guide](https://github.com/NVIDIA-RTX/Streamline/blob/625db07d4bca5abc67d781c42af7e7fb0761f1b6/docs/ProgrammingGuideDLSS_G.md#L813-L831) explains why Present-call time differs from actual display time. Its [waitable-object guidance](https://github.com/NVIDIA-RTX/Streamline/blob/625db07d4bca5abc67d781c42af7e7fb0761f1b6/docs/ProgrammingGuideDLSS_G.md#L765-L769) also explains that in the default configuration Streamline owns that object. Another thread waiting on the same object can disrupt pacing.

These contracts support keeping Streamline's current native Dynamic MFG, Reflex and presentation while changing the interpolation model's image content. A new supported per-phase target-time contract would allow a relatively small addition: associate the targets with a real source pair, calculate up to five strictly increasing phase fractions once before the first evaluation, and retain the same output resources, fence and group count. Frayxel advances history once per batch, so authoritative targets arriving individually only after that first record would require a different producer contract; simply recomputing after each callback would advance history incorrectly.

## Verification: replay the production collector

The ordinary build's actual portable PresentMon helper was executed offline against three retained RTX 5090 D game traces. No live ETW capture or game was started for this replay. The helper's upstream lock is PresentMon 2.6.1 ([lock file](../tools/presentmon/upstream.lock.json)), its tested executable size is 391,168 bytes and its SHA-256 is:

**222F7F4FF3BF5377CD0FBD2EEF172DE1827862B919C0A5F9D2853AA76A79C71D**

It has no PE ProductVersion, so the tested executable is identified by its content hash. To replay a compatible trace, use the documented [NPM1 protocol and helper invocation](../tools/presentmon/README.md#capture-and-replay), with the original capture PID. The three ETL identities were verified against their original capture receipts and all replay processes exited successfully.

| Trace | ETL SHA-256 |
|---|---|
| Stray fixed3e | 45EC06E8E8D59D43A3E55F6C0F505BA86988763C77F0C8FC5788A6BD2A8C6DFB |
| Stray cmpfx3 | 21C02475A1E7B1CCD2C83B6D00A795A777633BE2DC7F335FD879BB3EB9216F09 |
| The Witcher 3 w3src02 | 87D0781CD17CE90FCEA10A04F660E84C1CA68FFB9031BF5179F2832340742B3E |

The per-frame join requires token, phase ordinal, count, a unique physical chain and plane, exact DXGI present start QPC and present ID. It does not match pictures just by their reported display time.

| Trace | Exact groups / reference groups | Matched displayed images | H / O images | All-H complete groups | Median absolute H minus corrected time | os_qpc exactly matches original corrected time |
|---|---:|---:|---:|---:|---:|---:|
| Stray fixed3e | 307/307 | 921 | 817 / 104 | 203 | 8.335 ms | 921/921 |
| Stray cmpfx3 | 501/501 | 1503 | 1323 / 180 | 322 | 8.340 ms | 1503/1503 |
| The Witcher 3 w3src02 | 1535/1535 | 5484 | 5171 / 313 | 1224 | 8.341 ms | 5484/5484 |

**H** means a verified hardware refresh/scan timestamp associated with the picture and plane. **O** uses the separate OS/driver/compositor timeline. The helper preserves both when available. As implemented in [main.cpp](../tools/presentmon/main.cpp#L219-L231), H uses the matched whole-refresh FrameQPCTime; the [native scan association](../tools/presentmon/native_scan.hpp#L213-L218) explains the difference between a refresh and the DPC notification time. For O, the collector preserves its OS/driver timing. The output's os_qpc exactly reproduces the independently decoded corrected-time records. It is a second timing basis, not a hardware observation merely because it is associated with a verified displayed image.

The H-versus-corrected offset is commonly close to zero or one 120 Hz refresh, but it is not universally constant within a group. This matters: only an identical offset at all endpoints and phases cancels upon normalization.

| Trace | H offsets within ±1 ms | Offsets +7.5–9.2 ms | Other H offsets | All-H intra-group lag range ≥7.5 ms | Strict adjacent H group lag range ≥7.5 ms | Strict adjacent lag-range median / P95 |
|---|---:|---:|---:|---:|---:|---:|
| Stray fixed3e | 195 | 579 | 43 | 68/203 | 18/103 | .032 / 8.266 ms |
| Stray cmpfx3 | 311 | 926 | 86 | 125/322 | 7/94 | .031 / 8.267 ms |
| The Witcher 3 w3src02 | 608 | 4390 | 173 | 190/1224 | 17/613 | .036 / .303 ms |

The origin of the refresh-period changes has not been resolved. The verification preserves both timings rather than assigning a guessed refresh offset or treating either clock as ground-truth pixel illumination.

### Can past hardware timings predict the next group?

Retrospective normalized positions use the actual H times for the preceding real base, each generated image and the current real base. Only complete, strictly increasing, consecutive H groups on the same physical chain and plane enter this cohort; duplicates or other intervening displayed pictures are excluded. The causal predictor uses the current source Present-marker interval, up to 32 previously completed groups at the same factor (at least 12), and regularized regression with coefficients shrunk toward equal spacing. Training samples must have been completed before the current source cutoff minus the specified 250/500/1000 ms modeled transport delay. Uniform and predicted errors are measured on exactly the same held-out groups. Resulting errors express phase-fraction differences in milliseconds within each measured display interval, not end-to-end latency.

| Window | Reference adjacent groups | Strict H pairs | At least 12 prior groups, 250 ms delay | 250 ms equal → predicted MAE | 500 ms | 1000 ms |
|---|---:|---:|---:|---:|---:|---:|
| Stray fixed3e static 3× | 193 | 67 | 52 | .779→.897 | .839→.951 | .840→.928 |
| Stray cmpfx3 static 3× | 193 | 60 | 45 | .424→.525 | .344→.469 | .377→.502 |
| W3 fixed 2× | 167 | 167 | 144 | .352→.349 | .365→.357 | .393→.381 |
| W3 fixed 3× | 163 | 159 | 137 | .225→.216 | .230→.224 | .245→.234 |
| W3 fixed 4× | 137 | 35 | 22 | 1.401→1.282 | 1.401→1.292 | 1.352→1.211 |
| W3 fixed 5× | 109 | 29 | 16 | .229→.318 | .206→.343 | .214→.357 |
| W3 fixed 6× | 91 | 12 | 0 | — | — | — |
| W3 Dynamic 3× | 38 | 26 | 5 | .277→.422 | — | — |
| W3 Dynamic 4× | 105 | 29 | 17 | 1.046→1.012 | 1.147→1.149 | 1.479→1.452 |

The separate OS-corrected cohort shows more promising, scene-local prediction residuals, including W3 fixed 4/5/6× at 250 ms delay (.311→.130, .306→.129 and .426→.201 ms). Because the production os_qpc reproduced that clock exactly, these residuals can be investigated without developing a new collector. They are not hardware-timing residuals. For strict H, the improvement is modest and inconsistent; fixed 5× and the static Stray windows worsen, while fixed 6× lacks enough strict H training windows. The modeled delays are not measured live transport ages. These findings favor the existing equal-phase provider until prediction demonstrates a material content and physical-delivery benefit.

## A minimal supported production path, if useful

The existing [NPM1 raw protocol](../tools/presentmon/README.md#pipe-protocol-npm1) already carries the output-group token, physical display timestamp and phase/count. The background collector's [per-phase parser](../presentmon_metrics.hpp#L64) retains the data internally; its public Metrics publication currently exposes aggregate metrics and latest complete multiplier, not a group time vector. A complete-group consumer can be added to that same worker with a bounded identity-scoped history, without waiting for ETW from the rendering thread. The private Streamline session already has a real [receipt token](../temporal/xefg_streamline_host.hpp#L678); for a game-owned session, [CurrentPresentFrame](../fg_native_options.hpp#L1639) validates the actual present scope, output, backbuffer, binding and observed frame token. A native NGX backbuffer ID alone is not a verified NVIDIA output marker token.

A candidate predictor would also have to confirm that its live source interval represents the same feature as the replay's actual Present-marker interval. The current [monotonic source clock](../output_framerate.hpp#L390) and [application-source interval](../temporal_window.hpp#L926) are meaningful measurements, but are not automatically identical to that marker interval.

There is also a real cost and age constraint. The [collector's settlement logic](../tools/presentmon/main.cpp#L122-L166) waits on an ETW event watermark; even a resolved receipt has a 250 ms settling interval, and incomplete ones can defer longer. Realtime ETW buffers can flush on a one-second interval, with [bounded explicit flushing](../tools/presentmon/main.cpp#L425-L437) when progress is delayed. The client [worker](../presentmon_client.hpp#L250-L263) checks the pipe every 20 ms and currently publishes aggregate readings every 100 ms. The [monitor request](../monitor_runtime.hpp#L851-L866) owns the collector lease. Keeping it active when the HUD is off has additional ETW and background-process cost, and ETW authorization can be unavailable. A future implementation should measure the actual age of complete groups before consuming them and characterize this optional cost; faster polling alone does not remove evidence-settlement delay.

## Actual SDK pixel replay of the causal estimates

The follow-up selected 64 observed target/prediction pairs, sampling evenly from the matched windows rather than picking only improvements. Where H and O were available for the same native display token, evaluate both clock bases separately using the same controlled PQ content endpoints. W3 fixed 6× has no adequate strict H history, so its six O observations stay explicitly O-only. Each forecast uses only the historical groups whose scans completed at least 1000 ms before the current marker. Source displacements are 12/24/48 pixels per base interval. The actual RTX 5090 D SDK generated both uniform and explicitly predicted phase images for every pair (128 batches) and compared each image against its exact analytic reference at the corresponding observed target time. These are real SDK output pixels in a controlled analytic scene, not future physical scans or captured commercial-game reference images at fractional times. PSNR and MAE use normalized PQ code values on the same interior of the moving-pattern fixture.

Run the isolated test with the saved local schedule:
`pwsh ./tools/test-frayxel-gpu.ps1 -PhaseSchedule tmp/frayxel-quality-native/physical-phase-replay-schedule-h-and-o.txt`.
The schema of the schedule rows is case name, multiplier, controlled displacement in pixels, the ordered observed target phases, then the same number of causal forecast phases. The actual target-vector selection and identity report are in local phase-predictor-replay-selection-h-and-o.json; the GPU log and paired aggregate are phase-predictor-replay/result.log and phase-predictor-replay-summary.json.

| Clock | Source trace and test window | Factor | Matched groups | Timing residual uniform → predicted MAE ms | Pixel PSNR uniform → predicted dB | Δ PSNR dB |
|---|---|---:|---:|---:|---:|---:|
| H | cmpfx3 still | 3× | 6 | 0.059 → 0.232 | 28.279 → 27.687 | -0.592 |
| O | cmpfx3 still | 3× | 6 | 0.089 → 0.053 | 28.160 → 27.945 | -0.215 |
| H | cmpfx3 pan | 3× | 3 | 0.084 → 0.107 | 11.733 → 11.734 | +0.001 |
| O | cmpfx3 pan | 3× | 3 | 0.054 → 0.175 | 11.739 → 11.737 | -0.001 |
| H | fixed3e pan | 3× | 2 | 0.033 → 0.129 | 11.743 → 11.739 | -0.004 |
| O | fixed3e pan | 3× | 2 | 0.033 → 0.016 | 11.741 → 11.741 | +0.000 |
| H | w3src02 fixed-4 | 4× | 6 | 1.095 → 1.051 | 25.721 → 26.111 | +0.391 |
| O | w3src02 fixed-4 | 4× | 6 | 0.180 → 0.125 | 33.549 → 34.160 | +0.611 |
| H | w3src02 fixed-5 | 5× | 6 | 0.211 → 0.377 | 31.301 → 30.435 | -0.867 |
| O | w3src02 fixed-5 | 5× | 6 | 0.203 → 0.217 | 31.343 → 30.666 | -0.677 |
| H | w3src02 dynamic | 4× | 6 | 0.920 → 0.858 | 12.243 → 12.241 | -0.002 |
| O | w3src02 dynamic | 4× | 6 | 0.258 → 0.129 | 12.267 → 12.260 | -0.007 |
| O only | w3src02 fixed-6 | 6× | 6 | 0.409 → 0.169 | 31.306 → 32.855 | +1.549 |

The actual model converts a known intended phase into the desired image (the separate nonuniform 0.15/0.60/0.86 GPU test established that). The estimated phase can help locally: the H basis of W3 fixed 4× improves analytic target PSNR by 0.391 dB and the matching O subset by 0.611 dB; the O-only 6× subset improves by 1.549 dB. But the H W3 fixed 5× and Stray static estimates worsen target PSNR by 0.867 and 0.592 dB, respectively. Fast pan and W3 Dynamic 4× in this controlled displacement show negligible improvement or small regressions, even where the O timing error falls. Smaller retrospective timing residuals do not guarantee useful pixel improvement. No stable H benefit or safe selection condition has been demonstrated.

The supported route remains viable if a future Streamline API supplies precise pre-evaluation target times: pass the whole target array to the existing Frayxel batch without changing presentation, Dynamic MFG or Reflex. A causal estimator using existing NPM1 output groups is technically possible but needs real complete-group timing provenance, validated source-interval matching, reliable H coverage and a nonblocking background group-history publication. The present collector's latency, lease and inconsistent H predictor results make a general product estimator unsuitable today. Do not add a new permanent collector, waits, driver target guessing or a phase option to compensate for these missing facts. A future local benefit must be demonstrated with matched H targets plus a same-condition actual game phase/presentation/PCL comparison. Current product therefore keeps the established equally spaced generation and the Streamline presenter.

## Future Nexus-owned timing (separate research)

A presenter that owns the next display deadline can schedule an output clock
independent of source cadence. For example, converting a steady 50 fps source
to 120 fps requires a 2.4× average output rate; the number of intermediate
targets varies across input pairs and the targets do not generally coincide
with evenly spaced integer-ratio phases. Compute every desired phase from the
actual two source timestamps and the presenter's planned target times, then
deliver each image using the same deadline and frame identity. The phase
scheduler should be independent of the interpolator and preserve generation
budget, ordered delivery, late-frame policy, base-frame precedence and
latency measurements. This offers a meaningful application of explicit
phases for a future Nexus-owned presenter without changing the current
Streamline implementation.

Frayxel already provides a batch of arbitrary phases. NVIDIA's current
[VFG SDK operating modes](https://docs.nvidia.com/maxine/vfx/latest/Filters/VideoFrameGeneration.html#operating-modes)
(Dec 18, 2026) also document explicit interpolation: select
`FrameMultiplier=0`, then set a valid `Timestep` for each invocation.
It generates one result per call and reuses its output buffer, so each image
must be correctly consumed or copied before reuse. The production Nexus
VFG wrapper (`temporal/vfg_generator_dx12.hpp`) currently sets
`FrameMultiplier` and `FrameIndex` for integer-ratio interpolation; this
benchmark did not invoke explicit timestep mode on the locally locked VFG
runtime. Verify that mode and its output timing/quality before a future
interpolator-neutral scheduling integration. A precise clock and actual
presentation authority are required for noninteger-rate scheduling; a
multiplier label alone cannot express the requested times.
