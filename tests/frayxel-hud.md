# Frayxel HUD and overlay regression

The source-built Frayxel 0.8.3 SDK retains its original optical-flow and phase scheduler. The baked-HUD correction now distinguishes the scene motion from independently translated near-neutral game prompts using both real color endpoints. A small pair-level confidence and displacement field identifies matching rigid ink; compact matched glyphs use the inferred displacement and actual phase to preserve their shape. Composition rejects displaced copies of that ink before normalizing the remaining original scene donors. Detection does not depend on a game, screen region, glyph identity or a player setting. The previous stationary dim/color/partial-edge correction remains for pixels without stronger pair evidence. Partial and colored moving HUD already baked into the game image can remain difficult because no independent alpha/clean scene is available. When a real separate layer exists, use that layer rather than an inferred mask.
The Nexus/ReShade GUI itself has a true clean scene and a captured premultiplied FP16 layer. The Frayxel path now interpolates the clean scene and composites the current GUI on every synthesized phase. The original fully composed real frame remains the present source. This does not infer an alpha mask from already-composed game pixels. For native same-format PQ passthrough HDR, the actual HDR output receipt identifies that no color transform occurred and the same-domain layer is valid. Active color transforms have a separate same-frame color/alpha contract.

## Baked game HUD: pair-level correction and results

The two user-reported Stray checkpoints are reproduced independently of the plug-in. The actual 4K native game was rendered without an add-on or interpolation, with the original DXGI proxy and saves protected and later hash-restored. The retained original desktop scRGB images represent the native SDR game as mapped by Windows; they were converted identically into packed PQ10 inputs for all generators. This is a native-game source sequence, not a claimed Luma-native HDR scene. The first save shows the moving trashcan interaction key (5 complete 3× groups, 10 withheld phases, approximately 16.23–17.20 ms sample intervals). The second save shows the central left-ALT tutorial (6 groups, 12 phases, 8.00–8.50 ms; consecutive unique native samples). The actual white ink in the latter interval is stable while the background turns. The algorithm itself neither assumes its location nor that all prompts stay fixed.

The previous shader is the already player-tested stationary-edge version of source-built 0.8.3, not a stock SDK baseline. Each candidate and VFG consumes the same actual pair/phase and held-out game frame. Metrics below are normalized PQ code values; lower is better. The key ROI includes the complete visible moving glyph and background inside its annotated box. Central ink uses 15,966 stable true reference pixels; halo and false bright neutral pixels outside the reference ink quantify visible ghost copies. Excess-white error is summed only at false bright neutral locations and normalized by the reference ink size. The unrelated scene excludes the union of all three actual prompt boxes expanded by 100 px. GPU time is the median post-first actual batch measurement, not a presentation delay.

| Native prompt | Metric | Previous Frayxel | Pair correction | NVIDIA VFG |
|---|---|---:|---:|---:|
| Moving interaction key | ROI MAE | .069630 | .030133 | .053760 |
| | Excess white / reference pixel | .013297 | .003640 | .000328 |
| | Halo MAE | .050302 | .044975 | .042273 |
| | Background MAE | .018509 | .018509 | .016707 |
| | GPU median (ms) | 2.692 | 3.019 | 4.502 |
| Central tutorial | Stable ink MAE | .000377 | .000211 | .007449 |
| | Excess white / reference pixel | .094495 | .063062 | .063680 |
| | ROI MAE | .055025 | .050700 | .054634 |
| | Halo MAE | .075688 | .069067 | .072377 |
| | Background MAE | .043589 | .043587 | .051155 |
| | GPU median (ms) | 1.577 | 2.927 | 4.844 |

The actual key ROI error drops 56.7%, with excess-white ghost intensity down 72.6%. The central tutorial's stable ink error drops 44.1% and ghost intensity drops 33.3%. VFG still produces substantially fewer spurious white pixels on the moving key; the new Frayxel preserves the matching shape better on this particular trace. The earlier three-backend live comparison below included XeSS-FG's actual required guides but did not contain either true interaction prompt. It is not a held-out benchmark for those prompts, and a color-only native sequence cannot supply ground-truth XeSS motion/depth. There is no matched true interaction-prompt XeSS score.

