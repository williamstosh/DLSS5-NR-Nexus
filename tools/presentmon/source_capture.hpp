// SPDX-License-Identifier: MIT
#pragma once

#include "native_receipt.hpp"

#include <map>
#include <utility>

namespace nexus {

// A delayed driver submission may have an OS observation without ever
// producing a kernel packet on the thread that called DXGI Present.
struct SourceObservation {
  uint64_t hwnd{}, displayed{};
  int64_t source = -1, layer = -1, id = -1;
  int mode{};
  bool discarded{}, conflict{}, decoded{};
};

struct SourceOutcome {
  char result = 'U', timeline = 'O';
  uint64_t hwnd{}, stamp{}, os{};
  int64_t source = -1, layer = -1, id = -1;
};

inline SourceOutcome ResolveSource(const NativeReceipt& r, const SourceObservation& pm, bool also_primary, bool settled = true) {
  SourceOutcome out;
  out.hwnd = PresentationWindow(r, pm.hwnd);
  if (WindowConflict(r, pm.hwnd) || r.binding_conflict || (r.driver_tid && !r.driver_completed)) return out;
  if (!settled || also_primary || pm.conflict || r.call_ambiguous || !r.ok) return out;
  if (Verified(r) && (pm.source < 0 || DriverPlaneMatches(r, pm.source, static_cast<uint32_t>(pm.layer), pm.id > 0 ? pm.id : 0))) {
    out.os = r.corrected ? r.corrected : r.scan;
    out.stamp = r.whole ? r.whole : out.os;
    out.timeline = r.whole ? 'H' : 'O';
    out.source = r.source;
    out.layer = std::get<2>(r.plane);
    if (r.mpo_id) out.id = static_cast<int64_t>(r.mpo_id);
  } else if (pm.displayed && !r.ambiguous && !r.context_conflict) {
    out.stamp = out.os = pm.displayed;
    out.source = pm.source;
    out.layer = pm.layer;
    out.id = pm.id;
  } else if (pm.discarded) {
    out.result = 'D';
  }
  if (out.stamp) out.result = 'S';
  return out;
}

}  // namespace nexus

#if defined(NR_NEXUS_DEV_CONTROL)
#include "native_scan.hpp"

#include <fcntl.h>
#include <io.h>

#include <algorithm>
#include <cstdio>
#include <string_view>

namespace nexus {

bool ConflictingDirectFlip(const PresentEvent& p, const NativeReceipt& r);

// The source stream is intentionally DXGI-only. No guessed frame role,
// process name, window title, marker, input or controller state is exported.
class SourceCapture {
 public:
  SourceCapture() = default;
  SourceCapture(const SourceCapture&) = delete;
  SourceCapture& operator=(const SourceCapture&) = delete;
  ~SourceCapture() {
    if (wire_) std::fclose(wire_);
    if (source_process) CloseHandle(source_process);
  }

  static bool ValidPath(std::wstring_view path) {
    return path.size() > 8 && ((path.front() >= L'A' && path.front() <= L'Z') ||
           (path.front() >= L'a' && path.front() <= L'z')) && path[1] == L':' &&
           (path[2] == L'\\' || path[2] == L'/') && path.find(L':', 2) == path.npos && path.ends_with(L".npm1");
  }

  bool Start(const wchar_t* path, bool replay) {
    if (!source_pid) return true;
    if (!replay) {
      source_process = OpenProcess(SYNCHRONIZE, FALSE, source_pid);
      if (!source_process || WaitForSingleObject(source_process, 0) != WAIT_TIMEOUT) return false;
    }
    // CREATE_NEW also protects a preexisting primary output (or a link to
    // one) from being truncated. Only grant concurrent read access.
    const HANDLE file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    const auto descriptor = _open_osfhandle(reinterpret_cast<intptr_t>(file), _O_WRONLY | _O_BINARY | _O_NOINHERIT);
    if (descriptor < 0) {
      CloseHandle(file);
      return false;
    }
    wire_ = _fdopen(descriptor, "wb");
    if (!wire_) {
      _close(descriptor);
      return false;
    }
    std::setvbuf(wire_, nullptr, _IOFBF, 16384);
    return true;
  }

  void Hello() {
    if (wire_) std::fprintf(wire_, "NPM1 HELLO %llu %lu\n", frequency, source_pid);
  }

  void Status(const char* code, uint64_t value) {
    if (!wire_) return;
    std::fprintf(wire_, "NPM1 STATUS %s %llu\n", code, value);
    Flush();
  }

