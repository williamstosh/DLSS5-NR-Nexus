# Portable PresentMon collector

The add-on starts this x64 process only while its monitor needs data. It uses
Intel [PresentMon v2.6.1](https://github.com/GameTechDev/PresentMon/tree/v2.6.1/PresentData)
directly, not its Windows service. It writes telemetry to stdout and optional
diagnostics to stderr. The sidecar creates no ETL or CSV, installs no drivers,
downloads no runtimes and leaves the environment unchanged. Windows must grant the
caller ETW session access. Access denied is a reported status, not a request to
elevate the game.

From PowerShell 7 with Git and the x64 Visual C++ Build Tools:

~~~powershell
./tools/presentmon/build.ps1 -OutputDirectory ./build/Release/NR-Nexus/monitor
~~~

For the unchanged collector, `released-collector.lock.json` identifies the
previous official binary by its source/build input hashes and archive/EXE
SHA-256. Default builds can reuse that exact collector, including its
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
nexus-presentmon.exe --pid PID [--pcl] [--diagnose-scan]
nexus-presentmon.exe --etl capture.etl --pid PID [--pcl] [--diagnose-scan]
~~~

A live sampler owns a uniquely named session; closing its stdin pipe, sending any
byte on that pipe in a standalone command-line capture, or losing the target
process ends it. Private add-on children optionally negotiate board-power
subscriptions through stdin; the original pipe closing/target shutdown still
ends them. Replay uses only the
named ETL file, never opens the (historic) PID or starts a live session. An ETL
with an unlocated loss reports that loss rather than reporting a complete window.

### Optional board power

The add-on negotiates optional NPM1 HC 1, then sends a small NPM1 HQ
subscription carrying the selected adapter LUID and revision. NPM1 H records
carry state, timestamp, sampling window, provider, scope and integer milliwatts.
Only current real board power appears as watts; chip or module scope, unmatched
adapters and missing/outdated samples do not appear as zero. Frame records
remain independently readable by an older collector or without hardware data.
The worker samples approximately once a second when a visible layout needs it;
it waits when not requested. It uses driver-installed NVML, ADLX or Intel
Graphics Control Library APIs only on the actual matching graphics device.
See [provider-sources.md](provider-sources.md) and the original provider
licenses. No proprietary runtime is included. The helper uses the existing
private process lifetime.

### DXGI window and driver attribution

Both builds request DXGI swap-chain creation, deletion and existing-object
events. An object can identify a window even when the driver submits on
another thread. Bindings apply from the observation onward and stop at
deletion, address reuse or trace loss. A binding alone supplies no display
time or frame role. The monitor still selects its registered native output
or a unique displayed chain on the requested window.

For a deferred submission the collector checks the DXGI call, driver thread,
queue sequence, graphics context and successful kernel window receipt before
PresentData retires its temporary keys. A competing newer call or a conflicting
window invalidates the association. The separate kernel endpoint never
replaces the application's DXGI return. H still requires a matching physical
scan. The collector preserves the OS endpoint for mixed timelines and applies
the same SDK, writer and input checks as for same-thread submissions.

### Source display handoff diagnostics

Build the diagnostic executable separately with `build.ps1 -DevControl`.
To audit a Carrier handing display ownership back to a game, pass both
`--source-pid GAME_PID` and `--source-output ABSOLUTE_PATH.npm1` in addition
to the normal `--pid CARRIER_PID`. The two PIDs must differ. Use a new local
file for each capture. An existing file is never overwritten. The two streams
share one ETW session and one QPC clock. The ordinary build rejects these
options. Omitting them leaves stdout as the sole NPM1 stream.

For a direct game with no Carrier, use `--pid GAME_PID --source-primary
--source-output ABSOLUTE_PATH.npm1`. This alternative to `--source-pid`
preserves the ordinary stdout stream and writes a separate, role-free record
for the same PID. Both streams describe the same
application. Never sum their display counts.

The separate file identifies the source PID in its own HELLO. Its ready
status is flushed before the primary handshake. Keep the file local and
check for loss, process identity, HWND, chain and capture interval before
counting frames. Each source P requires a non-test DXGI call that completed
successfully. PresentData can supply a mode, a window and an OS timestamp
even when the driver submits on another thread. A missing mode or HWND is
zero. The source exports no SDK batch, input or writer association and the
frame type stays unknown. Use only H records with the expected window for
whole refreshes. O is OS timing, D on a P row means discarded, and U means
unresolved. Interrupting the live settlement interval leaves the call U.
The application's process handle stays open during a live capture. The
collector does not follow a replacement game or switch PIDs.

At shutdown stderr contains one `NPM1-SOURCE` summary for the chosen PID.
Compare DXGI starts, stops and unambiguous successes (`dxgi`, `completed`, `ok`)
with calls that have kernel evidence (`packets`, `windows`, `submitted`).
PresentData totals include events with a separate driver thread, decoded
HWND, display, loss or no pending DXGI match (`driver_thread`, `pm_hwnd`,
`pm_shown`, `pm_lost`, `unmatched`). Object counts are `create`, `rundown`,
`destroy` and calls with a window at start (`bound`). Compare off-thread
window events (`driver_windows`) with active candidates (`driver_current`),
validated queue links (`driver_verified`), stale matches and conflicts
(`driver_stale`, `driver_conflict`). The final four counts cover source rows
only. A positive DXGI or PresentData count alone cannot establish scan-out.

For CPU evidence tests, compile `test-source.cpp` as C++20 with assertions
enabled and run it from a disposable build directory. The test covers
deferred submission, missing evidence, interrupted settlement, physical
receipts, conflicting windows, duplicate ownership and formatting of missing
and full-width diagnostic timestamps without starting ETW.

For offline verification, `test-source.ps1 -Executable DEV_EXE -Etl TRACE
-TargetPid CARRIER_PID -SourcePid GAME_PID` compares the primary output
byte for byte with the same replay without the additional stream. It
checks every source H against single-PID replay. Add `-ExpectHardware` for
a known set of whole refreshes, `-ExpectNoSource` for an absent DXGI source,
or `-ReferenceExecutable REGULAR_EXE` to compare against the ordinary build.

### Live session checks

To test concurrent same-PID samplers, stdin/target shutdown and session cleanup:

~~~powershell
./tools/presentmon/test-lifetime.ps1 -Executable ./build/Release/NR-Nexus/monitor/nexus-presentmon.exe
~~~

For a regression trace, run `python -B tools/presentmon/test-replay.py --help`. It checks protocol ordering, unique submissions, and optionally the exact per-plane scan IDs and QPC values against an independent receipt.
Use `--max-publish-age-ms 450` on a continuous, loss-free regression trace to
check incremental availability on its ETW event clock. The check excludes the
forced end-of-file drain and requires at least 90% of display records before
that drain. Realtime ETW buffers have a one-second flush interval in addition
to the event-clock settlement time. Between buffer callbacks, the collector
checks decoded receipts after a multi-plane VSync event if at least 125 ms
of event time have passed since the last check. This does not request extra
ETW flushes or change the settlement criteria. An independently settled native receipt
can be published after 250ms; an unresolved earlier submission or incomplete
marker batch keeps its own chain ordered until settlement or the two-second
deferral deadline. When a newer settled display on that chain is already
witnessed, a still-unresolved prefix can be finalized as unknown after 500ms,
without manufacturing a missing display or a generation phase. A consumer
still rejects observations that actually arrive too late.

For unresolved output on a known window, use `--diagnose-scan` and redirect
stderr to a file. Each `NPM1-SCAN` line maps to a P record by swapchain and
Present start QPC. `pm=0` marks a placeholder awaiting PresentData, while
`submitted` records successful native submission. The `object` flag indicates
a window binding at DXGI start. The `driver`, `driver_verified` and
`binding_conflict` flags distinguish a deferred candidate from a validated
driver submission or conflicting evidence. The independent flip,
MMIO, plane, fence, sync and ID counts show which kernel events linked to
the submit sequence. Only `verified` reports acceptance by the native
fallback. An unmatched submission alone stays unknown. `NPM1-SCAN-TOTAL`
summarizes the target process at exit. Its `lost` counts PresentData events
marked lost, distinct from ETW loss on stdout. `NPM1-SCAN-KERNEL` reports
event availability by ID and version across the session, including other
processes. `NPM1-SCAN-COMPOSITOR` reports DWM detection, cumulative dequeued
and shown counts for DWM itself, and the pending composition tokens and
deferred queue state at shutdown. A DWM Present does not establish that
the target was displayed. Diagnostic output is opt-in and does not change NPM1.

With a `-DevControl` collector, `--diagnose-scan` also appends raw timing
fields to each target `NPM1-SCAN` line on stderr. For a Carrier startup run,
set `NR_NEXUS_DIAGNOSE_SCAN=1` in the test process and read
`startup/presentmon.log`. Match by swapchain and Present start QPC. Use
`end` only for a successful, unambiguous DXGI call (`call_ok=1`,
`call_ambiguous=0`, `end >= start`). `call_tid` identifies the caller.
A deferred `driver_tid` can submit after that return. `driver_completed`
is its matched kernel Present event. `packet_qpc`, `window_qpc`,
`independent_qpc` and `flip_qpc` describe the associated queue packet,
window, independent flip and flip notification. Times are QPC ticks.
Zero timestamps or thread IDs mean missing evidence. Use the existing
ownership and verification flags before attributing a scan. The extra
fields do not change the source stream, filtering or release diagnostics.

Use `test-replay.py --diagnose-scan` on a saved trace to check individual
receipts and verify identical output with diagnostics disabled. Add
`--expect-unresolved` only for a negative fixture where every Present must
remain unknown.

### Check which process reached the display

For a protected Carrier capture, set `NR_NEXUS_DIAGNOSE_SCAN=1` and
`NR_NEXUS_TEST_KEEP_RAW=1` only in the test process. Use the Reflex trace
option (`-Reflex` for Xonotic). This enables additional filtered graphics
events in the owned ETL session with a 256 MiB limit. The unmodified capture,
including a failed one, can then be examined offline.

~~~powershell
./tools/presentmon/scan-ownership.ps1 -CaptureDirectory <run>/carrier-capture -Executable <monitor>/nexus-presentmon.exe
~~~

The script checks the ETL hash, clock, loss status and bound source and
Carrier identities. It tracks a direct MMIO flip through its submitting
thread and window. For an independent flip the graphics context and submit
sequence must both match. The flip notification can run on a different
thread or in another process. A submit number reused by two queues does
not establish ownership. `reused_sequences` counts these overlaps. The
collector also checks the packet type, context and target source before
using a native scan as evidence for a DXGI call. A direct MMIO packet needs
its own preceding kernel flip on the submitting thread.

`whole_refreshes_in_capture` counts only the first matched whole refresh
for a plane and present ID whose `FrameQPCTime` lies inside the requested
capture. Other counters cover the retained ETL, including its edges. This
direct-scan check cannot identify an application's contribution to a DWM
composition. The regular Carrier measurement additionally requires its
successful calls within one stable output interval. The two counts can
therefore differ at capture boundaries. Neither count measures input latency.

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
* A physical writer may append five decimal fields after `os_qpc`, in order
  `writer_role source_epoch source_sequence source_phase backend`.
  Role 1 is base (phase 0) and role 2 is generated (positive phase).
  Backends 1 and 2 identify independent VFG and XeSS software writers.
  Backend 3 identifies a verified independent XeSS SDK relay submission.
  Backend 4 identifies an AMD FidelityFX D3D12 presentation. It requires
  a source epoch and sequence from the SDK frame ID, one composition callback
  and the same output buffer on the presenting thread. For FFX 1.1.4 the
  writer assigns phase 0 to a base and 1 to the single interpolation. A missing
  callback, ambiguous composition or buffer mismatch leaves the role unknown
  unless another source provides it.
  Backend 5 identifies a direct Carrier base (phase 0). Its epoch is the
  Carrier display epoch and its sequence identifies the selected source
  frame. The live output registration and FG route must be stable across
  the call. Hidden, edited or redrawn frames and temporal frontends cannot
  use this path.
  Backend 6 identifies a Carrier base from the sole non-FG DX12 presenter
  used for Present SR, VSR or HDR. Its writer surrounds the inner physical
  call. The live frontend registration and the source generation must match
  the owner of that chain. The same epoch, sequence and visibility rules
  apply. This role says nothing about which filters ran successfully.
  Concurrent presents on the output chain disqualify either Carrier writer.
  An SDK batch or a physical FG provider retains its own attribution.
  The collector requires the writer's
  actual physical chain and exactly one successful, same-PID/TID DXGI call
  enclosed in its measured call interval.
  Separate OS display evidence still determines whether it was shown.
  Contradictory roles remain unknown. The raw PresentData type and writer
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