### Controlled cross-checks and cost

On the same 1024×512 translucent static-HUD fixture, the previous and pair-correction shader's 3× HUD MAE are .019645→.020277 (SDR) and .012976→.013423 (PQ); adjacent ghost-region MAE .006789→.006077 and .002399→.002325 respectively. At 6× the respective HUD MAE are .041108→.041868 and .024729→.024875. The new deterministic mixed prompt/event fixture includes separate static, moving near-neutral and colored icons, appearance/disappearance and real independently moving detail. SDR fixed-icon ghost MAE .019400→.011148, moving-region MAE .090783→.090558; PQ fixed ghost .006804→.005880, moving-region MAE .024232→.024157. The moving translucent/color average improves little in this fixture. The SDR no-HUD control is pixel-identical; the PQ no-HUD background MAE .001567759→.001566364, PSNR 40.648845→40.650765. A broader non-neutral motion-score experiment adds work while leaving moving-icon SDR MAE approximately .201496→.201277 and PQ .052659→.052661; it is not included. Actual separated UI remains preferable and is not changed by the baked-pair detection.

The final canonical 0.8.3 SDK was independently built from the immutable source lock, SHA-256 `1e4004e1639ef7eac0d5f57229abe2b3ef3d91a7082d716720f23ded4726f9f8`. The real RTX 5090 D identity, fixed/variable multiplier and typed-view/cross-queue fixtures passed. The deliberately demanding steady 4K 6× synthetic batch test (20 samples per profile after 6 warmups) has a real cost, distinct from full display latency:

| Profile | Previous median (ms) | Pair correction median (ms) |
|---|---:|---:|
| Standard | 1.436 | 2.695 |
| Balanced | 1.263 | 2.503 |
| Performance | 1.015 | 2.097 |

The pair detection is performed once for a source pair, and the phase shader only consumes the resulting field. Upstream optical-flow computation, timing and resource handoff remain in place. The final independent SDK was subjectively accepted by the project owner in Stray on 2026-12-25: the HUD looked good during gameplay, with visually little difference from VFG. The installed SDK file was independently hash-verified against the final source-built DLL above. The game had already exited at verification, and its ordinary log had no named Frayxel module or producer record, so the visual result and matching installed binary are recorded separately from GPU model-execution and frame receipts. The owner had already confirmed that the earlier true host monitor layer did not ghost in the game. The two measured prompt captures remain separate held-out source-truth results, not per-prompt subjective scores. Other games and the new native B/H/A or transformed-UI integration remain unverified.

In the same player session, moving character edges during camera turns still shimmered more than VFG. The existing held-out non-HUD quality data are essentially unchanged across unmodified 0.8.3, the previous shader, and the final pair correction: first Stray trace background MAE .018504/.018509/.018509 (VFG .016707); second .043586/.043589/.043587 (VFG .051155). On the same controlled world-edge subset, the previous/final SDR MAE is .005332428/.005332428 and PQ .004816035/.004816196. No measured general moving-background regression was found. Those masks do not isolate the reported character-edge shimmer; there is no dedicated same-condition character-edge temporal score. Frayxel retains its bidirectional color-driven optical flow, motion refinement and warp-based scene composition, where fast or newly exposed object boundaries can remain imperfect. This is consistent with an underlying model-quality limitation rather than a measured HUD regression. Motion-boundary and occlusion improvements are left to upstream optimization; they are outside this HUD update.

## Discrete menu-selection state: Mafia: Definitive Edition