  bool Finish() {
    if (!wire_) return true;
    for (const auto& [key, r] : source_scan.native) Count(r);
    const auto& s = totals_;
    std::fprintf(stderr,
        "NPM1-SOURCE pid=%lu dxgi=%llu completed=%llu ok=%llu packets=%llu windows=%llu submitted=%llu"
        " pm=%llu pm_lost=%llu driver_thread=%llu pm_hwnd=%llu pm_shown=%llu unmatched=%llu"
        " create=%llu rundown=%llu destroy=%llu bound=%llu driver_windows=%llu driver_current=%llu"
        " driver_verified=%llu driver_stale=%llu driver_conflict=%llu hardware=%llu os=%llu unknown=%llu discarded=%llu\n",
        source_pid, s.dxgi, s.completed, s.ok, s.packets, s.windows, s.submitted, s.pm, s.pm_lost,
        s.driver_thread, s.pm_hwnd, s.pm_shown, s.unmatched, s.create, s.rundown, s.destroy, s.bound, s.driver_windows,
        s.driver_current, s.driver_verified, s.driver_stale, s.driver_conflict, s.hardware, s.os, s.unknown, s.discarded);
    const bool closed = std::fclose(wire_) == 0;
    wire_ = nullptr;
    return closed && !failed_;
  }

  void Lost(uint64_t count) {
    if (!wire_) return;
    for (const auto& [key, r] : source_scan.native) Count(r);
    source_scan = {};
    source_clock = 0;
    decoded_.clear();
    emitted_.clear();
    Status("lost", count);
  }

  void Object(EventMetadata& meta, EVENT_RECORD* record) {
    const auto event = record->EventHeader.EventDescriptor.Id;
    totals_.create += event == 10;
    totals_.destroy += event == 11;
    totals_.rundown += event == 12;
    source_scan.Object(meta, record);
  }

  void Kernel(PMTraceConsumer& consumer, EVENT_RECORD* record) {
    if (record->EventHeader.ProcessId == source_pid && !SourceEvent(source_pid)) return;
    const auto state = source_scan.ObserveKernel(consumer, record, source_pid, source_clock, false);
    if (state == DriverWindow::None) return;
    ++totals_.driver_windows;
    totals_.driver_current += state == DriverWindow::Verified || state == DriverWindow::Conflict;
    totals_.driver_verified += state == DriverWindow::Verified;
    totals_.driver_stale += state == DriverWindow::Stale;
    totals_.driver_conflict += state == DriverWindow::Conflict;
  }

  void Observe(const PresentEvent& p) {
    if (!wire_ || p.ProcessId != source_pid || p.Runtime != Runtime::DXGI ||
        !p.SwapChainAddress || !p.PresentStartTime || (p.PresentFlags & 1u)) return;
    ++totals_.pm;
    totals_.pm_lost += p.IsLost;
    totals_.driver_thread += p.DriverThreadId && p.DriverThreadId != p.ThreadId;
    totals_.pm_hwnd += p.Hwnd != 0;
    const auto shown = !p.IsLost && p.FinalState == PresentResult::Presented;
    totals_.pm_shown += shown;
    // Require the same source-process DXGI start seen while the retained
    // process handle was alive. Never attach a recycled PID or stale event.
    const PresentKey key{p.SwapChainAddress, p.PresentStartTime};
    const auto raw = source_scan.native.find(key);
    if (raw == source_scan.native.end() || key.second <= emitted_[key.first]) {
      ++totals_.unmatched;
      return;
    }
    auto& stamp = decoded_[key];
    stamp.hwnd = p.Hwnd;
    stamp.mode = int(p.PresentMode);
    stamp.discarded = !p.IsLost && p.FinalState == PresentResult::Discarded;
    stamp.conflict |= stamp.decoded || p.ReportedPresentIds.size() > 1 || ConflictingDirectFlip(p, raw->second);
    stamp.decoded = true;
    if (shown) {
      for (const auto& display : p.Displayed) {
        if (!display.second) continue;
        if (stamp.displayed || display.second < key.second) stamp.conflict = true;
        stamp.displayed = display.second;
      }
    }
    if (p.ReportedPresentIds.size() == 1) {
      const auto& [plane, id] = p.ReportedPresentIds.front();
      stamp.source = plane >> 32;
      stamp.layer = static_cast<uint32_t>(plane);
      stamp.id = static_cast<int64_t>(id);
    }
  }

