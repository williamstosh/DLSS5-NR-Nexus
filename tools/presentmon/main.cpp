// SPDX-License-Identifier: MIT
#include "../../presentmon_trace_ownership.hpp"
#include "buffer_sink.hpp"
#include "native_scan.hpp"
#include "power_worker.hpp"
#if defined(NR_NEXUS_DEV_CONTROL)
#include "scan_timing.hpp"
#endif
#include "source_capture.hpp"
#include "PresentMonTraceConsumer.hpp"
#include "PresentMonTraceSession.hpp"

#include <fcntl.h>
#include <io.h>
#include <objbase.h>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cwchar>
#include <iterator>
#include <map>
#include <memory>
#include <string_view>
#include <thread>
#include <vector>

namespace nexus {
GUID session_guid{};
std::atomic<bool> stopping{}, pipe_failed{};
namespace hardware = renodx::addons::dlss5::presentmon::hardware;
// Created only by an explicitly negotiated live client; initialized before
// ETW's sole output thread starts, retired after that thread joins.
std::unique_ptr<hardware::BoardPowerWorker> power_worker;
std::map<PresentKey, std::shared_ptr<PresentEvent>> pending;
std::map<uint64_t, uint64_t> last_emitted;
uint64_t last_loss{}, last_check{}, live_loss{};
uint64_t last_timing{}, last_display_emitted{}, last_drain{};
std::atomic<uint64_t> processed_watermark{}, flush_count{};
std::atomic<ULONG> flush_last_error{};
constexpr DWORD CHECK_MS = 100;
bool replay_watermarks = false;
#if defined(NR_NEXUS_DEV_CONTROL)
void SourceObject(EventMetadata& meta, EVENT_RECORD* record) { source_capture.Object(meta, record); }
void SourceKernel(PMTraceConsumer& consumer, EVENT_RECORD* record) { source_capture.Kernel(consumer, record); }
#endif
struct ScanCounts {
  uint64_t dequeued{}, lost{}, shown{}, stale{}, late{}, published{}, placeholders{}, verified{};
  uint64_t dwm_dequeued{}, dwm_shown{};
} scan_counts;

void TracePublish(const PresentKey& key, const PresentEvent& p, const NativeReceipt& r, bool verified) {
  const auto& links = scan_links[key];
  ++scan_counts.published;
  scan_counts.placeholders += p.ProcessId == 0;
  scan_counts.verified += verified;
#if defined(NR_NEXUS_DEV_CONTROL)
  const auto timing = ScanTimingFields(r);
#else
  constexpr char timing[] = "";
#endif
  std::fprintf(stderr,
      "NPM1-SCAN %llu %llu pm=%u lost=%u final=%u shown=%zu ids=%zu submitted=%u seq=%u"
      " packets=%u windows=%u object=%u driver=%u driver_verified=%u binding_conflict=%u ambiguous=%u packet_type=%u independent=%u context_conflict=%u owns_flip=%u mmio=%u flags=%u planes=%u"
      " mpo=%u flips=%u status=%u source_match=%u token_match=%u mpo_id=%llu"
      " fences=%u vsync=%u hsync=%u id_hits=%u whole=%llu corrected=%llu scan=%llu verified=%u%s\n",
      key.first, key.second, unsigned(p.ProcessId == target_pid), unsigned(p.IsLost), unsigned(p.FinalState),
      p.Displayed.size(), p.ReportedPresentIds.size(), unsigned(Submitted(r)), r.seq, r.n_packets, r.n_windows,
      unsigned(r.object.hwnd != 0), unsigned(r.driver_tid != 0), unsigned(r.driver_completed != 0), unsigned(r.binding_conflict),
      unsigned(r.ambiguous), r.packet_type, links.independent, unsigned(r.context_conflict), unsigned(OwnsFlip(r)),
      links.mmio, links.mmio_flags, links.planes,
      unsigned(r.mpo_at != 0), r.n_flips, r.status, unsigned(std::get<0>(r.plane) && std::get<1>(r.plane) == r.source),
      unsigned(r.mpo_at && r.flip_qpc && r.mpo_token == r.flip_id), r.mpo_id,
      links.fences, links.vsync, links.hsync, links.id_hits, r.whole, r.corrected, r.scan, unsigned(verified), std::data(timing));
}

bool VerifiedPresent(const PresentEvent& p, const NativeReceipt& r) {
  if (!Verified(r) || p.ReportedPresentIds.size() > 1 || WindowConflict(r, p.Hwnd)) return false;
  if (r.driver_tid && !p.ReportedPresentIds.empty()) {
    const auto& [plane, id] = p.ReportedPresentIds.front();
    if (!DriverPlaneMatches(r, plane >> 32, static_cast<uint32_t>(plane), id)) return false;
  }
  return true;
}

bool ConflictingDirectFlip(const PresentEvent& p, const NativeReceipt& r) {
  if (r.binding_conflict || WindowConflict(r, p.Hwnd)) return true;
  // PresentData's lookup for a hardware flip can also use just the sequence.
  // Leave genuine DWM dependencies alone: they use the compositor's queue.
  return r.n_packets && (r.n_flips || r.context_conflict) && !OwnsFlip(r) &&
         (!p.ReportedPresentIds.empty() || p.PresentMode == PresentMode::Hardware_Independent_Flip ||
          p.PresentMode == PresentMode::Hardware_Composed_Independent_Flip);
}

void TraceTotals(const PMTraceConsumer& consumer) {
  const auto& c = scan_counts;
  std::fprintf(stderr, "NPM1-SCAN-TOTAL dequeued=%llu lost=%llu shown=%llu stale=%llu late=%llu published=%llu placeholders=%llu verified=%llu\n",
      c.dequeued, c.lost, c.shown, c.stale, c.late, c.published, c.placeholders, c.verified);
  for (const auto& [event, count] : kernel_events) {
    std::fprintf(stderr, "NPM1-SCAN-KERNEL id=%u version=%u events=%llu\n", unsigned(event.first), unsigned(event.second), count);
  }
  // Read only after the ETW worker joins. A composed present normally uses
  // DWM's submit sequence, so a missing direct flip is not itself a loss.
  unsigned tracked = 0, tokens = 0, in_frame = 0, dwm_tracked = 0, dependents = 0;
  for (const auto& p : consumer.mTrackedPresents) {
    if (!p) continue;
    if (p->ProcessId == target_pid) {
      ++tracked;
      tokens += p->SeenWin32KEvents;
      in_frame += p->SeenInFrameEvent;
    } else if (p->ProcessId == consumer.DwmProcessId) {
      ++dwm_tracked;
      dependents += static_cast<unsigned>(std::count_if(p->DependentPresents.begin(), p->DependentPresents.end(),
          [](const auto& dep) { return dep && dep->ProcessId == target_pid; }));
    }
  }
  const auto* head = consumer.mCompletedCount ? consumer.mCompletedPresents[consumer.mCompletedIndex].get() : nullptr;
  std::fprintf(stderr,
      "NPM1-SCAN-COMPOSITOR known=%u dequeued=%llu shown=%llu tracked=%u dependents=%u waiting=%zu"
      " target_tracked=%u tokens=%u in_frame=%u completed=%u wait_stop=%u wait_flip=%u wait_frame=%u\n",
      unsigned(consumer.DwmProcessId != 0), c.dwm_dequeued, c.dwm_shown, dwm_tracked, dependents,
      consumer.mPresentsWaitingForDWM.size(), tracked, tokens, in_frame, consumer.mCompletedCount,
      unsigned(head && head->WaitingForPresentStop), unsigned(head && head->WaitingForFlipFrameType),
      unsigned(head && head->WaitingForFrameId));
}

void OnDisplayProgress(PMTraceSession& session) {
  // Sparse ETW buffers can hold multiple refreshes beyond the settlement
  // threshold. Drain already-decoded data on the same thread, at most 8/s
  // between normal callbacks. No additional OS flush or earlier eligibility.
  if ((!native.empty() || !pending.empty()) && watermark > last_drain && watermark - last_drain >= frequency / 8) {
    OnBuffer(session);
  }
}

void OnBuffer(PMTraceSession& session) {
  if (stopping.load(std::memory_order_relaxed)) {
    return;
  }
  std::vector<std::shared_ptr<PresentEvent>> events;
  std::vector<ProcessEvent> process_events;
  auto& consumer = *session.mPMConsumer;
  consumer.DequeuePresentEvents(events);
  consumer.DequeueProcessEvents(process_events);
  for (auto& p : events) {
#if defined(NR_NEXUS_DEV_CONTROL)
    if (source_pid && p->ProcessId == source_pid) {
      source_capture.Observe(*p);
      if (source_pid != target_pid) continue;
    }
#endif
    if (diagnose_scan && consumer.DwmProcessId && p->ProcessId == consumer.DwmProcessId) {
      ++scan_counts.dwm_dequeued;
      scan_counts.dwm_shown += !p->IsLost && p->FinalState == PresentResult::Presented;
    }
    if (p->ProcessId != target_pid || !p->SwapChainAddress || !p->PresentStartTime) {
      continue;
    }
    if (diagnose_scan) {
      ++scan_counts.dequeued;
      scan_counts.lost += p->IsLost;
      scan_counts.shown += !p->IsLost && p->FinalState == PresentResult::Presented;
    }
    watermark = (std::max)(watermark, p->PresentStartTime);
    if (watermark != UINT64_MAX - frequency && watermark > p->PresentStartTime && watermark - p->PresentStartTime > frequency * 3) {
      if (diagnose_scan) ++scan_counts.stale;
      continue;
    }
    const PresentKey key{p->SwapChainAddress, p->PresentStartTime};
    if (p->PresentStartTime > last_emitted[key.first]) {
      pending.insert_or_assign(key, std::move(p));
    } else if (diagnose_scan) {
      ++scan_counts.late;
    }
  }
  if (session.mIsRealtimeSession && GetTickCount64() - last_check >= 1000) {
    last_check = GetTickCount64();
    EtwStatus status{};
    if (session.QueryEtwStatus(&status)) {
      live_loss = uint64_t(status.mEtwEventsLost) + status.mEtwBuffersLost;
    }
  }
  const auto loss = live_loss + consumer.GetNumOverflowedPresents() + static_cast<uint64_t>(session.mNumEventsLost) + session.mNumBuffersLost;
  if (loss > last_loss) {
#if defined(NR_NEXUS_DEV_CONTROL)
    source_capture.Lost(loss - last_loss);
#endif
    std::printf("NPM1 STATUS lost %llu\n", loss - last_loss);
    last_loss = loss;
    pending.clear();
    groups.clear();
    group_candidates.clear();
    batches.clear();
    open_phase.clear();
    pulses.clear();
    scan_ids.clear();
    requests.clear();
    native.clear();
    native_open.clear();
    primary.latest = {};
    primary.windows = {};
    writer_pending.clear();
    writer_roles.clear();
    sequence_owner.clear();
    scan_links.clear();
    last_emitted.clear();
    pending_inputs = 0;
    previous_ping = 0;
    last_display_emitted = 0;
  }
  const auto cutoff = (watermark > frequency * 3 ? watermark - frequency * 3 : 0);
  std::erase_if(writer_pending, [&](const auto& marker) {
    if (const auto key = MatchWriter(marker, native)) {
      if (key->second > last_emitted[key->first]) {
        auto [it, inserted] = writer_roles.try_emplace(*key, WriterAssignment{.marker = marker});
        if (!inserted) it->second.Merge(marker);
      }
      return true;
    }
    return marker.end < cutoff;
  });
  // Independent scan evidence need not wait for PresentData's deferred completion.
  // Reserve successful native submissions in order, including those still awaiting
  // their scan, so a later verified packet cannot eclipse an older unresolved one.
  for (const auto& [key, r] : native) {
    if (watermark < key.second || watermark - key.second < frequency / 4 || !Submitted(r) || pending.contains(key) || key.second <= last_emitted[key.first]) {
      continue;
    }
    auto p = std::make_shared<PresentEvent>();
    p->PresentStartTime = key.second;
    p->SwapChainAddress = key.first;
    p->Hwnd = r.hwnd;
    p->Runtime = Runtime::DXGI;
    p->IsLost = true;
    pending.try_emplace(key, std::move(p));
  }
  bool wrote = false;
  uint64_t blocked_chain = 0;
  uint64_t oldest_blocked = 0;
  for (auto it = pending.begin(); it != pending.end();) {
    const auto& p = *it->second;
    const PresentKey key{p.SwapChainAddress, p.PresentStartTime};
    if (blocked_chain == key.first) {
      ++it;
      continue;
    }
    // Allow later same-plane scan receipts / OOB batch end to arrive. The watermark
    // uses raw ETW ticks, so identical processing applies to accelerated offline replay.
    if (p.PresentStartTime + frequency / 4 > watermark) {
      blocked_chain = key.first;
      ++it;
      continue;
    }
    if (key.second <= last_emitted[key.first]) {
      it = pending.erase(it);
      continue;
    }
    const auto nr = native.find(key);
    if (nr != native.end() && (std::max)(nr->second.end, nr->second.driver_completed) + frequency / 4 > watermark) {
      blocked_chain = key.first;
      ++it;
      continue;
    }
    const auto verified = (nr != native.end() && VerifiedPresent(p, nr->second));
    const auto conflict = nr != native.end() && ConflictingDirectFlip(p, nr->second);
    const auto group = groups.find(key);
    const auto candidate = group_candidates.find(key);
    const bool open_group = (candidate != group_candidates.end() && group == groups.end()
                                && batches.contains(candidate->second) && !batches.at(candidate->second).invalid);
    // Keep the full deferral budget for a solitary unresolved submission.
    // If a later, settled display has already been witnessed on this same
    // chain, retire a 500ms-old unresolved prefix as U (or untyped actual
    // displays). Never let that prefix hide all newer real observations.
    if (watermark - key.second < frequency * 2
        && (open_group || (p.IsLost && nr != native.end() && Submitted(nr->second) && !verified))) {
      bool later_display = false;
      if (watermark - key.second >= frequency / 2) {
        for (auto next = std::next(it); next != pending.end() && next->first.first == key.first; ++next) {
          const auto& later = *next->second;
          if (later.PresentStartTime + frequency / 4 > watermark) break;
          const auto native_later = native.find(next->first);
          if (native_later != native.end() && (std::max)(native_later->second.end, native_later->second.driver_completed) + frequency / 4 > watermark) continue;
          if ((native_later != native.end() && VerifiedPresent(later, native_later->second))
              || (!later.IsLost && later.FinalState == PresentResult::Presented
                  && (native_later == native.end() || !ConflictingDirectFlip(later, native_later->second))
                  && std::any_of(later.Displayed.begin(), later.Displayed.end(), [](const auto& d) { return d.second != 0; }))) {
            later_display = true;
            break;
          }
        }
      }
      if (!later_display) {
        blocked_chain = key.first;
        oldest_blocked = (!oldest_blocked ? key.second : (std::min)(oldest_blocked, key.second));
        ++it;
        continue;
      }
    }
    auto reported = (p.IsLost || conflict || p.FinalState != PresentResult::Presented ? std::vector<std::pair<FrameType, uint64_t>>{} : p.Displayed);
    std::erase_if(reported, [](const auto& entry) { return entry.second == 0; });
    if (verified && reported.empty()) {
      reported.emplace_back(FrameType::NotSet, 0);
    }
    const auto displayed = static_cast<unsigned>(reported.size());
    char result = 'U';
    if (!p.IsLost) {
      if (!conflict && p.FinalState == PresentResult::Presented) {
        result = 'S';
      }
      if (p.FinalState == PresentResult::Discarded) {
        result = 'D';
      }
    }
    if (verified) {
      result = 'S';
    }
    if (diagnose_scan) {
      static const NativeReceipt empty;
      TracePublish(key, p, nr != native.end() ? nr->second : empty, verified);
    }
    const auto hwnd = nr != native.end() ? PresentationWindow(nr->second, p.Hwnd) : p.Hwnd;
    std::printf("NPM1 P %llu %llu %c %u %llu %d", key.first, key.second, result, displayed, hwnd, int(p.PresentMode));
    // A hardware receipt can have no PresentData Displayed[] entry while the
    // same flip's driver correction or sync notification still proves its OS endpoint.
    const bool has_os_flip = reported.size() == 1 && (reported.front().second
        || (verified && (nr->second.corrected || nr->second.scan)));
    if (pcl_enabled && !multiple_senders && (result == 'D' || has_os_flip)
        && group != groups.end() && batches.contains(group->second.token)) {
      const auto& g = group->second;
      const auto& b = batches.at(g.token);
      if (!b.invalid && !b.ambiguous_simulation && b.simulation && b.simulation <= key.second) {
        std::printf(" %llu %llu %llu", g.token, b.simulation, g.input);
      }
    }
    std::putchar('\n');
    if (replay_watermarks) {
      std::fprintf(stderr, "NPM1-WATERMARK %llu %llu %llu\n", key.first, key.second, watermark);
    }
    for (const auto& [type, os_time] : reported) {
      char kind = 'U', source = 'O';
      switch (type) {
        case FrameType::Application: kind = 'B'; break;
        case FrameType::Intel_XEFG:
        case FrameType::AMD_AFMF:    kind = 'G'; break;
        case FrameType::Repeated:    kind = 'R'; break;
        default:                     break;
      }
      const auto raw_kind = kind;
      char sdk_kind = 'U';
      uint64_t stamp = os_time, input = 0, token = 0;
      unsigned phase = 0, count = 0;
      int64_t vidpn = -1, layer = -1, id = -1;
      if (p.ReportedPresentIds.size() > 1 || (nr != native.end() && nr->second.ambiguous)) {
        vidpn = -2;
        layer = -2;
      } else if (verified && displayed == 1) {
        const auto& r = nr->second;
        source = (r.whole ? 'H' : 'O');
        stamp = (r.whole ? r.whole : (r.corrected ? r.corrected : r.scan));
        vidpn = r.source;
        layer = std::get<2>(r.plane);
        id = (r.mpo_id ? int64_t(r.mpo_id) : -1);
      } else if (p.ReportedPresentIds.size() == 1) {
        const auto& [plane, pid] = p.ReportedPresentIds.front();
        vidpn = plane >> 32;
        layer = static_cast<uint32_t>(plane);
        id = static_cast<int64_t>(pid);
      }
      if (displayed == 1 && group != groups.end()
          && batches.contains(group->second.token) && !batches.at(group->second.token).invalid && p.Runtime == Runtime::DXGI && vidpn != -2) {
        const auto& g = group->second;
        const auto expected = (g.phase == g.count ? 'B' : 'G');
        sdk_kind = expected;
        if (kind == 'U' || kind == expected) {
          kind = expected;
          phase = g.phase;
          count = g.count;
          token = g.token;
          if (!multiple_senders && kind == 'B' && source == 'H' && g.input < stamp) {
            input = g.input;
          }
        } else {
          kind = 'U';
        }
      }
      const WriterMarker* writer = nullptr;
      if (displayed == 1 && p.Runtime == Runtime::DXGI && vidpn != -2) {
        if (const auto hit = writer_roles.find(key); hit != writer_roles.end()
            && (!CarrierBase(hit->second.marker.backend)
                || (result == 'S' && hwnd && !hit->second.ambiguous && nr != native.end()
                    && (p.Hwnd || Submitted(nr->second))
                    && (!p.Hwnd || p.Hwnd == hwnd) && (!nr->second.hwnd || nr->second.hwnd == hwnd)
                    && group == groups.end() && candidate == group_candidates.end()
                    && (type == FrameType::NotSet || type == FrameType::Unspecified || type == FrameType::Application)))) {
          if (!hit->second.ambiguous) {
            writer = &hit->second.marker;
          }
          const auto expected = (writer ? (writer->role == 1 ? 'B' : 'G') : 'U');
          kind = ((raw_kind == 'U' || raw_kind == expected) && (sdk_kind == 'U' || sdk_kind == expected) ? expected : 'U');
          // Writer roles do not turn an unrelated SDK marker into a complete
          // output batch or a physical input-to-base latency association.
          token = input = 0;
          phase = count = 0;
        }
      }
      const auto os_stamp = (source == 'O' ? stamp : (os_time ? os_time : (verified && nr->second.corrected ? nr->second.corrected : (verified && nr->second.scan ? nr->second.scan : 0))));
      std::printf("NPM1 D %llu %llu %llu %c %llu %d %c %lld %lld %lld %llu %u %u %llu",
                  key.first, key.second, stamp, kind, input, int(type), source, vidpn, layer, id, token, phase, count, os_stamp);
      if (writer) {
        std::printf(" %u %llu %llu %u %u", unsigned(writer->role), writer->epoch, writer->sequence, writer->phase, unsigned(writer->backend));
      }
      std::putchar('\n');
      last_display_emitted = (std::max)({last_display_emitted, stamp, os_stamp});
    }
    last_emitted[key.first] = key.second;
    it = pending.erase(it);
    wrote = true;
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  source_capture.Drain(watermark == UINT64_MAX - frequency);
#endif
  std::erase_if(pulses, [&](const auto& e) { return e.second.record < cutoff; });
  std::erase_if(scan_ids, [&](const auto& e) { return e.second.second < cutoff; });
  std::erase_if(requests, [&](const auto& e) { return e.second.at < cutoff; });
  std::erase_if(sequence_owner, [&](const auto& e) { return e.second.second < cutoff; });
  std::erase_if(native_open, [&](const auto& e) { return e.second.second < cutoff; });
  std::erase_if(native, [&](const auto& e) { return e.first.second < cutoff; });
  if (diagnose_scan) std::erase_if(scan_links, [&](const auto& e) { return e.first.second < cutoff; });
  std::erase_if(writer_roles, [&](const auto& e) { return e.first.second < cutoff; });
  // Retire dead swapchains without allowing exceptionally late PM completions
  // to reopen an already retired chain as new current HUD data.
  if (watermark > frequency * 60) {
    const auto old = watermark - frequency * 60;
    std::erase_if(last_emitted, [&](const auto& entry) { return entry.second && entry.second < old; });
  }
  Prune();
  last_drain = watermark;
  if (session.mIsRealtimeSession && watermark != UINT64_MAX - frequency) {
    processed_watermark.store(watermark, std::memory_order_relaxed);
    const auto tick = GetTickCount64();
    if (tick - last_timing >= 1000) {
      last_timing = tick;
      LARGE_INTEGER now{};
      QueryPerformanceCounter(&now);
      std::printf("NPM1 TIMING %llu %llu %llu %llu %llu %lu\n", uint64_t(now.QuadPart), watermark,
                  last_display_emitted, oldest_blocked, flush_count.load(std::memory_order_relaxed), flush_last_error.load(std::memory_order_relaxed));
      wrote = true;
    }
  }
  if (power_worker) {
    if (const auto sample=power_worker->Take()) {
      const auto line=hardware::SampleLine(*sample);
      std::fputs(line.c_str(),stdout);
      wrote=true;
    }
  }
  if ((wrote || loss) && std::fflush(stdout) != 0) {
    pipe_failed = true;
  }
}
}  // namespace nexus

int wmain(int argc, wchar_t** argv) {
  using namespace nexus;
  _setmode(_fileno(stdout), _O_BINARY);
  std::setvbuf(stdout, nullptr, _IOFBF, 16384);
  const wchar_t* etl = nullptr;
#if defined(NR_NEXUS_DEV_CONTROL)
  const wchar_t* source_output = nullptr;
  bool source_primary = false;
#endif
  bool pcl = false;
  for (int i = 1; i < argc; ++i) {
    const std::wstring_view arg(argv[i]);
    if (arg == L"--pid" && i + 1 < argc && !target_pid) {
      wchar_t* end = nullptr;
      errno = 0;
      const auto pid = std::wcstoul(argv[++i], &end, 10);
      if (argv[i][0] < L'0' || argv[i][0] > L'9' || *end || errno || !pid) {
        return 2;
      }
      target_pid = pid;
#if defined(NR_NEXUS_DEV_CONTROL)
    } else if (arg == L"--source-primary" && !source_primary && !source_pid) {
      source_primary = true;
    } else if (arg == L"--source-pid" && !source_primary && !source_pid && i + 1 < argc) {
      wchar_t* end = nullptr;
      errno = 0;
      const auto pid = std::wcstoul(argv[++i], &end, 10);
      if (argv[i][0] < L'0' || argv[i][0] > L'9' || *end || errno || !pid) return 2;
      source_pid = pid;
    } else if (arg == L"--source-output" && !source_output && i + 1 < argc) {
      source_output = argv[++i];
      if (!SourceCapture::ValidPath(source_output)) return 2;
#endif
    } else if (arg == L"--session-id" && i + 1 < argc && IsEqualGUID(session_guid, GUID{})) {
      const std::wstring_view token(argv[++i]);
      if (token.size() != 38 || token.front() != L'{' || token.back() != L'}'
          || FAILED(CLSIDFromString(token.data(), &session_guid)) || IsEqualGUID(session_guid, GUID{})) return 2;
    } else if (arg == L"--etl" && !etl && i + 1 < argc) {
      etl = argv[++i];
    } else if (arg == L"--pcl") {
      pcl = true;
    } else if (arg == L"--replay-watermarks") {
      replay_watermarks = true;
    } else if (arg == L"--diagnose-scan") {
      diagnose_scan = true;
    } else {
      return 2;
    }
  }
  if (!target_pid || (replay_watermarks && !etl)) {
    return 2;
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  if (source_pid == target_pid || (source_primary || bool(source_pid)) != bool(source_output)) return 2;
  if (source_primary) source_pid = target_pid;
  if (!source_capture.Start(source_output, etl != nullptr)) {
    std::fprintf(stderr, "NPM1-SOURCE failed to open source process or new output file\n");
    return 1;
  }
#endif
  const auto status = [](const char* code, ULONG value) {
#if defined(NR_NEXUS_DEV_CONTROL)
    source_capture.Status(code, value);
#endif
    std::printf("NPM1 STATUS %s %lu\n", code, value);
    std::fflush(stdout);
  };
  HANDLE target = nullptr;
  if (!etl) {
    target = OpenProcess(SYNCHRONIZE, FALSE, target_pid);
    if (!target) {
      const auto err = GetLastError();
      status(err == ERROR_ACCESS_DENIED ? "denied" : "failed", err);
      return 1;
    }
  }
  if (IsEqualGUID(session_guid, GUID{}) && FAILED(CoCreateGuid(&session_guid))) {
    status("failed", ERROR_GEN_FAILURE);
    if (target) {
      CloseHandle(target);
    }
    return 1;
  }
  const auto session_name = renodx::addons::dlss5::presentmon::ownership::Name(target_pid, GetCurrentProcessId(), session_guid);
  PMTraceConsumer consumer;
  consumer.mFilteredProcessIds = true;
  consumer.AddTrackedProcessForFiltering(target_pid);
#if defined(NR_NEXUS_DEV_CONTROL)
  // Let PresentData track deferred driver submissions, but only the
  // primary PID enters the output, marker and latency accounting above.
  if (source_pid && source_pid != target_pid) consumer.AddTrackedProcessForFiltering(source_pid);
#endif
  consumer.mTrackDisplay = true;
  consumer.mTrackFrameType = true;
  // Output markers classify generated phases in both modes; input decoding is opt-in.
  pcl_enabled = pcl;
  consumer.mTrackPcLatency = true;
  consumer.mDisableOfflineBackpressure = true;
  PMTraceSession session;
  session.mPMConsumer = &consumer;
  const ULONG error = session.Start(etl, session_name.c_str());
  if (error) {
    status(error == ERROR_ACCESS_DENIED ? "denied" : "failed", error);
    if (target) {
      CloseHandle(target);
    }
    return 1;
  }
  frequency = static_cast<uint64_t>(session.mTimestampFrequency.QuadPart);
#if defined(NR_NEXUS_DEV_CONTROL)
  source_capture.Hello();
#endif
  if (etl && (session.mNumEventsLost || session.mNumBuffersLost)) {
    std::printf("NPM1 HELLO %llu %lu\n", frequency, target_pid);
    status("lost", session.mNumEventsLost + session.mNumBuffersLost);
    session.Stop();
    status("ended", 0);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (!source_capture.Finish()) return 1;
#endif
    return 0;
  }
  consumer.mDeferralTimeLimit = frequency * 2;
  std::printf("NPM1 HELLO %llu %lu\n", frequency, target_pid);
  status("ready", 0);
  const auto stdin_handle = GetStdHandle(STD_INPUT_HANDLE);
  const bool monitor_stdin = (!etl && GetFileType(stdin_handle) == FILE_TYPE_PIPE);
  wchar_t power_opt_in[4]{};
  if (monitor_stdin && GetEnvironmentVariableW(hardware::kProtocolVariable, power_opt_in,
        static_cast<DWORD>(std::size(power_opt_in)))==1 && power_opt_in[0]==L'1') {
    try {
      power_worker=std::make_unique<hardware::BoardPowerWorker>(frequency);
      std::printf("%.*s\n",static_cast<int>(hardware::kCapability.size()),hardware::kCapability.data());
      std::fflush(stdout);
    } catch (...) { /* No power extension, but keep the existing live trace. */ }
  }
  auto trace = session.mTraceHandle;
  ULONG result = ERROR_SUCCESS;
  std::atomic<bool> done{};
  std::thread worker([&] {
    result = ProcessTrace(&trace, 1, nullptr, nullptr);
    if (!stopping) {
      watermark = UINT64_MAX - frequency;
      OnBuffer(session);
    }
    done.store(true);
  });
  std::string power_commands;
  uint64_t last_flush = GetTickCount64();
  while (!done && !pipe_failed) {
    if (target && WaitForSingleObject(target, CHECK_MS) != WAIT_TIMEOUT) {
      break;
    }
    if (!target) {
      Sleep(CHECK_MS);
    }
    if (monitor_stdin) {
      DWORD available = 0;
      if (!PeekNamedPipe(stdin_handle, nullptr, 0, nullptr, &available, nullptr)) break;
      if (available) {
        // Legacy command-line captures retain the original stop-on-input contract.
        if (!power_worker) break;
        char buffer[256]{};
        DWORD received=0;
        if (!ReadFile(stdin_handle,buffer,(std::min)(available,static_cast<DWORD>(sizeof(buffer))),
                      &received,nullptr)) break;
        power_commands.append(buffer,received);
        for (;;) {
          const auto end=power_commands.find('\n');
          if (end==power_commands.npos) break;
          if (const auto request=hardware::ParseRequest(std::string_view(power_commands).substr(0,end))) {
            power_worker->Retarget(*request);
          }
          power_commands.erase(0,end+1);
        }
        // A damaged extension command cannot corrupt the frame stream.
        if (power_commands.size()>512) power_commands.clear();
      }
    }
    if (target && GetTickCount64() - last_flush >= 250) {
      LARGE_INTEGER now{};
      QueryPerformanceCounter(&now);
      const auto progress = processed_watermark.load(std::memory_order_relaxed);
      if (!progress || (uint64_t(now.QuadPart) > progress && uint64_t(now.QuadPart) - progress > frequency / 2)) {
        struct : EVENT_TRACE_PROPERTIES {
          wchar_t name[256];
        } properties{};
        properties.Wnode.BufferSize = sizeof(properties);
        properties.LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);
        flush_last_error.store(ControlTraceW(session.mSessionHandle, nullptr, &properties, EVENT_TRACE_CONTROL_FLUSH), std::memory_order_relaxed);
        flush_count.fetch_add(1, std::memory_order_relaxed);
        last_flush = GetTickCount64();
      }
    }
  }
  if (!done) {
    stopping = true;
    CancelSynchronousIo(worker.native_handle());
  }
  if (!done && !etl) {
    // Stop via an immutable handle. PresentData session fields stay untouched until
    // ProcessTrace and its final buffer callback have returned.
    struct : EVENT_TRACE_PROPERTIES {
      wchar_t name[256];
    } properties{};
    properties.Wnode.BufferSize = sizeof(properties);
    const auto stopped = ControlTraceW(session.mSessionHandle, nullptr, &properties, EVENT_TRACE_CONTROL_STOP);
    CloseTrace(trace);
    worker.join();
    session.mTraceHandle = INVALID_PROCESSTRACE_HANDLE;
    if (stopped == ERROR_SUCCESS || stopped == ERROR_MORE_DATA || stopped == ERROR_WMI_INSTANCE_NOT_FOUND) {
      session.mSessionHandle = 0;
    }
    // Retry a failed stop only through the controller handle we created.
    if (session.mSessionHandle) {
      session.Stop();
    }
  } else {
    worker.join();
    session.Stop();
  }
  power_worker.reset();
  if (target) {
    CloseHandle(target);
  }
  if (diagnose_scan) TraceTotals(consumer);
  if (result && !stopping) {
    status("failed", result);
    return 1;
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  if (stopping) source_capture.Drain(false, true);
#endif
  status("ended", 0);
#if defined(NR_NEXUS_DEV_CONTROL)
  if (!source_capture.Finish()) {
    std::fprintf(stderr, "NPM1-SOURCE output failed\n");
    return 1;
  }
#endif
  return 0;
}