The owner reported that rapid menu selection with NR and Frayxel-FG enabled produced ghosting. NR alone (frame generation disabled) did not. Two bounded foreground 4K source captures, with FG disabled and NR respectively off/on, contain authentic selection changes; their BG/foreground composition is already baked into the image. The capturing display produced scRGB FP16 samples, converted identically into PQ10 for the independent GPU generators. The source swapchain was RGB10A2. The real changes occur in opposite selection directions and at different source cadences; comparisons are therefore within each capture, not a causal numerical subtraction of NR off versus on. Exact source-pair and withheld-image identities are retained with the local receipts.

NR lowers the observed mean luminance of unlettered gold-bar areas (2.13 to 0.71 nits and 3.40 to 0.53 nits at the sampled rows) and changes the available unselected glyph brightness and chroma. However, the former pair protection also treats discrete reciprocal text/selection changes as spatial motion: stationary strokes have changed contrast, and the two distinct selection states are not a continuously moving region. Stock 0.8.3, the older stationary-edge patch and the previous moving-prompt correction all show the same failure. The new pair-level detection measures a mainly flat stationary canvas, reciprocal changes around co-located oriented contours and a spatially concentrated changed region, without a game, fixed screen position, character color or NR setting. In a confirmed discrete region it emits the nearer real state at each generated phase (current state at the exact midpoint) and rejects displaced scene donors; normal interpolation is retained outside that region. Exact event onset between two real frames is unknown, and a nearer-state selection cannot recover its unknown true timing at every phase. The detector is deliberately conservative, including menus with actual motion, diffuse scene changes or contrast-polarity inversion outside its currently verified cases.

Actual RTX 5090 D GPU output, Standard 2×, held-out actual selection transition:

| Capture | Changed-pixel MAE: previous → state correction | Region MAE: previous → state correction | Excess pixels over reference (+0.04 PQ code): previous → state correction |
|---|---:|---:|---:|
| NR off | .108284 → .000175 | .050823 → .000087 | 67,229 → 0 |
| NR on | .077293 → .001825 | .036816 → .000941 | 108,432 → 107 |

Changed pixels are defined by a >0.05 maximum-channel endpoint change within the same menu ROI. Error is in normalized PQ code values. In these two exact midpoint references the current selected state is present in the withheld real image. NVIDIA VFG retained the previous state coherently, avoiding malformed intermediate glyphs but delayed by one generated sample relative to the withheld event. The new correction produces the observed current state with intact text. Background error outside the selected region remains zero in both traces.

The independently source-built trial DLL SHA-256 is `a274f687efd434ff8ee392f20b6fc46b0be3a655f949428f0a4930846370b153`. Both previous real Stray prompt sequences (22 phases) and all eight prior controlled HUD/non-HUD cases at 3×/6× have byte-identical complete predictions versus the earlier SDK. The existing real-GPU tests for fixed/variable multiplier batches, typed/legacy color views and cross-queue retirement, and a 4K 6× sequence also passed. The source lock reproduces exactly the four source files used for this standalone candidate; validation of a fresh canonical build and the owner's latest visual Mafia result remain separate pending steps. No combined development package or other backend is part of this test. The same steady 4K 6× isolated GPU fixture (20 samples after warmup) measured previous → state correction medians Standard 2.695 → 2.689 ms, Balanced 2.503 → 2.491 ms, Performance 2.097 → 2.336 ms. The separate test windows contain normal timing variability; the last profile showed a 0.239 ms increase. These are SDK batch GPU intervals, not end-display latency. The reusable [discrete-state fixture and controls](fg-quality.md) retain exact source images and validated phase order.

### Community methods reviewed

