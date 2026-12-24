# Frayxel native D3D12 verification

Run from the NR Nexus source directory after preparing the locked redistributable SDK with `tools/setup-frayxel.ps1`. The isolated executable is built and retired using the existing fixture lifecycle. Its input identity, GPU and output are recorded under the selected project `tmp` directory.

~~~powershell
pwsh ./tools/test-frayxel-gpu.ps1
pwsh ./tools/test-frayxel-gpu.ps1 -Production
pwsh ./tools/test-frayxel-gpu.ps1 -Performance
pwsh ./tools/test-frayxel-gpu.ps1 -UHD
~~~

The SDK tests submit synthetic original frames to a physical NVIDIA D3D12 direct queue. They verify real-frame IDs, output masks, one history update per original frame, factors 2× through 6×, zero-output 1× history recording, arbitrary ordered phase times, reset and subsequent valid outputs. Actual generated GPU images are copied to readback memory. Each interpolated moving-pattern image has to be closer to its continuous ground truth than either source frame.

The production fixture exercises `frayxel::Stream` directly through Begin, its real phase provider Acquire, GPU submission and input fence, End, TrackBase on an actual 1× group and Drain. The receiver copies actual images or the BGRA row-padded buffer returned by the provider. A real game or Streamline physical display receiver is not part of these fixtures.

## Physical hardware evidence

Tested NVIDIA GeForce RTX 5090 D, driver 621.47, Frayxel D3D12 SDK v0.8.1 (SHA-256 is recorded in the project's lock). Board/API capabilities: five output images, arbitrary phases, timing and both HDR encodings.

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
