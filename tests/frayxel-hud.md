# Frayxel HUD and overlay regression

The source-built Frayxel 0.8.3 production SDK retains its original optical-flow and phase scheduler. Its upstream fixed-HUD protection is most effective for stable near-white or saturated ink. Game HUD already baked into the source color has no independent alpha or scene layer, so dark/low-opacity ink and warped copies of HUD can remain. The Nexus compatibility patch expands stationary edge evidence to luminance/chroma gradients at the same position in both endpoints and rejects corresponding displaced donors during composition. It is deliberately not a generic UI detector; moving world-space labels and complex translucent layers without separate game resources can still be difficult.

The Nexus/ReShade GUI itself has a true clean scene and a captured premultiplied FP16 layer. The Frayxel path now interpolates the clean scene and composites the current GUI on every synthesized phase. The original fully composed real frame remains the present source. This does not infer an alpha mask from already-composed game pixels. For native same-format PQ passthrough HDR, the actual HDR output receipt identifies that no color transform occurred and the same-domain layer is valid. Active color transforms have a separate same-frame color/alpha contract.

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

### RTX 5090 D native GPU, driver 621.47, measured 2026-12-25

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

The true same-domain separate UI GPU fixture passed 88 existing generated phases and 12 additional composed phases (three per packed color format) before the later absolute-light transport extension. The protected Stray DX11 Bridge HDR10 comparison above used the source build `3c39841b`, the same locked Frayxel HUD shader, and an actual same-format mode-7 passthrough. The broader common-HDR implementation and actual shader compiler integration at `b026ec3f` compiled both ordinary and DEV; its additional absolute-light PQ/scRGB GPU and transformed-frontend tests are pending. The true game-owned interaction-HUD in Stray was not present in the verified wall scene's inspected captures; its live visual validation and further owner gameplay review remain pending.

For game-owned DLSS-G native evaluation, the source change `93fbd81e` reads the actual independent HUD-less and UIAlpha/UI resources of the same native input group. The exact composition uses original B and H plus actual alpha and the newly generated clean image: `I = B + (1 − alpha) × (G − H)`. NR-edited H is the generation input; original B remains the game's presentation source. Matched full/region snapshots are retained until the evaluator group retires, identical unedited H is shared, and a missing usable alpha takes the baked-HUD processing path. The new WARP native-ordering fixture calls this same snapshot and composition adapter to verify full and compact regional actual pixels, missing alpha, aliased writable targets and the clean/baked history transition. This commit and its fixture have not been built/run yet. A GPU/driver/model upgrade alone is not evidence that a game actually supplies an independent alpha plane.