- Frayxel 0.8.3: built-in near-neutral/saturated fixed-HUD mask and phase composition work from the two color endpoints. A real separate HUD/alpha plane, when provided by the source, has a stronger contract than any baked-color classifier.
- Veyra (`41c34fad`): `HudLockMask`, `HudProtectDetect`, `HudLockVfgCompose`, and `HudProtectRepair` use explicit spatial confidence and stabilization/repair around HUD-like pixels. Its source was examined as a method reference, not copied (GPL-3.0).
- OFXR-Bridge (`4fdc5ffe`): D3D12 synthesis includes temporal age, contour and motion evidence in its own frame-generation shader; it illustrates why screen-space history alone is insufficient to identify all moving UI (GPL-3.0 reference).
- FluxScale (`040965a4`): its vendored FlyHigh `anchor_edges.wgsl`, `anchor_spread`, `anchor_raise` and `anchor_hold` use pair age, local signed correlations, crossing-motion evidence and neighbor confidence/hold. Static-history evidence helps distinguish a stationary HUD from passing world edges; this is method research, not copied source. The current Frayxel implementation uses its own pair-wise compact shape evidence and donor weighting; it does not depend on these projects or their models.

## Objective fixture

The standard model fixture `tools/fg_quality_hud.py` produces a known panning scene, a screen-fixed translucent HUD with thin strokes, dim and colored ink, hard and antialiased boundaries and independently moving world detail. It stores the appropriate source layout and exact uniformly spaced reference times; every Nth frame is a real model endpoint and the other N−1 frames are withheld for comparison. For RGB10A2 the same physical scene, HUD alpha composite and white reference are encoded in PQ. The scorer uses exact source timestamps and prediction manifest order, then reports code-domain MAE separately in the annotated HUD, the adjacent outline, the expected displaced HUD region and unrelated moving background. Comparisons use identical frames and multiplier and the actual GPU image-producing fixture. The no-HUD case uses exactly the same source generator with alpha zero; compare output hashes to detect collateral change. The model timings are diagnostic GPU/wall intervals, not end-display latency.

```powershell
$task = (New-Item -ItemType Directory tmp/fg-hud-regression).FullName
$env:TEMP = $env:TMP = $env:TMPDIR = $task
$env:PYTHONDONTWRITEBYTECODE = '1'
$py = (Resolve-Path .local/game-compare-venv/Scripts/python.exe).Path
& $py -B tools/fg_quality_hud.py create --out tmp/fg-quality/hud-sdr --layout RGBA8
& $py -B tools/fg_quality_hud.py create --out tmp/fg-quality/hud-pq --layout RGB10A2
& $py -B tools/fg_quality_hud.py create --out tmp/fg-quality/hud-control --layout RGBA8 --control
# Use the same real GPU fixture, source and factor with each verified SDK path.
# $fixture, $runtime, $vfg point to the existing pinned quality fixture and actual runtime files.
& $fixture tmp/fg-quality/hud-sdr/frames.raw tmp/fg-quality/hud-standard-3x 1024 512 RGBA8 3 fx0 $runtime $vfg
& $py -B tools/fg_quality_hud.py score --source tmp/fg-quality/hud-sdr --case tmp/fg-quality/hud-standard-3x --factor 3
& $py -B tools/fg_quality_hud_metrics.py --source tmp/fg-quality/hud-sdr --case tmp/fg-quality/hud-standard-3x --factor 3
& $py -B tests/test_fg_quality_hud_metrics.py
```

### Historical stationary-edge shader: RTX 5090 D native GPU, driver 621.47, measured 2026-12-25

| 3× profile | SDR original → current HUD MAE | SDR change | PQ original → current HUD MAE | PQ change |
|---|---:|---:|---:|---:|
| Standard | 0.029662 → 0.019645 | −33.8% | 0.014337 → 0.012976 | −9.5% |
| Balanced | 0.029683 → 0.019626 | −33.9% | 0.014337 → 0.012976 | −9.5% |
| Performance | 0.036493 → 0.020841 | −42.9% | 0.016545 → 0.014846 | −10.3% |

