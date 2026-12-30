# Third-party notices

## Scene Feed

| Project and pinned source | Copyright and license | Files and adaptations |
| --- | --- | --- |
| [MFG Unlocker v1.8.2](https://github.com/dashdogy/MFG-Unlocker/tree/1f02ce2b23b32855deae0174b1b5995e3531b483) | Copyright (c) 2026 Michael Robles. [MIT](third_party/mfg-unlocker/LICENSE). | [File inventory and original hashes](third_party/mfg-unlocker/upstream.lock.json). Scene graph, engine recognition, live policies, shader code, corresponding CPU tests and Census Analyzer. The import localizes includes, extracts the filesystem layout checks in `discovery.cpp` into `discovery_layout.inl`, and includes the D3D12 binding parser and Vulkan game input reader. `d3d12_bindings.h` uses the shader target for SM 5.1 RDEF record widths. `game_inputs_abi.h` uses the [XeSS SDK](https://github.com/intel/xess/blob/main/inc/xess/xess.h) jittered motion flag (bit 7). The D3D12 binding and game input test sources are unchanged. The [layer probe](third_party/mfg-unlocker/source/native/scene_feed/layer_probe.h) exposes a small additional `Quiet` entry point for the existing completion and quiet-frame policy when the current color is available. It exposes the frame number of a completed moving, spatially stable comparison for layer discovery. Confirmed stationary masks retain the same-frame GPU veto without another statistics readback. The original `Same` path is unchanged. The unchanged `frame_snapshot.h` records the D3D12 depth copy and restores resource states in `temporal/scene_depth_dx12.hpp`. Nexus binds the graph to ReShade events and adapts indirect command observation, dependency filtering (`State::CollectReads`) and display evidence from `live_d3d11.cpp` in `temporal/scene_feed_dx11.hpp` and `temporal/scene_graph_dx11.hpp`, adapts D3D11 motion verification from `live_compose.cpp` in `temporal/scene_audit_dx11.hpp` and `shaders/scene_audit_*.hlsl`, adapts camera and jitter observation from `live_d3d11.cpp` using `live_policy.h` in `temporal/scene_camera_dx11.hpp`, and supplies captured inputs to the upstream analyzer. The DX11 depth path in `temporal/scene_depth_dx11.hpp` and `temporal/scene_graph_dx11.hpp` adapts `State::CopyDepth`, `State::CloseStats` and `ComparesDepth` from `live_d3d11.cpp` and reuses the depth selection and segment policies in `live_policy.h`. The engine layout reader in `temporal/scene_engine.hpp` adapts `discovery.cpp`. Family-specific motion decoding in `temporal/scene_family_dx11.hpp` and `temporal/scene_audit_dx11.hpp` uses the upstream motion policies. The DX12 scene depth path in `temporal/scene_depth_mrt_dx12.hpp` and `temporal/standalone_camera_events.hpp` adapts pipeline, attachment and view checks from `live_d3d12.cpp` and calls `d3d12_bindings.h`. `temporal/scene_depth_dx12.hpp` uses `live_policy.h` and `census_policy.h` for plane views and sample decoding and adapts the plane-zero footprint query from `census_d3d12.cpp`. |
| [VisageDLSS v1.0.0](https://github.com/GreatDanish1026/VisageDLSS/tree/74979dfe60e0181c54533af5ff387b972a49a765) | Copyright (c) 2026 GreatDanish. [MIT](third_party/visage-dlss/LICENSE). | DXBC declarations and TAA register layout from `src/dxbc.hpp` and `src/main.cpp`, adapted in `temporal/scene_inputs_dx11.hpp`. View, resource and jitter checks from `src/upscaler11.cpp` adapted in `temporal/scene_ue4_layout_dx11.hpp` with per-pass bounds and display history validation. |
| [StrayDLSS v1.2.1](https://github.com/GreatDanish1026/StrayDLSS/tree/74ab9ac12973f5182c1809b86be742c97be33c8e) | Copyright (c) 2026 Scott Dinwiddie. [MIT](third_party/stray-dlss/LICENSE). | View register, resource and jitter conventions from `src/upscaler11.cpp` adapted in `temporal/scene_ue4_layout_dx11.hpp` for the current shader and bound constant-buffer range. |

The same [source lock](third_party/mfg-unlocker/upstream.lock.json) covers the engine adapters for Unity, Unreal Engine, Creation, Dunia, Respawn and FromSoftware. The upstream C++ implementation files use local include paths. The Unity URP build script and managed source, including the compile-time contracts, and the corresponding engine and URP tests retain their original contents. These files are covered by the MFG Unlocker MIT license above.

The [scene graph](third_party/mfg-unlocker/source/native/scene_feed/scene_graph.h) adds a `Discovery::Finish` overload so the [DX11 tracker](temporal/scene_graph_dx11.hpp) can reuse the result of tracing a displayed frame when several passes share the same history.

The [directed trace patch](tools/scene-feed/scene-graph.patch) carries optional read and output indices on the same graph, including passes with only one known field. The [motion channel patch](tools/scene-feed/motion-channels.patch) selects XY or YZ when loading packed velocity for the existing composition and audit kernels. Both changes retain the upstream MIT terms and are replayed by the [import tool](tools/scene-feed/vendor.py).

The [engine controller](temporal/scene_engine_runtime.cpp) adapts the per-engine requests, game-scale detection, camera refresh and resolution recovery in [live.cpp](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live.cpp) to the Nexus output and SR delivery records. The [build adapter](cmake/nexus-scene-engines.cmake) uses MFG Unlocker's managed.cmake layout to generate the Unity URP payload.

The [DX11 camera write-back](sr/scene_dx11.hpp) adapts `SceneDoneLocked` and `RedirectReads` from MFG Unlocker's [live.cpp and live_d3d11.cpp](https://github.com/dashdogy/MFG-Unlocker/tree/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed) to the Nexus SR scratch targets and Unity's own stretch draw. The [Unity overlay adapter](sr/scene_unity_ui_dx11.hpp) reuses the [camera, depth and viewport redirection rules](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d11.cpp#L2943-L3344). Nexus uses private render targets for the scaled draw and preserves the original low-resolution target for game readers.

The [Unity scene-event snapshot](temporal/scene_unity_dx11.hpp) adapts LastColourTarget and CloseStats from live_d3d11.cpp and Chain::SceneEvent from live_bridge.cpp. The [Dunia reader](temporal/scene_dunia_dx11.hpp) adapts CopySquares, WatchVertical and ReadVertical from [live_d3d11.cpp](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d11.cpp). The same source supplies NoteTemporalVectors and the deferred stretch logic for the [DX11 temporal pass](sr/scene_dx11.hpp). Nexus retains the source viewport, existing delivery slots, and game draw on an uncommitted edit.

The Scene Feed import also includes the [MFG Unlocker composer](third_party/mfg-unlocker/source/native/scene_feed/live_compose.cpp), its public declarations, the movers and layer probes, the movers and layer shaders and the [FXC build driver](third_party/mfg-unlocker/source/native/scene_feed/shaders/build_shaders.py). The [Nexus adapter](temporal/scene_composer_dx12.cpp) creates a composer for each guide stream and supplies the system module, logging and generated shader interfaces. The [composition test](tests/scene_composition_dx12_tests.cpp) adapts moving images, scrolling bands and sparse Unreal vectors from the upstream live_compose_warp_test.cpp. `DepthReadable` also accepts the R16_FLOAT depth plane that Carrier already normalizes. The [staging tool](tools/scene-feed/vendor.py) reproduces the change from the pinned source.

The [composition schedule](temporal/scene_composer_dx12.cpp) adapts [camera and lens trust](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live.cpp#L3132-L3235), [depth contents, missing-depth recovery, motion handover and fill selection](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live.cpp#L3577-L3753). Each stream uses the upstream Settings defaults and the reports returned by its own composer. The source adapter distinguishes observed targets from direct SDK inputs. The tests adapt the stationary figure and moving patch comparison in [MisfitIs](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/tests/scene_feed/live_compose_warp_test.cpp#L1024-L1068). The DX11 [motion decoder](shaders/scene_audit_decode.cs_5_0.hlsl) uses the GameCameraCS and Predict equations for explicitly empty texels.

The [DX12](temporal/scene_fsr2_observe_dx12.hpp) and [Vulkan](temporal/vk_window.hpp) lens adapters use the camera handoff from [live_d3d12.cpp](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d12.cpp#L2749-L2823) and [HandCamera](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/vulkan_front.cpp#L482-L496). The [camera observer](temporal/standalone_camera_source.hpp) keeps rotation-only measurements distinct from a complete world transform. Unity projection and game focal length reach the composer separately.

The [SR output adapter](temporal/scene_sr_layers.hpp) and [Present resolver](temporal/native_dlaa_present_dx12.hpp) reuse the original `EnlargeVS`, `InterfacePS` and `EnlargePS` layer shaders and adapt MFG Unlocker's [Restore and Enlarge paths](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live.cpp#L3940-L4054) to Nexus output formats, crops and guide lifetimes. The [detector](temporal/scene_layers_dx12.hpp) shares the upstream `layer_probe.h` quiet-frame policy and optional stationary interface test. An optional trace in `layer_probe.h` exposes the four counters already read by the detector after GPU completion. It leaves the upstream comparison and thresholds unchanged.

The [Unity scale reader](temporal/scene_unity_dx11.hpp) and [DX11 output adapter](sr/scene_dx11.hpp) adapt UrpBlit, PlainPixelTarget and [ScaleBinding](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d11.cpp#L9095-L9245), [OnScaleDraw11](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live.cpp#L4970-L4986) and [Bridge scene events](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_bridge.cpp#L1483-L1509). The [DX11 UI mirror](sr/scene_unity_ui_dx11.hpp) and the same Unity reader reuse [ScreenTexture, SizedTexture and RedirectReads](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d11.cpp#L2837-L2942) to identify a separate low-resolution screen by the game's display draw. Nexus keeps the original camera and screen intact, mirrors the game transfer and UI into private display-size attachments, and restores the draw bindings. Screen requests use the existing Carrier session or an explicitly selected same-process D3D11 independent output. The [D3D11 frontend](temporal/dx11_frontend.hpp) reuses the hidden game-chain contract and logical size notification from [MFG Unlocker live_bridge.cpp](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_bridge.cpp#L1054-L1074), preserving the real sRGB swapchain format and both render-target views. The Unity controller additionally reads the actual Screen extent during its existing main-thread callbacks to preserve a game-rounded source size and restore the prior setting.

The [D3D12 frame observer](temporal/standalone_camera_source.hpp) and [Bridge source](bridge/depth_source_dx12.hpp) adapt the velocity picker, readable views, update and feedback loop of MFG Unlocker's [live_d3d12.cpp](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d12.cpp) to the Nexus queue and resource tracking. Same-frame runner-up fields share the existing source fence. The [DX11 deferred reader](temporal/scene_graph_dx11.hpp) preserves selected velocity surfaces before an overwrite, using the same live policies and deferred recording budget as depth.

The [Scene Feed compositor](temporal/scene_composer_dx12.cpp) adapts the lens sampling, fitted projection and pose update in MFG Unlocker's [SetConstants](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/seat_dlssg.cpp#L1771-L1855). It uses the upstream camera math and live policies with Nexus depth conventions and passes the estimates to the existing frame generation adapters.

The [fine search and subpixel refinement](shaders/scene_flow_refine.hlsli) and [build-time call site](tools/scene-feed/build_live_shaders.py) adapt [MFG Unlock 2.1.1](https://github.com/mavismmg/MFGAdaUnlock-RenoDx/blob/069406c58848c7e30b2ed96481260f4c5c33ec2c/src/addons/mfgunlock/scene_feed/vendor/scene_feed/shaders/compose.hlsl#L985-L1097), Copyright (c) 2026 ImDreamt, [MIT](third_party/reno-mfg-unlock/LICENSE), based on MFG Unlocker under the license above. The build applies the jitter-aware refinement to the pinned shader in a temporary directory.

The [DX11](temporal/scene_layers_dx11.hpp) and [DX12](temporal/scene_layers_dx12.hpp) HUD-less producers use the upstream layer policies, probe and shaders. The [render-state classification and snapshot sequence](https://github.com/dashdogy/MFG-Unlocker/tree/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed) are adapted to the existing PreEffects and FG queues. The [layer tests](tests/scene_layers_dx12_tests.cpp) exercise the native pixel formats and layer filter. The [native FG color shader](shaders/native_fg_color.cs_5_1.hlsl) adapts the [overlay comparison](third_party/mfg-unlocker/source/native/scene_feed/shaders/layers.hlsl) to keep the original scene behind UI when NR edits the complete frame.

The [DX11 layer replay](temporal/scene_layer_replay_dx11.hpp) adapts `OffscreenDraw`, `ReplayBegin` and `ReplayEnd` in [MFG Unlocker live_d3d11.cpp](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d11.cpp#L2011-L2194). The [DX11 output observer](temporal/scene_layer_policy_dx11.hpp) also supports the [RenoDX swapchain proxy](https://github.com/clshortfuse/renodx/blob/374d07bf0e2fcef112ed1dfee98541bcf16487dd/src/utils/draw.hpp) at the end of its display pass. It uses the bound display shader and its actual input view for a private render target.

The [DX11 offscreen observer](temporal/scene_layer_offscreen_dx11.hpp) adapts [PictureRead](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d11.cpp#L9034-L9093), `OutputFinished` and `OutputCopied`. The native and Bridge paths share the upstream `Offscreen` rules, Nexus shader metadata and ReShade draw and copy events. The private replay runs before the application's original draw, preserving the displayed image. The [DX11 multi-input replay](temporal/scene_layer_replay_dx11.hpp) also adapts the MIT-licensed D3D12 functions `ApartDraw`, `JoinedFrom` and `DrawApart` from MFG Unlocker (linked below). It reuses [the original scoring policy](third_party/mfg-unlocker/source/native/scene_feed/layer_policy.h), replaces the identified UI views with a privately cleared texture and restores the D3D11 bindings before the game draws. The [legacy source adapter](bridge/scene_legacy_layers.hpp) applies the same rules to D3D9, D3D10 and OpenGL. It uses [API-specific bindings](bridge/scene_legacy_layer_replay.hpp) to preserve each game's final color processing.

The [DX12 offscreen tracker](temporal/scene_layer_tracking_dx12.hpp) adapts [OffscreenDraw](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d12.cpp#L2953-L3063), [JoinedFrom](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d12.cpp#L4485-L4545) and [LastCopyLocked](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d12.cpp#L3743-L3810) using the existing Nexus descriptor tracking and submission order. The [DX12 private draw](temporal/scene_offscreen_layer_dx12.hpp) adapts [DrawApart and RedrawLast](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d12.cpp#L4748-L4910) for ReShade's pre-draw callback. The [independent DX12 Bridge](bridge/scene_layers_dx12.hpp) shares the [source observer](temporal/scene_layer_observer_dx12.hpp) and passes the clean snapshot through the existing shared handle. The [pixel tests](tests/scene_offscreen_layer_dx12_tests.hpp) and [Bridge tests](tests/scene_bridge_layer_dx12_tests.hpp) cover the separated layer, original draw, snapshot delivery and resource restoration.

The [DX11](temporal/scene_audit_dx11.hpp) and [DX12](bridge/scene_audit_dx12.hpp) motion audits adapt the same-frame alternatives, selection feedback and mover checks of MFG Unlocker's [live loop](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live.cpp). They share the upstream resource verdicts and mover strategies. Nexus keeps sparse fields with their pixel coverage, uses its own GPU completion signals and returns selection feedback through existing source slots.

The [DX11 depth and motion path](temporal/scene_graph_dx11.hpp) adapts the pre-clear snapshots, array-slice selection, independent velocity history and camera tracking in [live_d3d11.cpp](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d11.cpp). The projection and coverage calculations in [scene_depth_camera.hlsli](shaders/scene_depth_camera.hlsli) follow the upstream composition shader. The [shared depth convention](temporal/scene_depth_direction.hpp) uses the upstream DepthDirection policy before converting to Nexus reverse Z.

Bridge uses the MFG Unlocker [constant buffer cache](third_party/mfg-unlocker/source/native/scene_feed/constant_copies.h) and [live policies](third_party/mfg-unlocker/source/native/scene_feed/live_policy.h) from the revision above. [Vertex constant selection](bridge/scene_camera_vs.hpp) adapts the draw and camera selection in [live_d3d11.cpp](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d11.cpp#L6168-L6240) for the Bridge depth producer. It uses observable CPU uploads and invalidates cached values on write maps. The [DX11 camera reader](bridge/scene_camera_look11.hpp) adapts [LookAtConstants](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d11.cpp#L7393-L7439) and [ReadLooks](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d11.cpp#L7055-L7097) to learn the binding from deferred GPU copies. Only the selected draw's current constants travel with its depth. [Carrier reprojection](bridge/scene_reprojection.hpp) uses the upstream camera transform and depth conversion. Nexus handles cross-process frame ownership, guide recording and GPU synchronization. The [shader layout](third_party/mfg-unlocker/source/native/scene_feed/shaders/compose_layout.hlsli) allows a compile-time override of `AUDIT_BLOCK` while retaining the upstream default of 8. The [Nexus audit entry](shaders/scene_audit_motion.cs_5_0.hlsl) assigns one sample per thread for DX11 and Carrier. The [Carrier motion audit](bridge/scene_audit_dx12.hpp) reuses the upstream motion hypotheses, verdicts and [luminance and reprojection shaders](third_party/mfg-unlocker/source/native/scene_feed/shaders/compose.hlsl). Its sampling schedule and D3D12 readback adapt [live.cpp](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live.cpp#L3726-L3736) and [live_compose.cpp](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_compose.cpp#L1757-L1792) to the Carrier queue and source slots.

The Census adapter extends the locked MIT `census_policy.h` and `analyze_scenefeed_census.py` to read the shader-visible RG channels of `R16G16B16A16_UNORM` secondary geometry targets. Existing two-channel and RGBA16F candidates retain priority and the same dump budget; the analyzer keeps its original direction/bias and photometric tests. The original and adapted hashes and reproducible import are recorded in the source lock and `tools/scene-feed/vendor.py`. This diagnostic change does not grant a runtime motion source.

The [shared temporal sampler](temporal/scene_taa_sampling.hpp) adapts the jitter prediction, verification and recovery code in MFG Unlocker's [live_d3d12.cpp](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d12.cpp) for DX12 and Bridge. Bridge's [legacy graph](bridge/scene_legacy_graph.hpp), [event adapter](bridge/scene_legacy_events.hpp), [camera reader](bridge/scene_legacy_camera.hpp) and vertex constant reader adapt the draw, mapped-write and pre-overwrite capture logic of the same revision's [live_d3d11.cpp](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d11.cpp) to ReShade events. They use the upstream scene graph, depth picker, constant cache, live and layer policies. The [source sampling controls](bridge/scene_legacy_controls.hpp) adapt the jitter and material sampling decisions in `live.cpp` and `live_d3d11.cpp`, using `mip_bias_policy.h` and `census_policy.h` for sampler and pass classification. Nexus handles the API-specific storage, viewports, synchronization and cross-process delivery.

Bridge [DX12 camera selection](temporal/standalone_camera_source.hpp) adapts root-constant sampling and
candidate selection from [live_d3d12.cpp](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d12.cpp#L2379-L2654).
The [DX12 depth producer](bridge/depth_source_dx12.hpp) collects graphics root writes during the watched depth
interval. Nexus retains the most-used payload per signature and parameter in each submitted depth segment and
uses the upstream camera and jitter policies in `live_policy.h`.

The same [DX12 observer](temporal/standalone_camera_source.hpp) adapts MFG Unlocker's
[velocity render target selection](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d12.cpp#L463-L526)
and [draw observation](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d12.cpp#L1908-L1936).
Nexus tracks the render area and resource state in submission order. The [Bridge producer](bridge/depth_source_dx12.hpp)
offers raw RG16F, RG32F and RGBA16 SNORM candidates for the Carrier color audit.

The [DX11 temporal writer](sr/scene_taa_dx11.hpp), [graph](temporal/scene_graph_dx11.hpp) and [SR handoff](sr/scene_dx11.hpp)
adapt MFG Unlocker's [NoteTemporalVectors](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d11.cpp#L3438-L3501),
[GameEffectDraw, GameEffectDispatch and ApplyEffect](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d11.cpp#L4908-L5456),
[CopySquares, ReadTone and WatchTone](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d11.cpp#L5547-L5707),
[HoldStretch and StretchReads](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d11.cpp#L6732-L6826),
[StretchBinding](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d11.cpp#L9312-L9352)
and [FrameJitterLocked](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live.cpp#L2394-L2416).
Nexus uses its ReShade callback arguments, shared depth picker, private D3D11 evaluation textures and native output writer
to preserve auxiliary game outputs and to leave failed edits to the original call.

The [DX11 input reader](temporal/scene_inputs_dx11.hpp) and DX12 observer adapt the signed vector support from
[MFG Unlocker #266](https://github.com/dashdogy/MFG-Unlocker/pull/266). Nexus preserves the typed format for each shared slot and normalizes the signed XY channels in the existing motion audit.

The [DX12 depth observer](temporal/standalone_camera_source.hpp) adapts the read-only depth policy, compute-list alias handling and enhanced texture barriers from [MFG Unlocker #266](https://github.com/dashdogy/MFG-Unlocker/pull/266) and [live_d3d12.cpp](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d12.cpp) (ReadableNow and OnEnhancedBarrier). Nexus uses the same in-place SRV read with its own Present and Bridge depth conversion passes.

The local [DX12 guide producer](temporal/standalone_camera_source.hpp) adapts the render-target, velocity, concurrent-read and camera tracking in [live_d3d12.cpp](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d12.cpp). It reuses the Bridge velocity audit and reads graphics constants through the existing D3D12 binding and upload tracker.

The [DX12 multi-pass test](tests/cross_api/source_fsr2_dx12.hpp) adapts the compute shaders and RunUpscaler fixture from
[MFG Unlocker #267](https://github.com/dashdogy/MFG-Unlocker/blob/869bb4109d029d72271dd7c04d937c17ed93b080/tests/scene_feed/live_d3d12_warp_test.cpp#L2196-L2532).
Nexus adds swapchain output and history readback, a follow-up binding check, and dispatch and constant fault cases in the existing DirectX test program.

The DX12 temporal pass path in [scene_taa_dx12.hpp](temporal/scene_taa_dx12.hpp), [scene_fsr2_observe_dx12.hpp](temporal/scene_fsr2_observe_dx12.hpp) and [scene_dx12.hpp](sr/scene_dx12.hpp) adapts [OnPass, TakePass and the view and jitter readers](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d12.cpp#L4912-L5785) to ReShade command lists and the Nexus SR runtime. The feedback and auxiliary-output cases in [scene_fsr2_dx12_tests.cpp](tests/scene_fsr2_dx12_tests.cpp) draw on the upstream D3D12 WARP test.

The DX12 temporal sampling path reuses [CopyCS](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/shaders/taa.hlsl) as `shaders/scene_taa_copy.cs_5_0.hlsl` with a Nexus entry point. The [asynchronous constant capture](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d12.cpp#L8003-L8337) and [phase prediction](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d12.cpp#L4912-L4929) use Nexus's existing motion recording slots and completion tracking. The delayed jitter regression adapts upstream JitterRows and TestGameJitter.

The [embedded FSR2 chain](temporal/scene_fsr2_dx12.hpp), [DX12 binding observer](temporal/scene_fsr2_observe_dx12.hpp)
and [unified SR handoff](sr/scene_dx12.hpp) adapt MFG Unlocker [#267](https://github.com/dashdogy/MFG-Unlocker/pull/267)
from the pinned [pass reader](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d12.cpp#L4221-L4484)
and [BuiltUpscaler implementation](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d12.cpp#L5379-L5638).
The original ReadFsr2 parser in [live_policy.h](third_party/mfg-unlocker/source/native/scene_feed/live_policy.h) supplies the render dimensions, jitter and vector scale.
The [DX12 Bridge source adapter](bridge/scene_fsr2_source_dx12.hpp) reuses the same BuiltUpscaler, shader binding declarations and CPU upload-range reader; its [submitted receipt](temporal/scene_fsr2_receipt_dx12.hpp) associates the unmodified game pass with the actual source back buffer and retains the observed resource states for transport. It does not take over the game SR pass.
The [Bridge motion conversion shader](shaders/bridge_scene_motion.cs_5_0.hlsl) applies the known FSR UV scale and subtracts the declared jitter-cancellation vector, matching [FSR2 2.2.1 LoadInputMotionVector](https://github.com/GPUOpen-Effects/FidelityFX-FSR2/blob/v2.2.1/src/ffx-fsr2-api/shaders/ffx_fsr2_callbacks_hlsl.h#L460-L470) (AMD, MIT) and Nexus native guide normalization. Pre-exposure remains scoped to the original FSR render-color input; the Bridge transmits the final back buffer instead.
Nexus also normalizes a vector-aligned layout and reads depth direction and frame metadata using the published
[FSR 2.0.1](https://github.com/GPUOpen-Effects/FidelityFX-FSR2/blob/v2.0.1/src/ffx-fsr2-api/ffx_fsr2_private.h#L22-L46)
and [2.2.1](https://github.com/GPUOpen-Effects/FidelityFX-FSR2/blob/v2.2.1/src/ffx-fsr2-api/ffx_fsr2_private.h#L22-L46)
constant buffer layouts (AMD, MIT, see FidelityFX below).
The [device hooks](present_renderer_hooks.hpp) and [resource metadata](temporal/scene_placement_dx12.hpp) adapt
[NotePlaced and PlacementOf](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d12.cpp#L6914-L6935).
Nexus defers allocation size queries until a relevant alias and keeps the result on that resource.
[Recognition tests](tests/scene_fsr2_dx12_tests.cpp) reuse the constant layouts from [live_policy_tests.cpp](third_party/mfg-unlocker/tests/scene_feed/live_policy_tests.cpp).
Nexus uses its own command-list tracking, shared inputs and SR dispatcher, then commits the result from a private texture.

The Vulkan attachment observer uses [`vulkan_observer_policy.h`](third_party/mfg-unlocker/source/native/scene_feed/vulkan_observer_policy.h) with a localized include and the unchanged [`vulkan_observer_tests.cpp`](third_party/mfg-unlocker/tests/scene_feed/vulkan_observer_tests.cpp). Nexus adapts the attachment pass and Present lifecycle (`Ended` and `Present`) from [`vulkan_observer.cpp`](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/vulkan_observer.cpp#L526-L587). The [Bridge Vulkan layer](bridge/vulkan_wsi/depth.hpp) adapts [`ClearedInside` and `ClearedDepth`](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/vulkan_observer.cpp#L487-L516) to track full depth clears in command buffers and resolve direction in submission order. The Bridge layer also adapts [ReadPass](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/vulkan_observer.cpp#L117-L131), using the upstream VelocityRank and CopyPlan to snapshot raw RG16F, RG32F and RGBA16_SNORM candidates. The [local observer](temporal/vk_scene_observer.hpp) also supports RG16_SNORM and adapts [camera submission and upscaler events](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/vulkan_front.cpp) to the existing Vulkan dispatch and DX12 guide queue. Nexus attaches those buffers to its existing source-slot lease and submission lifecycle.

The [raster controller](temporal/scene_render_controls.hpp), [render policy](temporal/scene_render_policy.hpp) and [DLAA preparation shader](shaders/temporal_native_dlaa_prepare.cs_5_1.hlsl) adapt MFG Unlocker's [jitter, edge and mip bias handling](https://github.com/dashdogy/MFG-Unlocker/tree/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed). Nexus supplies its own draw events, size requests and submitted-frame tracking.

The [Vulkan raster policy](temporal/vk_raster_policy.hpp), [viewport adapter](temporal/vk_raster.hpp) and corresponding alternating-depth and jitter tests adapt [MFG Unlock 2.1.1's Vulkan observer and policies](https://github.com/mavismmg/MFGAdaUnlock-RenoDx/tree/069406c58848c7e30b2ed96481260f4c5c33ec2c/src/addons/mfgunlock/scene_feed/vendor/scene_feed), Copyright (c) 2026 ImDreamt, [MIT](third_party/reno-mfg-unlock/LICENSE), based on MFG Unlocker under the license above. Both Nexus paths use the same upstream depth picker and jitter sequence.

The [Vulkan camera reader](third_party/mfg-unlocker/source/native/scene_feed/vulkan_camera.cpp) and its policies, declarations and original CPU tests come from MFG Unlocker v1.8.2 under the MIT license above. [Local changes](tools/scene-feed/vulkan-camera-bridge.patch) bind the camera to observed source depth, reset observations with the owning output and reuse confirmed matrix locations through the original bounded reader. Nexus retains the existing Vulkan queue and source-slot lifecycle. The unchanged upstream test inputs do not require game binaries or a Vulkan device.

Other adaptations from the [same MFG Unlocker source](https://github.com/dashdogy/MFG-Unlocker/tree/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native) include

- The [SDK guide readers](ordinary_sl_guides.hpp) and [FFX input adapter](native_fg_ffx.hpp) use the game input camera calculations from game_inputs.cpp and game_inputs_fg.cpp. Nexus copies optional camera data within each SDK call.
- The [Vulkan guide reader](temporal/vk_present_native.hpp) and [attachment snapshots](temporal/vk_attachment_snapshot.hpp) adapt GameView and Record from vulkan_input_ring.cpp and the dynamic rendering operations in vulkan_observer.cpp to existing command buffers and image lifetimes.
- The [motion reader](temporal/scene_motion_profile.hpp) and [screen-relative hint](temporal/scene_motion_reading.hpp) adapt ReadingLayout, LearnedReading, KeepLearnedReading and HintFromEngine from [live.cpp](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live.cpp#L1463-L1558). The add-on stores the upstream `@screen2` format in the game's existing ReShade configuration and serves the Carrier's audit. [Restart tests](tests/scene_camera_dx11_tests.cpp) adapt TestAuditHint from [live_policy_tests.cpp](third_party/mfg-unlocker/tests/scene_feed/live_policy_tests.cpp). The [shader builder](tools/scene-feed/build_live_shaders.py) preserves the upstream per-pixel write mask when filling sparse vectors.
- The [DX11 observer](temporal/scene_depth_dx11.hpp) adapts deferred command-list capture from live_d3d11.cpp. The [camera sampler](bridge/scene_camera_look11.hpp) uses CameraOwners and CameraTurn with the buffer selection and recovery in [PickSceneCamera and WatchCameraOwners](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/live_d3d11.cpp#L6399-L6539). Nexus applies those decisions to asynchronous copies of mapped vertex constants. The [DX12 material sampler](temporal/scene_mip_dx12.hpp) applies the mip selection in live_d3d12.cpp through a descriptor mirror owned by each source heap.

The [development resource recorder](temporal/census/) adapts [census_d3d11.cpp, census_d3d12.cpp and census_common.h](https://github.com/dashdogy/MFG-Unlocker/tree/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed). Nexus supplies ReShade events, existing barrier and upload readers and a bounded local capture request. The [analysis tool](tools/scene-feed/analyze.py) uses the pinned analyzer and timeline format. The [offline layer viewer](tools/scene-feed/layer_view.py) adapts the depth, motion and reprojection displays from [view.hlsl](https://github.com/dashdogy/MFG-Unlocker/blob/1f02ce2b23b32855deae0174b1b5995e3531b483/source/native/scene_feed/shaders/view.hlsl) to saved images. The live [shared Layer View shader](shaders/layer_view.cs_5_0.hlsl) also adapts that MIT source: independent consumer rectangles, signed motion scaling, absent-field presentation and private UAV output, using the same shader on the native Direct3D and Vulkan rendering paths.

The package includes these license texts under `NR-Nexus/licenses/`. The MFG Unlocker import excludes upstream DLLs, Intel-derived frame generation programs, third-party SDKs, swapchain management and input hooks. [RenoDX MFG Unlock](https://github.com/mavismmg/MFGAdaUnlock-RenoDx/blob/069406c58848c7e30b2ed96481260f4c5c33ec2c/src/addons/mfgunlock/scene_feed/PROVENANCE.md) informed the source integration. [iMMERSE Launchpad](https://guides.martysmods.com/shaders/immerse/launchpad/) was a technical reference.

## NR Nexus Database and Luma Framework

The projection coefficients in [DX11 depth acquisition](temporal/scene_depth_dx11.hpp) and the packed W branch of [the depth decode shader](shaders/scene_audit_decode.cs_5_0.hlsl) adapt [Luma's Borderlands 2 and The Pre-Sequel support](https://github.com/Filoppi/Luma-Framework/blob/78405c46ec4284362dccd22bf12d4e78287a30c7/Source/Games/Borderlands%202%20and%20The%20Pre-Sequel/main.cpp#L35-L66) and [motion-vector preparation](https://github.com/Filoppi/Luma-Framework/blob/78405c46ec4284362dccd22bf12d4e78287a30c7/Shaders/Borderlands%202%20and%20The%20Pre-Sequel/Luma_BL2TPS_MotionVectorFill.hlsl#L9-L53). The positive linear W convention follows the Mass Effect and Medal of Honor Airborne depth extraction shaders at the same revision. These portions use Luma's [non-commercial terms](database/sources/luma-license.md), Copyright (c) 2024+ Filippo Tarpini. They operate on the existing capture and output viewport with Nexus's near-one depth convention.

### Rendering observations and camera adaptations

The following source projects are MIT licensed. The [MIT terms](third_party/mfg-unlocker/LICENSE) and the respective copyright notices apply to the adapted portions.

| Source | Copyright notice | Use in Nexus |
| --- | --- | --- |
| [DLSS Addons](https://github.com/Gabarsolon/dlss-addons/tree/86879930838c1d5a9f6fc86aafeb145190444fcf) | Copyright (c) 2026 Gabarsolon | NFS projection phase from `nfs2015/src/dlss.cpp` adapted to live constant buffer ranges. The Wolfenstein OpenGL sampler names and matrix locations are observations from `wolfneworder/src/loader.cpp` and `core.cpp`. |
| [Styx2 Upscaler](https://github.com/MasterBerkay/styx2-upscaler/tree/1b712d6300a958e7263c2240c7f57e51cecbcf73) | Copyright (c) 2026 MasterBerkay | [DX11 camera](temporal/scene_camera_dx11.hpp) adapts the base translation and two-frame jitter treatment from `src/addon.cpp` and `src/shaders/motion.hlsl` to the MFG matrix functions. |
| [Elden Ring DLSS](https://github.com/masonpetrosky/EldenRingDLSS/tree/20df7b14ba175d2cae97c71efc53a588fd848adc) | Copyright (c) 2026 Mason Petrosky | Camera-relative projection, column order and offsets from `src/addon.cpp` and `src/frame_generation.cpp` inform the [DX12 bound matrix reader](temporal/scene_program_dx12.hpp). |
| [GRB DLSS](https://github.com/umairBinMohammad/grb-dlss/tree/fb542e3900e94d55f995bb85e67cd95bbee3a599) | Copyright (c) 2026 Umair Bin Mohammad | Per-pass reset, jitter and size locations, applied to the existing DX11 mapped buffer mirror. |
| [RE2 DX11](https://github.com/GreatDanish1026/RE2DLSS-DX11/tree/672538482fd617d5c6e9cf634ddfd0e65d0b8892), [RE3 DX11](https://github.com/GreatDanish1026/RE3DLSS-DX11/tree/d75f833b87e530b38053e379b3b0f4ae16ebd1e6), [RE6](https://github.com/GreatDanish1026/RE6DLSS/tree/82d2d81e00ef07ebd0a7633506a326361b3237bd) | Copyright (c) 2026 GreatDanish | Observations of current and previous matrix layouts, packing and the original D3D9 shader constant name. No game shader bytecode is included. |

The [DX11 camera reader](temporal/scene_camera_dx11.hpp) and [constant buffer ranges](temporal/scene_constants_dx11.hpp) draw on two reprojection methods from Gabarsolon's [MIT-licensed DLSS Addons](https://github.com/Gabarsolon/dlss-addons/blob/86879930838c1d5a9f6fc86aafeb145190444fcf/LICENSE). [Watch Dogs](https://github.com/Gabarsolon/dlss-addons/blob/86879930838c1d5a9f6fc86aafeb145190444fcf/watchdogs/src/wddlss.cpp#L305-L317) reconstructs world position from a view ray and depth when object velocity is missing. [The Evil Within](https://github.com/Gabarsolon/dlss-addons/blob/86879930838c1d5a9f6fc86aafeb145190444fcf/evilwithin/src/dlss.h#L4-L29) uses a camera-relative inverse view-projection matrix and adds the camera origin. Both identify the previous clip X, Y and W rows. The adaptation uses captured constant buffers and excludes game shaders and the separate [Watch Dogs RenoDX compatibility patch](https://github.com/Gabarsolon/dlss-addons/blob/86879930838c1d5a9f6fc86aafeb145190444fcf/watchdogs/renodx-compat/LICENSE).

Umair Bin Mohammad's [GRB camera code](https://github.com/umairBinMohammad/grb-dlss/blob/fb542e3900e94d55f995bb85e67cd95bbee3a599/src/slcam.cpp#L321-L371) supplies the matrix order and the method for removing jitter from current and previous view-projection matrices using their respective projections. The DX11 adaptation reads these fields from the mapped buffer mirror. The upstream Streamline hook and the DejaVu Sans Mono subset in `src/font.h` are excluded. The [original license](https://github.com/umairBinMohammad/grb-dlss/blob/fb542e3900e94d55f995bb85e67cd95bbee3a599/LICENSE) records the separate Bitstream Vera / DejaVu font terms.

The [offline Scene Feed catalog](database/scene-feed.json) ships with the database [license](database/LICENSE), [source notices](database/THIRD_PARTY_NOTICES.md) and [Luma License](database/sources/luma-license.md) in `NR-Nexus/Database/`. Its embedded notices travel with independent catalog updates. The source records identify each derived rule and its applicable terms.

The Luma-derived rule for The Bridge Curse and the [isolated D3D11 comparison reader](tests/scene_database_capture_cost_luma.hpp) use [Filippo Tarpini's Luma Framework, commit 78405c46](https://github.com/Filoppi/Luma-Framework/blob/78405c46ec4284362dccd22bf12d4e78287a30c7/Source/Games/Unreal%20Engine/main.cpp#L2240-L2317), Copyright (c) 2024+ Filippo Tarpini. **The Luma non-commercial license applies to those portions.** Redistribution must preserve its notice, permission and attribution. Commercial use requires a separate license from the copyright holder. The test adapts the compute branch's resource signature and read calls to WRL and pre-bound fixtures. The installer excludes the test reader. No Unreal Engine shader or Luma decompiler is distributed here.

## RenoDX MFG Unlock Streamline NR guides

- [RenoDX MFG Unlock 2.1.1](https://github.com/mavismmg/MFGAdaUnlock-RenoDx/tree/069406c58848c7e30b2ed96481260f4c5c33ec2c), Copyright (c) 2026 ImDreamt. [MIT license](third_party/reno-mfg-unlock/LICENSE).
- The motion and depth copy format rules from src/addons/mfgunlock/nr_sl_guides.hpp are adapted in native_fg_input_dx12.hpp and shared with ordinary_sl_guides.hpp and present_path.hpp. The tag-time snapshot and guide handoff use the project's D3D12 recording receipts, exact Streamline frame and viewport, and separate ordinary NR storage. The upstream frame-generation and timing hooks are excluded.

## Frayxel Frame Generation

- Source: [shiquc/Frayxel-Frame-Generation](https://github.com/shiquc/Frayxel-Frame-Generation/tree/c521d94e5938d9e748e6fac88414f76c2985f93e). The original D3D12 SDK is v0.8.1; its official archive and runtime hashes are recorded in [host/frayxel-lock.json](host/frayxel-lock.json).
- License: MIT, Copyright (c) 2026 shiquc. The C ABI headers and [license](third_party/temporal/Frayxel/LICENSE) retain their original attribution; `frayxel_rt.h` and `frayxel_rt_d3d12.h` add an optional Nexus HUD-protection capability and setter without changing the existing V2 function table. The distribution includes the D3D12 runtime and license only; no models, demos or development tools.
- Production source-build compatibility variant: upstream v0.9.1 source commit [5845ea0](https://github.com/shiquc/Frayxel-Frame-Generation/tree/5845ea0508b26f42474d9262772ceeeba88928e1), file identities in [host/frayxel-source-lock.json](host/frayxel-source-lock.json). The earlier 0.8.1 source files used for historical quality and acceleration experiments remain pinned in [host/frayxel-source-0.8.1-lock.json](host/frayxel-source-0.8.1-lock.json). The local [device-identity patch](host/frayxel-device-identity.patch) changes the COM device owner comparison; the [HUD-protection patch](host/frayxel-hud-protection.patch) extends the original MIT D3D12 shader graph with source-pair contour and compact-ink motion matching, confidence propagation, and repair-donor rejection. Fixed dark/partial ink retains distinct local contour evidence; discrete menu selection changes use localized reciprocal stationary-contour evidence and phase-appropriate source states. A packed stationary-edge support atlas amortizes repeated tests while preserving original edge scores; disabling the optional enhanced protection uses the pinned unmodified upstream fusion and cut kernels, including upstream fixed-edge SDR protection and the 0.9.1 Edge V4 correction. The compatibility extension also preserves cached motion and HUD support across the optional split estimate/compose API. The original pre-HUD-patch 0.8.3 lock is retained in [host/frayxel-source-0.8.3-lock.json](host/frayxel-source-0.8.3-lock.json). Frayxel MIT license and attribution are retained.

## Intel PresentMon (portable display telemetry)

- Source: [GameTechDev/PresentMon v2.6.1](https://github.com/GameTechDev/PresentMon/tree/v2.6.1), pinned to `95d0312ab564d89f4b98278a3501ba347259f6cb`.
- License: MIT. Upstream source headers include `Copyright (C) 2017-2026 Intel Corporation` and `Copyright (c) 2025 NVIDIA CORPORATION & AFFILIATES. All rights reserved`; the original copyright and SPDX headers remain in the downloaded source files. The upstream license is preserved at [tools/presentmon/LICENSE-PresentMon.txt](tools/presentmon/LICENSE-PresentMon.txt) and distributed beside `NR-Nexus/monitor/nexus-presentmon.exe`.
- Files: pinned PresentData, ETW headers and required CommonUtilities sources are verified by `tools/presentmon/upstream.lock.json`. The standalone patch and narrow Nexus adapter in `tools/presentmon/` compile them into a private, statically linked collector; the installed PresentMon service, capture GUI and their dependencies are not bundled.
- Adaptations: standalone support and output records for per-process and swapchain display timing, display identity, frame classification and latency evidence. Optional board power uses the same provider approach, restricted to the actual selected physical adapter, with no installed service or bundled proprietary driver binaries. No upstream code is fetched at game runtime.
- Hardware provider declarations: PresentMon NVML header (MIT, same commit), [AMD ADLX SDK](https://github.com/GPUOpen-LibrariesAndSDKs/ADLX/tree/58f816d5e2d362cdd8ab6962bda0d16d0705d79f) (MIT) and [Intel Graphics Control Library](https://github.com/intel/drivers.gpu.control-library/tree/1db55c364b15649427a71a05d950ab9c1eaf9a07) (original Intel Software License Agreement, not MIT; Intel platform use only). The Intel-specific provider is used solely with the matched Intel graphics device, not on other vendors' graphics hardware. Exact declarations, original terms, source hashes and adaptation details are retained under [tools/presentmon/vendor](tools/presentmon/vendor) and [provider-sources.md](tools/presentmon/provider-sources.md). The original terms are also packaged beside the collector in monitor/licenses; no proprietary SDK binaries are redistributed.

Design references (not bundled or copied): Special K, Halo, ideOverlay, CapFrameX and DLSS5 ReShade AIO informed lifecycle, metric attribution, the small deployment and verification strategy.

## jxr2uhdr HDR comparison tooling

- Source: https://github.com/tfx2001/jxr2uhdr
- Reference commit: `4b7519195a52eee6b8f5316412e02ef738eb149d`.
- License: MIT, Copyright (c) 2026 tfx2001.
- Files: `tools/game_compare_hdr.py` adapts the fixed max-RGB Hable
  SDR-base formula and scRGB 80-nit / Ultra HDR 203-nit reference scaling
  from `jxr2uhdr-cli/src/tonemap.rs` and `encode.rs`.
- Adaptations: Python/NumPy implementation; explicit Rec.709-to-Rec.2020
  linear gamut conversion to preserve extended scRGB colors; one shared
  pair peak instead of independent percentile peaks; linear-light annotations,
  synthetic tests and local review reports. No Rust source or executable is
  bundled.

MIT License

Copyright (c) 2026 tfx2001

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.

The optional imagecodecs dependency (BSD-3-Clause) supplies jxrlib (BSD)
and Google libultrahdr 2.0.2 (Apache-2.0 OR MIT), together with NumPy (BSD-3-Clause).
They are installed into the local Python environment and are not vendored or
included in NR Nexus add-on packages. Their original licenses remain with
the installed distributions. Sources: https://github.com/cgohlke/imagecodecs,
https://github.com/google/libultrahdr and https://numpy.org/.

## RenoDX and Lecram V8.5 RC10 source

- RenoDX: <https://github.com/clshortfuse/renodx>
- Public add-on source: <https://github.com/Yukikaze20170315/RenoDX-DLSS5-Generic/tree/v8.5dev>
- Preserved historical fork: <https://github.com/williamstosh/RenoDX-DLSS5-Generic/tree/v8.5dev>
- Imported commit: `9bb6c0fec57ecb28c77938f3feb8155433396d93`.
- License: MIT; the complete original license and
  `Copyright (c) 2025 Carlos Lopez Jr.` remain in [LICENSE](LICENSE).
- Files: the imported root C++ sources/headers, `shaders/`, and `ui/`.
  Original `Copyright (C) 2026` and SPDX notices are preserved as supplied.
- Initial migration changes: independent NR Nexus documentation, version header,
  version/build tooling, and the add-on version constant. Core rendering,
  shaders, hook behavior, runtime identity, and original copyright text are
  unchanged.

On 2026-10-23 all 95 baseline blobs matched the public `v8.5dev` source tree,
including its MIT LICENSE. The import message's shorter origin `3a6cfc6` is
preserved historical metadata; this repository does not claim to contain the
author's complete development history. The public mirror and exact imported
commit above are the verifiable source provenance.

## RenoFX HDR Toolkit and HAnS

- Source: [RenoFX at 0d2c6668](https://github.com/clshortfuse/renofx/tree/0d2c666894f0cc7752d8c22d74776bf0a39c37a6).
- Copyright (c) 2026 Carlos Lopez. The [original MIT license](third_party/renofx/LICENSE)
  ships as `NR-Nexus/licenses/RenoFX/LICENSE`.
- The conversion and local analysis shaders in [shaders/hdr](shaders/hdr)
  adapt the Yf grading and C-infinity highlight expansion from
  `Shaders/RenoFXHDRToolkit.fx`, its color and inverse tone mapping includes,
  and the local highlight analysis from `RenoFXHAnS.fxh`.
  NR Nexus runs the local filters as separable compute passes, reuses two
  intermediate textures, and combines conversion, stroke protection and
  HDR10 or scRGB encoding in the output pass.

## Integrated development and host compatibility

The integration retains the source changes developed from the imported RC10
baseline: Present SDR/HDR restoration policies, configuration migration,
native/translated frame-generation coordination, resource lifetime handling,
and associated shaders and focused tests. Original copyright and SPDX notices
remain intact. The independent version definition is the only adaptation to
the imported production snapshot's project version.

`host/renodx-compat.patch` applies to RenoDX commit
`374d07bf0e2fcef112ed1dfee98541bcf16487dd` (MIT, original copyright above).
It modifies `src/utils/directx.hpp` and `src/utils/vtable.hpp` to supply the
required canonical-object-identity and Detours transaction interfaces.
It also adds an optional per-add-on shader source root in `CMakeLists.txt`;
NR Nexus selects its `shaders/` directory to exclude local build and test artifacts.
The full host is not vendored. `host/lock.json` identifies its exact source and
the external dependency commits used by the independent setup/build scripts.

## GITC-Uplift research and local validation references

- Project: [GITC-Uplift](https://github.com/ghostinthecamera/GITC-Uplift).
- Author: Hussain Abdullah.
- Referenced source snapshot:
  [`e1681d14f5ce105f4a7d53d7d10e985cdef5f65e`](https://github.com/ghostinthecamera/GITC-Uplift/tree/e1681d14f5ce105f4a7d53d7d10e985cdef5f65e).
- Related history reviewed:
  [`f949dcdea18756638499e37b4f7d7dbe944b80d7`](https://github.com/ghostinthecamera/GITC-Uplift/commit/f949dcdea18756638499e37b4f7d7dbe944b80d7)
  (310.9 support) and
  [`fb66565d892f0680a31036b92f5464036dd6f787`](https://github.com/ghostinthecamera/GITC-Uplift/commit/fb66565d892f0680a31036b92f5464036dd6f787)
  (per-pass network selection).
- License: [MIT at the referenced snapshot](https://github.com/ghostinthecamera/GITC-Uplift/blob/e1681d14f5ce105f4a7d53d7d10e985cdef5f65e/LICENSE),
  `Copyright (c) 2026 Hussain Abdullah`.

**Technical ideas.** Uplift's published research and implementation informed
the DLSS NR 310.9.16 dual-model work: A/Legacy maps to preset 1 and B/Small FP8
to preset 2; the preset is supplied at Feature creation; later passes can
inherit the main model independently of appearance sharing. Feature recreation,
history reset and GPU retirement were also studied. The relevant sources are
its [README](https://github.com/ghostinthecamera/GITC-Uplift/blob/e1681d14f5ce105f4a7d53d7d10e985cdef5f65e/README.md),
[`src/nr/feature.cpp`](https://github.com/ghostinthecamera/GITC-Uplift/blob/e1681d14f5ce105f4a7d53d7d10e985cdef5f65e/src/nr/feature.cpp),
[`src/ui/settings.cpp`](https://github.com/ghostinthecamera/GITC-Uplift/blob/e1681d14f5ce105f4a7d53d7d10e985cdef5f65e/src/ui/settings.cpp)
and [`src/nr/session.cpp`](https://github.com/ghostinthecamera/GITC-Uplift/blob/e1681d14f5ce105f4a7d53d7d10e985cdef5f65e/src/nr/session.cpp).

**Distributed add-on implementation.** NR Nexus's
[dual-model change](https://github.com/williamstosh/RenoDX-DLSSNR-Nexus/commit/93a45834484f3683691856f602e68257e2b5bb0c)
implements model resolution and integration in `nr_model.hpp`, `dlssnr.hpp`
and `vulkan_path.hpp`, using its existing per-pass Feature/history slots and
per-handle GPU retirement. Those slots, the preset parameter key and the
retirement mechanism predate this change. No Uplift Feature/Session
implementation code was copied or adapted into that add-on change, and its
whole-pool retirement strategy was not adopted.

**Local validation tooling and limited code adaptation.** A separate,
unpublished validation probe referenced
[`src/nr/snippet.cpp`](https://github.com/ghostinthecamera/GITC-Uplift/blob/e1681d14f5ce105f4a7d53d7d10e985cdef5f65e/src/nr/snippet.cpp)
for the 310.9.16 logging callback layout and signature, thread-local attribution
of Feature-creation messages, and native network-name parsing. Its small
network-name parser adapts the parsing logic in that file. This limited
local-tool adaptation is distinct from the add-on implementation above.
The probe is absent from the tracked source and release packages; private
callback access and runtime-confirmed network-name reporting are not shipped
NR Nexus features. No Uplift binaries or NVIDIA runtime/model files were
imported by this work.

Uplift's copyright and full MIT notice are retained below for the local parser
adaptation:

```text
MIT License

Copyright (c) 2026 Hussain Abdullah

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## External build and runtime dependencies

These projects are referenced by the compatible RenoDX host; their code,
SDK distributions, binaries, and models are **not vendored in this repository**:

| Dependency | Source and license information |
| --- | --- |
| ReShade | <https://github.com/crosire/reshade> (BSD-3-Clause; additional loader/runtime terms may apply) |
| Dear ImGui | <https://github.com/ocornut/imgui> (MIT) |
| Microsoft Detours | <https://github.com/microsoft/Detours> (MIT) |
| frozen | <https://github.com/serge-sans-paille/frozen> (Apache-2.0) |
| GTL | <https://github.com/greg7mdp/gtl> (Apache-2.0) |
| nlohmann/json | <https://github.com/nlohmann/json> (MIT) |
| NVIDIA Streamline | <https://github.com/NVIDIA-RTX/Streamline> (its upstream license and bundled third-party notices) |
| NVIDIA DLSS SDK/runtime | <https://github.com/NVIDIA/DLSS> (NVIDIA's applicable SDK/runtime terms) |

The [controller adapter](ui/controller.hpp) adapts the XInput mapping from the pinned ReShade Windows backend (BSD-3-Clause, Copyright 2014 Patrick Mours) and uses ReShade's native gamepad event backend through its public configuration and ImGui interfaces. The standalone fixture uses the pinned Dear ImGui 1.92.5 (MIT, Copyright (c) 2014-2025 Omar Cornut) API. The upstream license notices are included with the ReShade runtime.

An add-on binary can incorporate dependency code even when this source-only
repository does not. Before distributing one, check the exact versions' licenses
and include the required copyright, license, and NOTICE files in the package.
The root MIT license does not relicense NVIDIA SDKs, runtime DLLs, or models.

## Vulkan headers

`tools/setup-vulkan-headers.ps1` downloads the unmodified
[Khronos Vulkan-Headers v1.4.321](https://github.com/KhronosGroup/Vulkan-Headers/tree/2cd90f9d20df57eac214c148f3aed885372ddcfe)
archive pinned by commit and SHA-256 in `host/tools.lock.json`.
The offline Vulkan tests, Bridge frontends and Vulkan WSI layers use the API
declarations. The headers remain in the local build tools directory.
The [upstream license summary](https://github.com/KhronosGroup/Vulkan-Headers/blob/2cd90f9d20df57eac214c148f3aed885372ddcfe/LICENSE.md)
lists Apache-2.0 and MIT. The headers used by `bridge/vulkan.hpp` carry
Apache-2.0 notices, including `Copyright 2015-2025 The Khronos Group Inc.`
in `vulkan.h`, `vulkan_core.h` and `vulkan_win32.h`, and
`Copyright 2014-2025 The Khronos Group Inc.` in `vk_platform.h`.
`bridge/vulkan_wsi/layer.cpp` also uses
[`vk_layer.h`](https://github.com/KhronosGroup/Vulkan-Headers/blob/2cd90f9d20df57eac214c148f3aed885372ddcfe/include/vulkan/vk_layer.h)
(Apache-2.0, Copyright 2015-2023 The Khronos Group Inc., Valve Corporation
and LunarG, Inc.).
The development Bridge Kit includes the unmodified
[Apache License, Version 2.0](https://github.com/KhronosGroup/Vulkan-Headers/blob/2cd90f9d20df57eac214c148f3aed885372ddcfe/LICENSES/Apache-2.0.txt)
as `licenses/Vulkan-Headers/Apache-2.0.txt`.

## Cross-API Bridge references

The Bridge implementation in `bridge/` was developed independently.
The following projects informed the design. No source code, binaries or
assets from these projects were incorporated into the Bridge.

| Technical reference | Area studied | Upstream license |
| --- | --- | --- |
| [GITC Uplift 2.1.0](https://github.com/ghostinthecamera/GITC-Uplift/blob/82db9512097c50057676f134e1bbc45a002764ca/src/client/d3d9_client.cpp) | D3D9Ex texture sharing and D3D9 readback | [MIT](https://github.com/ghostinthecamera/GITC-Uplift/blob/82db9512097c50057676f134e1bbc45a002764ca/LICENSE) |
| [DLSS5 ReShade AIO 2.2.4](https://github.com/kibblerz/DLSS5-Reshade-AIO/blob/5947a3d123f922cba0eb7de213e9f4cfe1989236/x86-host/src/aio-carrier-host64.cpp) | An x86 client and an x64 process presenting through its own swap chain | [Apache-2.0](https://github.com/kibblerz/DLSS5-Reshade-AIO/blob/5947a3d123f922cba0eb7de213e9f4cfe1989236/LICENSE) at the repository root. The linked file also credits the MIT-licensed Feeder implementation. |
| [DLSS5 Feeder 2.0.0](https://github.com/jlrouzies-fr/DLSS5-Feeder/blob/9bd0af3dfe2d9e13537f737f45aea0daa97a6dcd/src/feed_gl.h) | OpenGL external memory and semaphores, [D3D10 relay and synchronization](https://github.com/jlrouzies-fr/DLSS5-Feeder/blob/9bd0af3dfe2d9e13537f737f45aea0daa97a6dcd/src/feed_d3d10.h) | [MIT](https://github.com/jlrouzies-fr/DLSS5-Feeder/blob/9bd0af3dfe2d9e13537f737f45aea0daa97a6dcd/LICENSE), including the upstream notice for NIGos |
| [Special K](https://github.com/SpecialKO/SpecialK/blob/main/src/window.cpp) | Borderless window placement and input coordinates | [GPL-3.0-or-later](https://github.com/SpecialKO/SpecialK/blob/main/src/window.cpp#L3-L19) for the referenced source |

## External legacy graphics adapters

The Bridge Kit ships no translation DLLs. `distribution/bridge/Inspect.ps1`
checks separately installed releases against known hashes.

| Adapter | Upstream terms |
| --- | --- |
| d3d8to9 1.17.0 | [BSD-2-Clause](https://github.com/crosire/d3d8to9/blob/v1.17.0/LICENSE.md), Copyright (C) 2015 Patrick Mours |
| DXVK 3.2.1 | [zlib/libpng](https://github.com/doitsujin/dxvk/blob/v3.2.1/LICENSE). The separate [DXVK Native](https://github.com/misyltoad/dxvk-native/blob/37690ddea4405a837db83ef74e6082ee23d3d496/LICENSE) renderer used by some games comes from the game installation. |
| [dgVoodoo2 2.87.8](https://github.com/dege-diosg/dgVoodoo2/releases/tag/v2.87.8) | [Dege's redistribution terms, section 1](https://dege.freeweb.hu/dgVoodoo2/ReadmeGeneral/) prohibit bundling in general-purpose launchers or frameworks for multiple applications. Standalone redistribution requires the original, unmodified ZIP. |

The local D3D8 test in `tests/cross_api/legacy_d3d8.ps1` uses unmodified
[`d3d8.h`, `d3d8caps.h` and `d3d8types.h` from MinGW-w64 13.0.0](https://github.com/mingw-w64/mingw-w64/tree/v13.0.0/mingw-w64-headers/include)
(Copyright (C) 2002 Jason Edmeades, LGPL-2.1-or-later). The headers and
test executable stay outside the packages.

## Binary package notices

The Windows x64 add-on incorporates Microsoft Detours and uses code from the
RenoDX, ReShade, Dear ImGui, nlohmann/json, Streamline and DLSS SDK headers.
`tools/package.ps1` obtains the applicable license texts from the commits in
`host/lock.json`, preserves additional header copyright notices and includes
them under `licenses/` alongside this notice and the original project license.
The project builds both full add-on hosts from the pinned
[ReShade v6.9.1 source](https://github.com/crosire/reshade/tree/564c6c1b0c5fe5861ce3adc3ce8573ef9ecd492a)
under the [BSD-3-Clause license](https://github.com/crosire/reshade/blob/564c6c1b0c5fe5861ce3adc3ce8573ef9ecd492a/LICENSE.md).
The `UNOFFICIAL` label identifies these project builds.
`tools/setup-bundled-reshade.ps1` uses `host/reshade-build.lock.json`.
Both hosts share the upstream notices in `licenses/ReShade/Runtime/`.
Each source receipt records the corresponding DLL and original Vulkan layer
manifest, including their SHA-256 hashes.

The Bridge Kit (schema 2) requires unmodified source builds for both bundled
hosts. Users can instead supply [official ReShade 6.9.1 with full add-on support](https://reshade.me/#download).
The kit includes `host/reshade-official.lock.json` as `Bridge/reshade-official.lock.json`.
It excludes the official installer and prebuilt DLLs. The Bridge extracts
the x86 and x64 DLLs and Vulkan manifests from a local installer without
running it, or reads them from a local directory. It checks the inputs
against the locked hashes. The DX10, WGL and Vulkan WSI companions are
separate NR Nexus components. The DX9 and DXGI adapters and the DX11
depth discard and context-state observer target the object identities
in the pinned ReShade revision above.

The DX9 frontend uses these unmodified ReShade headers during compilation.
`tools/reshade-package/dx9-headers.ps1` extracts them from that source archive
under the private include prefix `nexus_reshade_691/`.
The original notices are retained. The BSD-3-Clause terms supplied with the
ReShade runtime apply.

| Upstream path | Copyright | Upstream license |
| --- | --- | --- |
| `source/com_ptr.hpp` | Copyright (C) 2014 Patrick Mours | BSD-3-Clause OR MIT |
| `source/reshade_api_object_impl.hpp` | Copyright (C) 2021 Patrick Mours | BSD-3-Clause |
| `source/d3d9/d3d9_impl_swapchain.hpp` | Copyright (C) 2014 Patrick Mours | BSD-3-Clause |
| `source/d3d9/d3d9_swapchain.hpp` | Copyright (C) 2014 Patrick Mours | BSD-3-Clause OR MIT |

The optional `-BridgeSupport` build modifies staged ReShade sources for local
testing. In `source/hook_manager.cpp` it leaves the system D3D10 shader
compiler in charge of `D3D10CompileShader`. In `source/dxgi/dxgi_swapchain.cpp`
it tracks explicit color space and HDR10 metadata for participating swap chains.
`deps/glad.vcxproj` includes the `VK_EXT_hdr_metadata` declarations in the
generated Vulkan bindings. `source/vulkan/vulkan.cpp` observes HDR metadata on
registered swap chains and forwards the original Vulkan call. It does not
enable the extension for the application.

The same optional build adds a per-chain borderless policy in
`source/nexus_virtual_fullscreen.hpp`, the D3D9 and DXGI factory, device and
swap-chain sources under `source/d3d9/` and `source/dxgi/`, and their
swap-chain headers. With the policy enabled, the proxy can preserve the
game's fullscreen view once the underlying swap chain confirms windowed
operation. The Vulkan build adds surface queries to the generated bindings.
`source/vulkan/vulkan_hooks_device.cpp`, `vulkan_hooks_swapchain.cpp` and
`vulkan.cpp` use the Nexus policy from `bridge/vk_fullscreen.hpp` for
applications that already enable the fullscreen extension.

The optional WGL patch updates `source/dll_main.cpp` and `source/addon.cpp`
for early display mode handling and configuration changes. It adapts
`source/opengl/opengl_hooks_wgl.cpp` for pixel format selection and swap
delegation to the Carrier. The patch stages the MIT-licensed Nexus headers
`bridge/wgl_fullscreen.hpp` and `bridge/wgl_swap.hpp` as
`source/nexus_wgl_fullscreen.hpp` and `source/nexus_wgl_swap.hpp`.
The source receipts identify the adaptations and record the source hashes.
The original ReShade copyright and license apply to the modified builds.

| Host | Archive | DLL | Vulkan manifest | Source receipt |
| --- | --- | --- | --- | --- |
| x64 | Main Full package and development Bridge Kit | `dxgi.dll` | `Vulkan/ReShade64.json` | `licenses/ReShade/SOURCE.json` |
| x86 | Development Bridge Kit only | `Bridge/ReShade32.dll` | `Bridge/ReShade32.json` | `Bridge/SOURCE32.json` |

The separate Bridge Kit is an unpublished development candidate. Its Vulkan
launcher selects a matching host and manifest for the game process. The main
package's manual Vulkan installer compares the x64 DLL with the installed host
and leaves Vulkan layer installation to that host's setup tool.

The main package includes the redistributable NVIDIA DLSS SR DLL and the community-modified
NR DLL. The latter is copied unchanged from the release attachment pinned in
`host/dlssnr-runtime-lock.json`; it remains subject to its applicable terms and
is not covered by the NR Nexus MIT license.
`host_gui_dx12.hpp` recognizes the stock ReShade GUI pixel shader used by
both 6.8.0.2155 and the previously bundled 6.9.0 build
and transforms its output declaration at runtime to capture a separate UI layer
while preserving SDR blending on the original backbuffer. This adaptation uses
ReShade's BSD-3-Clause shader asset; no original or transformed shader blob is
distributed in the repository. The ReShade copyright and license above remain
applicable to that runtime derivative.
The temporal components bundle the redistributable runtime files and the
Apache-licensed Small depth graphs listed below.

## Menu interaction and visualization references

The menu also studied Uplift's [UI implementation](https://github.com/ghostinthecamera/GITC-Uplift/blob/e1681d14f5ce105f4a7d53d7d10e985cdef5f65e/src/ui/overlay.cpp)
and [Guide](https://github.com/ghostinthecamera/GITC-Uplift/wiki/Guide) for setting
hierarchy, conditional result controls and resource-state explanations. Its split-stage
pass scheduling was not adopted.

[Prism NR](https://github.com/ChefDavid0815/prism-nr/tree/9c0a3e90534f2a86a09f387e509c4bb099ce4a88)
(MIT, Copyright (c) 2026 ChefZC) was studied through its
[overlay implementation](https://github.com/ChefDavid0815/prism-nr/blob/9c0a3e90534f2a86a09f387e509c4bb099ce4a88/native/prism-core/src/overlay.cpp)
for measured-data visualization and compact status hierarchy. These are design
references only: no source, renderer, screenshots, fonts or other assets from
either project were copied into this menu change. NR Nexus retains its ReShade
ImGui backend and existing processing architecture.

## VFG Performance worker (Veyra)

The separate `NR-Nexus/vfg-portable/nexus-vfg-worker.exe` and compiled shaders derive from [Veyra-NRVideo, commit 41c34fad845625b09c5c553c6abf6a50da7d90f3](https://github.com/Likely7/Veyra-NRVideo/tree/41c34fad845625b09c5c553c6abf6a50da7d90f3), distributed under GPL-3.0-only. Its portable GPU-resource IPC adapter, original notices, GPL text and complete corresponding source archive are shipped alongside the executable in both Full and RHI Core. `tools/vfg-portable/source-lock.json` records the exact upstream files and hashes. The corresponding source archive includes `intel-admission.patch` (GPL source-level adapter admission only), allowing Intel adapters to attempt the existing ORT DirectML path on their actual D3D12 device. Physical Intel GPU validation is pending. The existing NVIDIA VFG runtime stays unchanged and is not duplicated; no separate model weights are distributed by this worker.

## Temporal guides and independent frame-generation components

Dependency versions, original-file identities and the converted model identity
are pinned in `host/temporal-lock.json`. Setup downloads or reuses these exact
inputs; large SDK distributions, weight files and generated binaries remain
outside the source repository. Runtime/model files are included once in the
player package rather than downloaded by a game's rendering thread.

| Component | Exact source and terms | Distributed form and adaptation |
| --- | --- | --- |
| AMD FidelityFX SDK 1.1.4 | [Commit c6efa6bf7f2027b3ec94f28578bb5965eabb9e55](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/tree/c6efa6bf7f2027b3ec94f28578bb5965eabb9e55), MIT, Copyright (C) 2024 Advanced Micro Devices, Inc. | Optical Flow 1.1.2 and Frame Interpolation/Swapchain 1.1.3 APIs; SDK code linked into `NR-Nexus/nexus-temporal.dll` and the unmodified official `amd_fidelityfx_dx12.dll` (packaged as `NR-Nexus/nexus-ffx-dx12.dll`). Nexus supplies resource, source-frame, guide and window adapters; the upstream algorithms are not rewritten. The Vulkan window target compiles the four pinned upstream swapchain sources unmodified. A local Vulkan dispatch shim and the required SDK format mappings in temporal/vk_sdk_formats.hpp preserve upstream MIT notices. The DX12 backend also preserves Microsoft's included MIT notice. |
| Intel XeSS Frame Generation (XeFG) and Xe Low Latency (XeLL) | [Intel XeSS SDK v3.0.2](https://github.com/intel/xess/releases/tag/v3.0.2), commit `8fe81bdbbaf00b3c1b733fd0d830c333dc84e6f0`. [Intel Simplified Software License (Version October 2022)](https://raw.githubusercontent.com/intel/xess/8fe81bdbbaf00b3c1b733fd0d830c333dc84e6f0/LICENSE.txt). Copyright (C) 2025 Intel Corporation. See Intel's [third-party programs notice](https://raw.githubusercontent.com/intel/xess/8fe81bdbbaf00b3c1b733fd0d830c333dc84e6f0/third-party-programs.txt). | Unmodified Windows x64 `NR-Nexus/libxess_fg.dll` (PE 1.3.1.78) and `NR-Nexus/libxell.dll` (PE 1.3.2.10). Nexus supplies the D3D12 presentation adapter and D3D11 bridge. The package includes both original texts as `licenses/temporal/IntelXeSS/LICENSE.txt` and `licenses/temporal/IntelXeSS/third-party-programs.txt`. |
| ONNX Runtime DirectML 1.24.4 | [Microsoft.ML.OnnxRuntime.DirectML NuGet](https://www.nuget.org/packages/Microsoft.ML.OnnxRuntime.DirectML/1.24.4), source commit `2d924974ef147392ced8409d36bd6d2e7fcc8a74`, MIT and included third-party notices. | Unmodified Windows x64 `NR-Nexus/onnxruntime.dll`, used by the standalone VFG Performance worker; original license and third-party notices are included. |
| Microsoft DirectML 1.15.4 | [Microsoft.AI.DirectML NuGet](https://www.nuget.org/packages/Microsoft.AI.DirectML/1.15.4). The binary uses the Microsoft DirectML Software License Terms; headers/build files use the separately supplied MIT license. | Unmodified Windows x64 `NR-Nexus/DirectML.dll`, used by the standalone VFG Performance worker; original license and third-party notices are included. |
| WinPixEventRuntime 1.0.240308001 | [Official NuGet](https://www.nuget.org/packages/WinPixEventRuntime/1.0.240308001), MIT and included third-party notices. | Unmodified x64 `WinPixEventRuntime.dll` used by the FidelityFX backend. It is the same binary supplied in the pinned SDK. No PIX capture/debugger application is included. |
| Microsoft Visual C++ x64 Release runtime 14.44.35211.0 | [Visual Studio 2022 distributable-code list](https://learn.microsoft.com/en-us/visualstudio/releases/2022/redistribution#visual-c-runtime-files) and the [Visual C++ Runtime 2015-2022 terms](https://visualstudio.microsoft.com/license-terms/vs2022-cruntime/). Redistribution is under the applicable Visual Studio license. | Four unmodified app-local files from `Microsoft.VC143.CRT`: `msvcp140.dll`, `msvcp140_1.dll`, `vcruntime140.dll`, `vcruntime140_1.dll`. The files stay in the bundled `NR-Nexus/` directory with their consumers. No compiler, SDK, debug CRT, installer or system-wide installation is included. |

Original texts and notices are retained under `third_party/temporal/` in the
source tree and `licenses/temporal/` in the binary package. Legal text is not
translated. The retired Depth Anything V2 Small integration and its original notices are preserved in the [depth-estimation archive](https://github.com/williamstosh/DLSS5-NR-Nexus/tree/archive/depth-estimation).

The Direct3D 12 and Vulkan adapters in `sr/ffx_dx12.hpp`, `sr/ffx_vk.hpp`,
`sr/xess_dx12.hpp` and `sr/xess_vk.hpp` use local ABI declarations for
FidelityFX Upscale and XeSS Super Resolution. The Vulkan references are
the [FidelityFX API headers](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/tree/c6efa6bf7f2027b3ec94f28578bb5965eabb9e55/ffx-api/include/ffx_api)
(`ffx_upscale.h`, `ffx_api_types.h` and `vk/ffx_api_vk.h`) and Intel's
[`xess.h`](https://github.com/intel/xess/blob/8fe81bdbbaf00b3c1b733fd0d830c333dc84e6f0/inc/xess/xess.h)
(Copyright (C) 2021 Intel Corporation) and
[`xess_vk.h`](https://github.com/intel/xess/blob/8fe81bdbbaf00b3c1b733fd0d830c333dc84e6f0/inc/xess/xess_vk.h)
(Copyright (C) 2023 Intel Corporation), under the respective SDK terms
above. The adapters read calls to the game's existing runtimes.

`tests/sr_ffx_vk_tests.cpp` checks the ABI against the pinned FidelityFX
SDK 1.1.4 headers. The optional native test in `tests/sr_vk_provider_cases.hpp`
uses the public Vulkan loader and version queries from
[AMD FSR SDK 2.4.0](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/releases/tag/v2.4.0)
([SDK terms](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/docs/license.md)).
The Vulkan loader and upscaler DLLs and the Intel XeSS-SR DLL are separate
local test inputs. The player package excludes these DLLs and game files.
The packaged FidelityFX DX12 runtime is listed above.

The standalone FSR 2 adapters in `sr/fsr2*.hpp` use local declarations of
the public x64 interfaces documented in [FSR 2.0.1](https://github.com/GPUOpen-Effects/FidelityFX-FSR2/tree/v2.0.1/src/ffx-fsr2-api)
through [FSR 2.2.1](https://github.com/GPUOpen-Effects/FidelityFX-FSR2/tree/v2.2.1/src/ffx-fsr2-api)
([MIT license](https://github.com/GPUOpen-Effects/FidelityFX-FSR2/blob/v2.2.1/LICENSE.txt),
Copyright (c) 2022-2023 Advanced Micro Devices, Inc. All rights reserved.)
and AMD's [DX11 backend interface](https://github.com/GPUOpen-Effects/FidelityFX-FSR2-Unity-URP/blob/main/src/patch/0001-fsr-2.2-dx11-backend.patch)
([MIT license](https://github.com/GPUOpen-Effects/FidelityFX-FSR2-Unity-URP/blob/main/LICENSE),
Copyright (c) 2023 Advanced Micro Devices, Inc. All Rights Reserved.).
The Vulkan adapter in `sr/fsr2_vk.hpp` also references the public
[Vulkan backend interface and resource layout](https://github.com/GPUOpen-Effects/FidelityFX-FSR2/tree/v2.2.1/src/ffx-fsr2-api/vk)
in `ffx_fsr2_vk.h` and `ffx_fsr2_vk.cpp` from FSR 2.2.1.

The local Direct3D 11 declarations in `sr/fsr3_abi.hpp` and adapter in
`sr/fsr3_dx11.hpp` reference the FSR 3.1.2 context ABI in
[FidelityFX SDK 1.1.2](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v1.1.2/sdk/include/FidelityFX/host/ffx_fsr3.h)
and the FSR 3.1.4 context ABI in
[FidelityFX SDK 1.1.4](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/c6efa6bf7f2027b3ec94f28578bb5965eabb9e55/sdk/include/FidelityFX/host/ffx_fsr3upscaler.h).
The DX11 interface was checked against
[`ffx_dx11.h`](https://github.com/metarutaiga/FidelityFX-SDK-DX11/blob/2e7f534b589857587a34bc99f58c9a30d58c3e09/FidelityFX/host/backends/dx11/ffx_dx11.h)
and [`ffx_fsr3upscaler.h`](https://github.com/metarutaiga/FidelityFX-SDK-DX11/blob/2e7f534b589857587a34bc99f58c9a30d58c3e09/FidelityFX/host/ffx_fsr3upscaler.h)
from the third-party metarutaiga/FidelityFX-SDK-DX11 fork
(MIT, Copyright (C) 2024 Advanced Micro Devices, Inc.).

A separate Direct3D 11 port pairs FSR 3.1.2 with the shorter SDK 1.0.1
backend interface. The optional `tests/sr_fsr3_dx11_sdk.cpp` fixture includes
that port's `ffx_dx11.h` and `ffx_fsr3.h` and links locally supplied static
libraries into a test DLL. These headers, static libraries and the test DLL
are excluded from the player package.

These standalone FSR interfaces are interoperability references. Nexus
reads the game's descriptors and translates supported calls to DLSS.
No third-party backend implementation was copied into these adapters.
No standalone FSR 2 SDK source, shader bytecode, engine plug-in or game
assets are bundled.

### NVIDIA Maxine Video Frame Generation, Video Super Resolution and TrueHDR

NR Nexus builds packaged with NVIDIA VFX include unmodified Windows x64
components of NVIDIA Maxine VFX 1.3.0.0 from NVIDIA's official
[`nvidia-vfx` 0.2.0.0 package](https://pypi.nvidia.com/nvidia-vfx/).
The source wheel is `nvidia_vfx-0.2.0.0-cp312-abi3-win_amd64.whl`. The package
includes `cudart64_12.dll`, `NVCVImage.dll`, `nvngxruntime.dll`,
`NVVideoEffects.dll`, and `nvVFXVideoFrameGeneration.dll` under
`NR-Nexus/nvidia-vfg/nvvfx/libs`. The VFG model weights are embedded in
the `MODEL_WEIGHT` PE resource of `nvVFXVideoFrameGeneration.dll`.
The same wheel supplies `NR-Nexus/nvngx_vsr.dll` version 1.8.3.0 for Video Super
Resolution. The same wheel supplies `NR-Nexus/nvngx_truehdr.dll` version
1.2.3.0 for NVIDIA TrueHDR. These are proprietary NVIDIA binaries, governed by
the original NVIDIA license agreements and their applicable restrictions and
conditions, not the NR Nexus MIT license. The NVIDIA AI Product-Specific Terms
permit conditional sublicensing and distribution as part of a Customer Product.
Before using the NVIDIA VFX components, review and comply with the enclosed
NVIDIA Software License Agreement and AI Product-Specific Terms. NVIDIA has not
certified or endorsed NR Nexus.

Packages retain the five original documents from the wheel under
`NR-Nexus/licenses/temporal/NVIDIA-VFG/`. They include the NVIDIA Software License
Agreement, [Product-Specific Terms for NVIDIA AI Products](https://www.nvidia.com/content/dam/en-zz/Solutions/license-agreements/enterprise-software/product-specific-terms-for-nvidia-ai-products-5may2025.pdf),
[NVIDIA Open Model License Agreement](https://www.nvidia.com/en-us/agreements/enterprise-software/nvidia-open-model-license/),
`THIRD_PARTY.md`, and `ThirdPartyLicenses_VFX_SDK.txt`. The accompanying
`Notice.txt` contains the attribution for models covered by that agreement.

### NVIDIA DLSS Super Resolution runtime for DLSS SR and Nexus DLAA

The Windows package built from this source includes the unmodified x64
`NR-Nexus/nvngx_dlss.dll` from the
[NVIDIA DLSS SDK v310.9.16](https://github.com/NVIDIA/DLSS/tree/9981c6350dc58c0ce21f024fd65e31e851c31689).
Copyright NVIDIA Corporation. NVIDIA DLSS and NVIDIA NGX are NVIDIA technologies.
The binary is distributed only as part of NR Nexus, under the
[NVIDIA RTX SDKs License](https://github.com/NVIDIA/DLSS/blob/9981c6350dc58c0ce21f024fd65e31e851c31689/LICENSE.txt),
not under the project's MIT license; a copy is included in the package at
`licenses/temporal/NVIDIA-DLSS-SR/LICENSE.txt`. The community DLSS NR runtime
(`NR-Nexus/nvngx_dlssnr.dll`) is a distinct package component, not this SR DLL.

### Optional NVIDIA Optical Flow

Microsoft Direct3D 12 declarations from the NVIDIA Optical Flow SDK 5.0
[public interface headers](https://github.com/kibblerz/DLSS5-Reshade-AIO/tree/09301f5528e619e8b9ec17c257d167e2985f53b0/addon/include)
are adapted into an internal namespace in temporal/nvof.hpp. Exact upstream
header blobs are e6edbbd740d44610630c8c88e949df7504f1ea68 (Common) and
d250d5defd91670c8f62ad7a8b242c64216e38de (Direct3D 12). NVIDIA Corporation's
MIT copyright and permission notice are preserved in that source file.
Nexus loads the installed driver's nvofapi64.dll from Windows System32
only when selected. No NVIDIA Optical Flow SDK binary, model, or driver
is included in the source distribution or add-on package.

### NVIDIA NVAPI display settings, NGX feedback and compute

`temporal/standalone_vfg_display_vrr.hpp` uses the display, read-only foreground frame-limit profile, and device sleep status ABIs from NVIDIA's MIT-licensed public NVAPI
headers at commit `51e5aae4bc40c3ccd3fb7d4dfd94256e7bfc496e`:
[`nvapi.h`](https://github.com/NVIDIA/nvapi/blob/51e5aae4bc40c3ccd3fb7d4dfd94256e7bfc496e/nvapi.h),
[`nvapi_lite_common.h`](https://github.com/NVIDIA/nvapi/blob/51e5aae4bc40c3ccd3fb7d4dfd94256e7bfc496e/nvapi_lite_common.h),
[`NvApiDriverSettings.h`](https://github.com/NVIDIA/nvapi/blob/51e5aae4bc40c3ccd3fb7d4dfd94256e7bfc496e/NvApiDriverSettings.h)
and [`nvapi_interface.h`](https://github.com/NVIDIA/nvapi/blob/51e5aae4bc40c3ccd3fb7d4dfd94256e7bfc496e/nvapi_interface.h).
`driver_game_settings.hpp` uses the DRS profile structures and DLSS-G and
Streamline setting identifiers. During private initialization, Nexus can limit
the dynamic maximum and select local plugins when the game also uses Streamline.
These scoped reads do not change the saved driver profile.
`temporal/dlss_mfg_reflex_sync.hpp` adapts the V1 Reflex Sync parameter
layout and interface ID to limit the maximum multiplier on Streamline's
existing presentation call.
`temporal/dlss_mfg_present.hpp` adapts the D3D12 asynchronous frame marker
layout and interface ID to count completed groups of Present calls.
`temporal/xefg_tensor_kernels.hpp` also uses the D3D12 texture and surface
descriptor ABI from these headers. `sr/driver.hpp` adapts the read-only
NGX override query and its per-process feedback structures to report DLSS
Super Resolution overrides. Nexus supplies the Windows loader and
the physical swap chain adapter.
The loader uses `nvapi64.dll` from the installed NVIDIA driver in Windows
System32. Neither the SDK static library nor the driver DLL is bundled.

```text
SPDX-FileCopyrightText: Copyright (c) 2019-2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
SPDX-License-Identifier: MIT

Permission is hereby granted, free of charge, to any person obtaining a
copy of this software and associated documentation files (the "Software"),
to deal in the Software without restriction, including without limitation
the rights to use, copy, modify, merge, publish, distribute, sublicense,
and/or sell copies of the Software, and to permit persons to whom the
Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
```

### MFG Unlocker batch clock and XeFG Tensor Core kernels

The selectable Nexus software pacing path uses the MFG Unlocker v1.7.3
batch clock in `temporal/unlocker_pacing_meter.h`. Nexus connects the clock
to its staged output queue to time each generated frame and the following
base frame. The source is pinned to
[`753953773d4925bece82f92f191d0747b9973105`](https://github.com/dashdogy/MFG-Unlocker/blob/753953773d4925bece82f92f191d0747b9973105/source/native/xess/sdk_pacing_meter.h).
The optional XeFG accelerator uses the [CUDA kernels and parameter layout](https://github.com/dashdogy/MFG-Unlocker/tree/753953773d4925bece82f92f191d0747b9973105/source/native/xess/cuda)
from that same v1.7.3 revision in `shaders/xefg_tensor/`.
`temporal/xefg_tensor_kernels.hpp` adapts its layer fingerprints, launch
geometry and NVAPI call definitions. Nexus binds those kernels to its
own XeFG context and builds the optional GPU binary locally. The original
SDK supplies the model and weights. No Intel shader program or model data
from MFG Unlocker is included.

Both revisions carry the following [MIT license](https://github.com/dashdogy/MFG-Unlocker/blob/753953773d4925bece82f92f191d0747b9973105/LICENSE).

```text
MIT License

Copyright (c) 2026 Michael Robles

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

### Optional Streamline presentation for XeFG

`temporal/xefg_streamline_host.hpp` and `temporal/xefg_streamline_provider.hpp`
implement a Nexus-owned Streamline session and consume the existing XeFG
output images. Design references include the [RenoDX MFG Unlock host](https://github.com/mavismmg/MFGAdaUnlock-RenoDx/blob/83e1219f95a246db4fe5e43e78c8517b51ac53f4/src/addons/mfgunlock/sl_host.hpp)
([MIT](https://github.com/mavismmg/MFGAdaUnlock-RenoDx/blob/83e1219f95a246db4fe5e43e78c8517b51ac53f4/LICENSE), Copyright (c) 2026 ImDreamt),
the [MFG Unlocker provider](https://github.com/dashdogy/MFG-Unlocker/blob/753953773d4925bece82f92f191d0747b9973105/source/native/xess/d3d12_provider.cpp)
and the [DLSSG for SM86 architecture notes](https://github.com/sdli1995/dlssg_for_sm86/blob/cb1d61005d26d69d525da5f8d639ec9157a28d5c/docs/ARCHITECTURE.md).
No binary from these projects is required.

The Windows package includes the unmodified x64 production runtime from
[NVIDIA Streamline SDK 2.14.16](https://github.com/NVIDIA-RTX/Streamline/releases/tag/v2.14.16)
in `NR-Nexus/streamline/`: `sl.interposer.dll`, `sl.common.dll`,
`sl.dlss_g.dll`, `sl.pcl.dll`, `sl.reflex.dll`, and `nvngx_dlssg.dll`.
Streamline is covered by its MIT license; DLSS-G is provided only as part
of NR Nexus for compatible NVIDIA GPU systems under the NVIDIA RTX SDK
license, not under the project MIT license. The SDK's original license,
third-party, DLSS and Reflex notices are included alongside the DLLs.
`host/xefg-streamline-lock.json` pins the archive, DLLs and notices.
The package does not contain developer tooling or debug libraries.

The package also contains `NR-Nexus/xefg_cuda_layers.fatbin`,
device code compiled from the MIT-licensed CUDA source credited above
with the compiler identified in `host/xefg-tensor-lock.json`. The CUDA
Toolkit, driver, compiler and CUDA runtime DLLs are not included.

### Ada (RTX 40) DLSS-G / Streamline multiplier unlock profiles

`temporal/nvidia_streamline_unlock.hpp` is an independent compatibility
implementation that rewrites in-memory decisions in NVIDIA DLSS-G providers
and Streamline DLSS-G plugins on Ada (RTX 40) systems: the provider architecture
compares and frame-count validator, the Ada temporal midpoint PTX weights, and
the plugin's compiled frame-count ceiling. It pins verified local builds
(DLSS-G 310.9.16 SDK/OTA, 310.9.0 OTA, 310.7.129 OTA; Streamline
2.14.16/2.14.0/2.12.129/2.11.0) and admits other builds only through the
reviewed structural contract; DLSS-G 310.1-310.6 has no multi-frame count gate
and is not patched. The technique, the exact profile constants and the
structural/version boundaries follow the public work of
[dashdogy/MFG-Unlocker](https://github.com/dashdogy/MFG-Unlocker/tree/14215c6298733dfbde3e5a536b863e9da462e0da)
([MIT](https://github.com/dashdogy/MFG-Unlocker/blob/14215c6298733dfbde3e5a536b863e9da462e0da/LICENSE),
Copyright (c) 2026 Michael Robles) and
[mavismmg/MFGAdaUnlock-RenoDx](https://github.com/mavismmg/MFGAdaUnlock-RenoDx/tree/9376e5839b6cb8aacc0f1566787e0f333f9c75d7)
([MIT](https://github.com/mavismmg/MFGAdaUnlock-RenoDx/blob/9376e5839b6cb8aacc0f1566787e0f333f9c75d7/LICENSE),
Copyright (c) 2026 ImDreamt); the complete MIT license texts appear above.
This implementation is original: PE identity and executable-code hash checks,
module lifecycle, descriptor scanning, fatbin reconstruction, rollback and
logging are written for Nexus, and neither project's source, binaries or
runtime assets are bundled or invoked. The SDK and driver OTA provider copies
are matched only by their verified identities; NVIDIA binaries remain under
their own licenses and are not modified on disk.

### Pre-Ada (RTX 20/30) DLSS-G provider kernel preparation

`temporal/nvidia_pre_ada/ampere/` vendors the MIT-licensed provider
preparation headers from
[nefh/MFGAmpereUnlock-RenoDx](https://github.com/nefh/MFGAmpereUnlock-RenoDx)
as distributed in
[mavismmg/MFGAdaUnlock-RenoDx](https://github.com/mavismmg/MFGAdaUnlock-RenoDx/tree/9376e5839b6cb8aacc0f1566787e0f333f9c75d7)
(`src/addons/mfgunlock/ampere`, source revision noted in each file as
`3c70c8b`). The files retarget the DLSS-G provider's sm_89 PTX payloads to
sm_86/sm_75 for the driver's JIT, hide the superseded cubins, select the
structural PTX endpoint, lower the provider minimum architecture and rebuild
the temporal interpolation kernel from its own parameter. Nexus changes are
limited to routing the optional log observer instead of ReShade logging,
removing the unused ReShade compatibility include and exposing a per-provider
rollback entry point (`RestoreProvider`). The accompanying
`temporal/nvidia_pre_ada_admission.hpp` adds Nexus's own Detours admission
hooks and policy; the runtime admission sequence follows the same reference
project's pre-Ada work. The full MIT license for the vendored headers:

```text
MIT License

Copyright (c) 2026 ImDreamt
Copyright (c) 2026 mavismmg
Copyright (c) 2026 nefh

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## Controller input prompts
- [Microsoft GameInput 4.1.327](https://www.nuget.org/packages/Microsoft.GameInput/4.1.327): the unmodified MIT-licensed API v4 header is in `third_party/gameinput/GameInput.h`; Nexus adapts the public GameInput slot/identity and installed-runtime lookup for its plug-in deployment. The unchanged, signed redistributable is governed by Microsoft's separate redistributable terms and is not committed to source.
- [Kenney Input Prompts](https://kenney.nl/assets/input-prompts), CC0 1.0: original 1.5A white outline SVG paths and whole-controller silhouettes for Xbox 360/One/Series, PlayStation 4/5, Switch Pro, Switch 2 Pro and Joy-Con. The offline generator (`tools/generate-controller-glyphs.py`) converts the official vector geometry, preserving holes and source proportions, into `ui/controller_kenney_geometry.hpp`; source file hashes are recorded in `ui/controller_kenney_source.json`. Nexus renders these through its existing ImGui draw list and retains its own hand-drawn theme; no third-party runtime, font or texture dependency is distributed.

- Controller device identity: selected XInput extended-capability layout and USB VID/PID values adapted from [SDL](https://github.com/libsdl-org/SDL), zlib license (full notice retained in `ui/controller_devices.hpp`). GameInput v0 remains an optional system runtime obtained from Windows. The official signed GameInput v4 redistributable (version 4.1.327, pinned in host/gameinput-lock.json) is distributed with its original notices; SDL is not bundled.

## NR Nexus Manager
- The portable WPF Manager uses the Windows .NET Framework; it does not redistribute the Framework. It can retrieve the pinned original [PowerShell 7.6.11 x64 zip](https://github.com/PowerShell/PowerShell/releases/tag/v7.6.11), under its included MIT license and third-party notices, and keeps the unmodified runtime in its private cache. It does not install PowerShell system-wide.
- Official Full Add-on ReShade Setup and any needed legacy compatibility libraries are acquired separately at install time, with their original vendor identity and notices; the Manager EXE embeds the Nexus installation engine and compatibility facts, not these third-party vendor binaries or their models.
- Optional live RHI manifest metadata is read from its official [GPL-3.0 source](https://github.com/RankFTW/RHI/blob/main/LICENSE). No RHI implementation or cached database snapshot is included in the Manager distribution. Store artwork is not bundled. See [Manager documentation](distribution/installer/README.md).
