# Portable PresentMon collector

The add-on starts this x64 process only while its monitor needs data. It uses
Intel [PresentMon v2.6.1](https://github.com/GameTechDev/PresentMon/tree/v2.6.1/PresentData)
directly, not its Windows service. It writes only to stdout: no ETL, CSV, driver
installation, runtime downloads, or environment changes. Windows must grant the
caller ETW session access. Access denied is a reported status, not a request to
elevate the game.

From PowerShell 7 with Git and the x64 Visual C++ Build Tools:

~~~powershell
./tools/presentmon/build.ps1 -OutputDirectory ./build/Release/NR-Nexus/monitor
~~~

For the unchanged collector, `released-collector.lock.json` identifies the
previous official binary by its source/build input hashes and archive/EXE
SHA-256. Ordinary and DEV builds reuse that exact collector, including its
published verification hash. If the inputs change, the builder compiles the
collector normally. Refresh the released-collector lock after publishing a
changed collector. An explicit `-SourceCache` or `-VerifyWriterMatch` requests
an independent source build.

The source builder fetches only files from the exact commit in `upstream.lock.json`,
verifies each SHA-256 and patches a private staging copy. Supply `-SourceCache`
for an already populated offline cache with that directory structure. The CRT
is statically linked. Distribute the helper with the upstream license and
project third-party notices.

### Capture and replay

~~~text
nexus-presentmon.exe --pid PID [--pcl]
nexus-presentmon.exe --etl capture.etl --pid PID [--pcl]
~~~

A live sampler owns a uniquely named session; closing its stdin pipe, sending any
byte on that pipe, or losing the target process ends it. Replay uses only the
named ETL file, never opens the (historic) PID or starts a live session. An ETL
with an unlocated loss reports that loss rather than reporting a complete window.
To test concurrent same-PID samplers, stdin/target shutdown and session cleanup:

~~~powershell
./tools/presentmon/test-lifetime.ps1 -Executable ./build/Release/NR-Nexus/monitor/nexus-presentmon.exe
~~~

For a regression trace, run `python -B tools/presentmon/test-replay.py --help`. It checks protocol ordering, unique submissions, and optionally the exact per-plane scan IDs and QPC values against an independent receipt.
Use `--max-publish-age-ms 450` on a continuous, loss-free regression trace to
check incremental availability on its ETW event clock. The check excludes the
forced end-of-file drain and requires at least 90% of display records before
that drain. Realtime ETW buffers have a one-second flush interval in addition
to the event-clock settlement time. An independently settled native receipt
can be published after 250ms; an unresolved earlier submission or incomplete
marker batch keeps its own chain ordered until settlement or the two-second
deferral deadline. When a newer settled display on that chain is already
witnessed, a still-unresolved prefix can be finalized as unknown after 500ms,
without manufacturing a missing display or a generation phase. A consumer
still rejects observations that actually arrive too late.

The input marker option affects latency sampling only. Output markers can identify
a complete NVIDIA batch in either mode. No frame type is assigned merely because a
game requested generation, or because the OS reported no frame type.

The collector does not track GPU execution. It therefore omits the upstream
monitor-wait queue event and avoids decoding unrelated GPU queue submissions
and completions. Display, compositor and driver providers remain available:
their evidence can come from another process or a kernel thread. The Nexus
writer's own user-mode provider is scoped to the monitored process when ETW
supports that scope, with the original subscription as fallback. Verify the
actual provider enable state with `test-provider-scope.ps1 -Executable <path>
-WorkDirectory <project-tmp-directory>`; the CPU-only fixture tests both an
already registered and a later registered target provider, plus an unrelated
process. Run it when no other session enables the Nexus writer.

### Pipe protocol (NPM1)

ASCII, LF-terminated, decimal integers. Only the requested PID is emitted; a
consumer must still identify its swapchain. Each P is immediately followed by
its indicated number of D records.

~~~text
NPM1 HELLO frequency pid
NPM1 STATUS ready|denied|failed|lost|ended code_or_lost_count
NPM1 P chain present_start_qpc S|D|U display_count hwnd present_mode [pcl_token simulation_start_qpc tagged_input_qpc]
NPM1 D chain present_start_qpc display_qpc B|G|R|U input_qpc raw_type H|O source layer present_id token phase count os_qpc
~~~

* P: shown, discarded or unknown. Unknown outcome is not a discarded frame.
  With PCL enabled, an optional timing tuple identifies the exact simulation
  for a bracketed Present (input 0 means no matched ping). The dashboard uses
  mean input-to-simulation time once per ping plus mean simulation-to-OS-flip
  time across actual displayed phases; a ping on a discarded frame extends to
  the next attributable displayed simulation. Both populations must exist
  within the rolling four-second window. The independent input-to-physical-base
  median remains a diagnostic, not the dashboard PC latency.
  HWND 0 and mode 0 mean unavailable. Multiple swapchains are not added together.
* D: actual application frame, generated, repeated, or unknown. The raw type
  retains the PresentData enum. A nonzero token and 1-based phase come from a
  full, same-thread NVIDIA output-marker batch whose native DXGI calls were
  individually enclosed and successful. An ordinary Present is not a generation
  group, and an untyped frame is not assumed to be an application frame.
* An independent Nexus software writer may append five decimal fields after
  `os_qpc`: `writer_role source_epoch source_sequence source_phase backend`.
  Role 1 is base (phase 0); role 2 is generated (positive phase). Backend 1 is
  independent VFG software; backend 2 is independent XeSS software; backend 3
  is a strictly identified independent XeSS SDK relay submission. The
  collector requires the provider's actual physical chain and exactly one
  successful, same-PID/TID DXGI call enclosed in its measured call interval.
  Separate OS display evidence still determines whether it was shown.
  Contradictory roles remain unknown; the raw PresentData type and writer
  evidence remain separate. Writer roles do not supply a complete SDK group
  count or PCL. `build.ps1 -VerifyWriterMatch` runs the CPU matching tests.
* H: the actual adapter, source, layer and scan ID were linked through
  kernel events; `FrameQPCTime` comes from the matching VSync frame number.
  O: OS/driver/compositor timing, including corrected driver scheduling or a
  matching sync-DPC notification. These endpoints are not interchangeable with
  whole-refresh timing or light measured at a pixel. `os_qpc` preserves the
  separate OS-side timeline when available; zero means missing.
* Source/layer/ID are -1 when unavailable; -2 source/layer indicates ambiguous
  attribution. A missing latency value is 0. Input time is emitted only for
  an unambiguous single sender, an associated input echo and the final base
  phase of a verified batch on the hardware timeline. It is not NVIDIA overlay
  latency. A subscriber must verify display-phase coverage before aggregating
  a batch or publishing its physical base-frame latency.

During realtime capture a periodic `NPM1 TIMING` record reports the collector's
QPC clock, latest processed event watermark, latest emitted display timestamp,
oldest native/marker-deferred submission start (or zero), count of explicit
own-session flush attempts and the last flush's Win32 result. These are
transport diagnostics, not frame samples. When the processed watermark is
more than 500ms behind the live clock, the controller requests a flush on its
own ETW session, at most once per 250ms. The event timestamps and consumer
freshness limits are unchanged.

The game-side subscription supplies a unique trace GUID. If its collector exits unexpectedly, only the matching process/GUID session is retired. Run `tests/run-presentmon-session.ps1 -RealCollector <path-to-packaged-helper>` with ETW access to exercise forced collector exit alongside two independent subscribers.