The Standard 3× SDR displaced-region MAE falls from 0.007218 to 0.006789 and the unrelated background MAE is unchanged (0.00473273). The separate no-HUD control has identical complete output SHA-256 at 3× and 6× on the original and current shader. At 6× Standard, SDR HUD MAE 0.053415 → 0.041108, PQ 0.025751 → 0.024729. The much larger 6× displaced-region error does not improve in those fast-panning cases; the fix targets fixed HUD ink, not the underlying optical-flow limit. VFG on the same 3× artificial fixture gives SDR HUD/ghost MAE 0.020173/0.075668, PQ 0.007695/0.011665, illustrating that the tradeoffs are scene- and encoding-dependent rather than a universal ranking.

Previously captured actual contiguous 4K gameplay references were held out at the same-time intermediate phases with no visible HUD; the current Standard 3× GPU producer practically preserves global quality: HDR PSNR 24.866510 → 24.866486, SSIM 0.673263 → 0.673254, LPIPS 0.312167 → 0.312171; SDR PSNR 25.155191 → 25.151658, SSIM 0.810097 → 0.809947, LPIPS 0.021549 → 0.021551. These are background controls, not evidence about game-owned HUD.

Measured steady 4K 6× SDK batch GPU timing (20 samples after warmup, actual model execution, excludes separate overlay compose and display): Standard 1.004 → 1.437ms, Balanced 0.842 → 1.263ms, Performance 0.580 → 1.015ms. The extra HUD protection costs approximately 0.42–0.44ms in that deliberately demanding setting. An experimental cheaper direction-only gradient test did not retain enough HUD improvement and was removed. The SDK and lock identify both original upstream revision and local shader patch.

The production separate-layer fixture `tools/test-frayxel-gpu.ps1 -Production` exercises the same actual GPU composer with RGBA8/BGRA8/HDR10 PQ/scRGB. Three generated phases per format are verified against independently produced clean images and true alpha samples 0, 0.375 and 1; the complete final real frame stays identical. The SDK integration regression also verifies its existing 88 generated phases. See [the native GPU integration guide](frayxel-gpu.md).

### Translucent ink and moving world edges

Subsetting the same retained 3× Standard GPU fixture (not another model run) separates 5,540 real partially covered pixels, `0.10 < alpha < 0.85`, and more strongly covered ink (`alpha ≥ 0.85`). The temporal-change MAE is `|(I₂−I₁)−(GT₂−GT₁)|` on the partial pixels whose reference motion exceeds 0.003 code values. Full opacity is not inferred from a flat color. The same moving-world edge mask excludes the complete possible HUD displacement area and selects actual reference horizontal gradients exceeding 0.03.

| Encoding | Partial HUD MAE original → current / VFG | Strongly covered HUD MAE original → current / VFG | Reference / original / current / VFG partial-pixel motion | Moving-world edge MAE original/current |
|---|---:|---:|---:|---:|
| SDR | .030974 → .032624 / .036486 | .028599 → .010584 / .008207 | .060720 / .057752 / .053030 / .045113 | .005332428 / .005332428 |
| PQ | .012050 → .011788 / .011811 | .015923 → .013820 / .004672 | .025932 / .026182 / .025425 / .020337 | .004816035 / .004816035 |

The current SDK preserves 87.3% (SDR) and 98.0% (PQ) of the actual partial-pixel color changes. SDR partial ink has a measurable accuracy cost: temporal-change MAE .031205 → .034868, whereas PQ changes .009964 → .009994. Overall HUD MAE reductions are primarily from protecting stronger stationary edges; an unknown alpha composite cannot be separated exactly. Actual independent host UI is composited from the real premultiplied layer instead, maintaining the correct changing clean scene rather than using a previous blended pixel.

### Protected Stray, native HDR10 PQ, DX11 Bridge, 4K fixed 3×

All three actual backends were tested with the same wall checkpoint, one NR Pass, identical display/NR settings, monitor position and bounded camera input. Color-only producers did not require estimated motion/depth; XeSS-FG retained its required guides. Each turn window had all actual physical 3× frame groups associated with successful model execution; the per-window phase readback was 4/4 for each model. Only Frayxel additionally reported actual separated host UI (28/28 traced complete groups). The scene did not show a separate game's interaction hint in the inspected screenshots, so the center ROI and its second motion window are not reported as game-HUD quality.