  void Drain(bool final, bool closing = false) {
    if (!wire_ || failed_) return;
    const auto now = final ? UINT64_MAX - frequency : (std::max)(source_clock, watermark);
    const auto cutoff = now > 3 * frequency ? now - 3 * frequency : 0;
    uint64_t blocked = 0;
    bool wrote = false;
    for (const auto& [key, receipt] : source_scan.native) {
      const auto [chain, start] = key;
      if (!chain || !start || blocked == chain || start <= emitted_[chain]) continue;
      const auto settled = (std::max)({start, receipt.end, receipt.window_qpc}) + frequency / 4 <= now;
      if (!settled && !closing) {
        blocked = chain;
        continue;
      }
      if (!receipt.ok || receipt.call_ambiguous || receipt.end < start) continue;
      // Reused submit sequences across GPUs must not assign the same
      // physical flip to both processes. Never edit the primary evidence.
      const auto decoded = decoded_.find(key);
      const SourceObservation empty;
      const auto& pm = decoded == decoded_.end() ? empty : decoded->second;
      // A live stop can interrupt the settlement interval. Preserve these
      // real DXGI calls as U without turning a partial scan into H or O.
      const auto out = ResolveSource(receipt, pm, source_pid != target_pid && receipt.seq && AlsoPrimary(receipt), settled);
      if (!closing && out.result == 'U' && now - start < 2 * frequency) {
        blocked = chain;
        continue;
      }
      totals_.unknown += out.result == 'U';
      totals_.discarded += out.result == 'D';
      std::fprintf(wire_, "NPM1 P %llu %llu %c %u %llu %d\n", chain, start, out.result,
                   unsigned(out.stamp != 0), out.hwnd, pm.mode);
      if (out.stamp) {
        totals_.hardware += out.timeline == 'H';
        totals_.os += out.timeline == 'O';
        std::fprintf(wire_, "NPM1 D %llu %llu %llu U 0 %d %c %lld %lld %lld 0 0 0 %llu\n",
                     chain, start, out.stamp, int(FrameType::NotSet), out.timeline, out.source, out.layer, out.id, out.os);
      }
      emitted_[chain] = start;
      wrote = true;
    }
    if (wrote) Flush();
    std::erase_if(source_scan.pulses, [&](const auto& e) { return e.second.record < cutoff; });
    std::erase_if(source_scan.scan_ids, [&](const auto& e) { return e.second.second < cutoff; });
    std::erase_if(source_scan.requests, [&](const auto& e) { return e.second.at < cutoff; });
    std::erase_if(source_scan.sequence_owner, [&](const auto& e) { return e.second.second < cutoff; });
    std::erase_if(source_scan.native_open, [&](const auto& e) { return e.second.second < cutoff; });
    std::erase_if(source_scan.native, [&](const auto& e) {
      if (e.first.second >= cutoff) return false;
      Count(e.second);
      return true;
    });
    std::erase_if(decoded_, [&](const auto& e) { return e.first.second < cutoff; });
    if (now > 60 * frequency) {
      std::erase_if(emitted_, [&](const auto& e) { return e.second < now - 60 * frequency; });
    }
  }

 private:
  struct Totals {
    uint64_t dxgi{}, completed{}, ok{}, packets{}, windows{}, submitted{};
    uint64_t pm{}, pm_lost{}, driver_thread{}, pm_hwnd{}, pm_shown{}, unmatched{};
    uint64_t create{}, rundown{}, destroy{}, bound{}, driver_windows{}, driver_current{}, driver_verified{}, driver_stale{}, driver_conflict{};
    uint64_t hardware{}, os{}, unknown{}, discarded{};
  } totals_;

  void Count(const NativeReceipt& r) {
    ++totals_.dxgi;
    totals_.completed += r.end != 0;
    totals_.ok += r.ok && !r.call_ambiguous;
    totals_.packets += r.n_packets != 0;
    totals_.windows += r.n_windows != 0;
    totals_.bound += r.object.hwnd != 0;
    totals_.submitted += Submitted(r) && !r.call_ambiguous;
  }

  static bool AlsoPrimary(const NativeReceipt& source) {
    const auto other = sequence_owner.find(source.seq);
    if (other == sequence_owner.end()) return false;
    const auto receipt = native.find(other->second);
    return receipt != native.end() && receipt->second.flip_qpc == source.flip_qpc &&
           receipt->second.plane == source.plane && OwnsFlip(receipt->second);
  }
  void Flush() {
    if (std::fflush(wire_) != 0 || std::ferror(wire_)) failed_ = true;
  }

  FILE* wire_ = nullptr;
  bool failed_ = false;
  std::map<PresentKey, SourceObservation> decoded_;
  std::map<uint64_t, uint64_t> emitted_;
};
inline SourceCapture source_capture;

}  // namespace nexus
#endif
