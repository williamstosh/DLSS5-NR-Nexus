// SPDX-License-Identifier: MIT
// CPU-only evidence fixtures. No ETW session, process or window is opened.
#include "source_capture.hpp"
#include "scan_timing.hpp"

#include <cassert>
#include <string_view>

int main() {
  using namespace nexus;

  assert(std::string_view(ScanTimingFields({}).data()) ==
         " end=0 call_tid=0 call_ok=0 call_ambiguous=0 driver_tid=0 driver_completed=0"
         " packet_qpc=0 window_qpc=0 independent_qpc=0 flip_qpc=0");
  NativeReceipt timing{};
  timing.ok = true;
  timing.call_tid = 12;
  timing.driver_tid = 34;
  timing.end = 4294967297ull;
  timing.packet_qpc = timing.end + 1;
  timing.window_qpc = timing.driver_completed = timing.end + 2;
  timing.independent_qpc = timing.end + 3;
  timing.flip_qpc = timing.end + 4;
  assert(std::string_view(ScanTimingFields(timing).data()) ==
         " end=4294967297 call_tid=12 call_ok=1 call_ambiguous=0 driver_tid=34 driver_completed=4294967299"
         " packet_qpc=4294967298 window_qpc=4294967299 independent_qpc=4294967300 flip_qpc=4294967301");
  timing.call_ambiguous = true;
  timing.call_tid = timing.driver_tid = UINT32_MAX;
  timing.end = timing.packet_qpc = timing.window_qpc = timing.driver_completed = UINT64_MAX;
  timing.independent_qpc = timing.flip_qpc = UINT64_MAX;
  const auto full = ScanTimingFields(timing);
  assert(std::string_view(full.data()).find(" call_ambiguous=1 ") != std::string_view::npos);
  assert(std::string_view(full.data()).ends_with(" flip_qpc=18446744073709551615"));

  DxgiWindows windows;
  windows.Object(12, 42, 7, 10);
  assert(!windows.Snapshot(42, 9).hwnd && !windows.Snapshot(43, 11).hwnd);
  const auto object = windows.Snapshot(42, 11);
  assert(object.hwnd == 7 && object.created == 10);
  windows.Object(12, 42, 8, 12);
  assert(!windows.Snapshot(42, 13).hwnd);
  windows.Object(10, 42, 9, 14);
  assert(windows.Snapshot(42, 15).hwnd == 9);
  windows.Object(11, 42, 9, 16);
  assert(!windows.Snapshot(42, 17).hwnd && object.hwnd == 7);

  NativeReceipt call{};
  call.ok = true;
  call.end = 60;
  call.call_tid = 1;
  assert(!Submitted(call));
  const auto missing = ResolveSource(call, {}, false);
  assert(missing.result == 'U' && !missing.hwnd && !missing.stamp);
  assert(!PresentationWindow(call, 0) && PresentationWindow(call, 17) == 17);
  call.object = object;
  assert(PresentationWindow(call, 0) == 7 && !PresentationWindow(call, 9));
  assert(ResolveSource(call, {}, false).result == 'U');
  call.object = {};

  SourceObservation driver{};
  driver.hwnd = 7;
  driver.displayed = 90;
  driver.mode = 3;
  const auto deferred = ResolveSource(call, driver, false);
  assert(deferred.result == 'S' && deferred.timeline == 'O' && deferred.hwnd == 7);
  assert(deferred.os == 90 && deferred.stamp == 90 && deferred.source == -1);
  assert(ResolveSource(call, {.discarded = true}, false).result == 'D');
  assert(ResolveSource(call, driver, true).result == 'U');
  call.ok = false;
  assert(ResolveSource(call, driver, false).result == 'U');
  call.ok = true;

  call.packet_context = 8;
  call.packet_type = 3;
  call.direct = true;
  call.direct_source = call.source = 2;
  call.seq = 5;
  call.n_packets = call.n_windows = 1;
  call.kernel_ok = true;
  call.hwnd = 7;
  call.packet_qpc = 30;
  call.window_qpc = 45;
  assert(Submitted(call) && !Verified(call));
  assert(ResolveSource(call, driver, false).timeline == 'O');
  call.n_flips = 1;
  call.flip_qpc = 65;
  call.whole = 99;
  call.scan = 92;
  call.plane = {4, 2, 1};
  assert(Verified(call));
  const auto verified = ResolveSource(call, driver, false);
  assert(verified.timeline == 'H' && verified.stamp == 99 && verified.os == 92);
  assert(verified.source == 2 && verified.layer == 1);
  const auto interrupted = ResolveSource(call, driver, false, false);
  assert(interrupted.result == 'U' && interrupted.hwnd == 7 && !interrupted.stamp);
  assert(ResolveSource(call, driver, true).result == 'U');
  assert(ResolveSource(call, {.hwnd = 9}, false).result == 'U');
  assert(ResolveSource(call, {.conflict = true}, false).result == 'U');
  call.end = 20;
  assert(!Submitted(call) && !Verified(call));
  SourceObservation delayed{};
  call.object = object;
  call.driver_tid = 4;
  assert(ResolveSource(call, delayed, false).result == 'U');
  assert(!DriverOwnsCall(call, 1, 5, 8, 45));
  assert(!DriverOwnsCall(call, 4, 4, 8, 45));
  assert(!DriverOwnsCall(call, 4, 5, 9, 45));
  assert(!DriverOwnsCall(call, 4, 5, 8, 44));
  assert(DriverOwnsCall(call, 4, 5, 8, 45));
  call.driver_completed = 45;
  assert(ResolveSource(call, delayed, false).timeline == 'H');
  assert(Verified(call) && call.end == 20);
  call.mpo_id = 35;
  assert(DriverPlaneMatches(call, 2, 1, 35) && !DriverPlaneMatches(call, 2, 1, 36));
  assert(!DriverPlaneMatches(call, 2, 0, 35) && !DriverPlaneMatches(call, 3, 1, 35));
  assert(ResolveSource(call, {.source = 2, .layer = 1, .id = 36}, false).result == 'U');
  call.binding_conflict = true;
  assert(!Verified(call) && !DriverOwnsCall(call, 4, 5, 8, 45));
  call.binding_conflict = false;
  call.driver_completed = 46;
  assert(!Verified(call));
  call.driver_completed = 45;
  call.object.hwnd = 8;
  assert(!DriverOwnsCall(call, 4, 5, 8, 45));
  assert(ResolveSource(call, delayed, false).result == 'U');
  call.object = object;
  call.context_conflict = true;
  assert(ResolveSource(call, driver, false).result == 'U');
}