| Algorithm | Monitor pan groups / FPS / DFT P95 ms | Continuing pan groups / FPS / DFT P95 ms | Monitor status endpoint MAE / adjacent envelope proxy |
|---|---:|---:|---:|
| Frayxel | 6 / 114.63 / 12.19 | 22 / 116.12 / 8.96 | .002113 / .005176 |
| VFG | 6 / 114.32 / 11.66 | 22 / 115.99 / 9.09 | .001590 / .000130 |
| XeSS-FG | 6 / 112.68 / 12.66 | 22 / 115.72 / 9.67 | .001408 / .000168 |

The monitor proxy evaluates stable status-glyph pixels within a fixed ROI of actual base and generated GPU textures. Endpoint envelope deviation measures overshoot immediately adjacent to the chosen pixels; the moving background, different runtime phase positions and dynamic scene details are not held-out reference images. These proxy values are not a ranking of true display ghosting; the fixed-sequence analytic fixture provides objective temporal accuracy. Samples are short, and the PCL windows contain only one to three input markers, so they are not an independent latency-performance benchmark. Frayxel’s measured SDK generation average in the two windows was approximately 0.971/1.042 ms. All original game files and saves were restored, game and collectors stopped.

## Integration and validation status

The true same-domain separate UI GPU fixture passed 88 existing generated phases and 12 additional composed phases (three per packed color format) before the later absolute-light transport extension. The protected Stray DX11 Bridge HDR10 comparison above used the source build `3c39841b`, the same locked Frayxel HUD shader, and an actual same-format mode-7 passthrough. The broader common-HDR implementation and actual shader compiler integration at `b026ec3f` compiled both ordinary and DEV; its additional absolute-light PQ/scRGB GPU and transformed-frontend tests are pending. The wall scene did not show the game-owned interaction HUD. The two real reference sequences and final independent SDK results above cover the reported prompts; the owner’s final Stray HUD visual test was positive. The later complete integration candidate, including the transformed-UI and native B/H/A paths, remains unbuilt/unverified.

For game-owned DLSS-G native evaluation, the source change `93fbd81e` reads the actual independent HUD-less and UIAlpha/UI resources of the same native input group. The exact composition uses original B and H plus actual alpha and the newly generated clean image: `I = B + (1 − alpha) × (G − H)`. NR-edited H is the generation input; original B remains the game's presentation source. Matched full/region snapshots are retained until the evaluator group retires, identical unedited H is shared, and a missing usable alpha takes the baked-HUD processing path. The new WARP native-ordering fixture calls this same snapshot and composition adapter to verify full and compact regional actual pixels, missing alpha, aliased writable targets and the clean/baked history transition. This commit and its fixture have not been built/run yet. The native B/H/A composition currently admits RGBA8, RGB10A2 and RGBA16F textures with a compatible actual layer and UAV output; BGRA8 continues to use baked-HUD interpolation in this native path. The BGRA producer packs generated RGBA pixels into a row-padded buffer because portable BGRA8 typed UAV stores are unavailable. This buffer is copied to the native output through a placed footprint, while the new native B/H/A composer consumes a texture and writes a typed texture UAV. Applying the B/H/A method to BGRA8 requires composing on the RGBA image before packing or teaching the pack shader the exact B/H/A residual, including format and transfer-domain handling and full/regional resource ownership. Merely admitting the format cannot make that composition succeed. Existing independent host GUI composition within `BgraPacker` remains unchanged. The native B/H/A path's phase output deliberately composites the current real layer at its recorded position; it does not synthesize motion of an independently moving game UI between its previous/current samples. These are known scope limits of the new native path, and its live integration remains unverified. A GPU/driver/model upgrade alone is not evidence that a game actually supplies an independent alpha plane.
