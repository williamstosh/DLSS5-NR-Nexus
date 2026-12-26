// Exact native fallback for independent flips. PresentMon may discard a Present
// when a trace omits unrelated compositor events even though its scan was recorded.
#pragma once
#include "capture_evidence.hpp"
#include "native_receipt.hpp"
#include "writer_decode.hpp"

namespace nexus {
struct Pulse {
  uint64_t stamp{}, record{};
};
using Refresh = std::tuple<uint64_t, uint32_t, uint32_t>;
struct Request {
  uint64_t id{}, at{}, delay{};
  uint32_t source{}, token{};
};

// The pinned DXGI descriptor header only declares SwapChain::Start.
// Stop (11) and DC_Start (12) use the same level and object keyword.
template <typename Start, uint16_t EventId>
struct DxgiObjectEvent : Start {
  static constexpr uint16_t Id = EventId;
};
enum class DriverWindow { None, Missing, Stale, Verified, Conflict };

// Chain addresses, thread IDs and submit sequences may coincide between
// processes. Only the kernel event stream is shared, never the join tables.
struct NativeScan {
  DxgiWindows windows;
  PresentKey latest{};
  std::map<DWORD, PresentKey> native_open;
  std::map<PresentKey, NativeReceipt> native;
  std::map<uint32_t, PresentKey> sequence_owner;
  std::map<Refresh, Pulse> pulses;
  std::map<std::tuple<Plane, uint64_t>, PresentKey> scan_ids;
  std::map<DWORD, Request> requests;

  void Object(EventMetadata& meta, EVENT_RECORD* record);
  DriverWindow ObserveKernel(PMTraceConsumer& consumer, EVENT_RECORD* record, DWORD pid, uint64_t& clock, bool diagnostics);
  void Call(const EVENT_HEADER& h, uint64_t chain, bool start, bool ok, uint64_t& clock);
  void Kernel(EventMetadata& meta, EVENT_RECORD* rec, DWORD pid, uint64_t& clock, bool diagnostics, bool driver = false);
};
inline NativeScan primary;
inline auto& native_open = primary.native_open;
inline auto& native = primary.native;
inline auto& sequence_owner = primary.sequence_owner;
inline auto& pulses = primary.pulses;
inline auto& scan_ids = primary.scan_ids;
inline auto& requests = primary.requests;

#if defined(NR_NEXUS_DEV_CONTROL)
inline DWORD source_pid{};
inline HANDLE source_process{};
inline NativeScan source_scan;
inline uint64_t source_clock{};
inline bool SourceEvent(DWORD pid) {
  return source_pid && pid == source_pid &&
         (!source_process || WaitForSingleObject(source_process, 0) == WAIT_TIMEOUT);
}

void SourceObject(EventMetadata& meta, EVENT_RECORD* record);
void SourceKernel(PMTraceConsumer& consumer, EVENT_RECORD* record);

// Observe only the retained source process, independently of primary markers.
inline void SourceDxgi(EventMetadata& meta, EVENT_RECORD* record, bool start) {
  const auto& h = record->EventHeader;
  if (start) {
    EventDataDesc fields[] = {{L"pIDXGISwapChain"}, {L"Flags"}};
    uint32_t n = ARRAYSIZE(fields);
    meta.GetEventData(record, fields, &n);
    if (n != ARRAYSIZE(fields) || (fields[0].size_ != 4 && fields[0].size_ != 8) ||
        fields[1].size_ != 4 || (fields[1].GetData<uint32_t>() & 1u)) {
      // A nested test/malformed Present must not close a previous real call.
      if (const auto old = source_scan.native_open.find(h.ThreadId); old != source_scan.native_open.end()) {
        source_scan.native[old->second].call_ambiguous = true;
        source_scan.native_open.erase(old);
      }
      return;
    }
    const auto chain = fields[0].GetData<uint64_t>();
    source_scan.Call(h, chain, true, true, source_clock);
  } else {
    EventDataDesc result{L"Result"};
    uint32_t count = 1;
    meta.GetEventData(record, &result, &count);
    source_scan.Call(h, 0, false, count == 1 && result.size_ == 4 && result.GetData<uint32_t>() == 0, source_clock);
  }
}
#endif
// Only populated by --diagnose-scan. A link here is a decoder observation,
// not display evidence. Neither Submitted nor Verified consumes these counters.
inline bool diagnose_scan = false;
struct ScanLinks {
  uint32_t independent{}, mmio{}, mmio_flags{}, fences{}, planes{}, vsync{}, hsync{}, id_hits{};
};
inline std::map<PresentKey, ScanLinks> scan_links;
inline std::map<std::pair<uint16_t, uint8_t>, uint64_t> kernel_events;

inline ScanLinks* TraceSequence(uint32_t seq) {
  const auto owner = sequence_owner.find(seq);
  return owner == sequence_owner.end() ? nullptr : &scan_links[owner->second];
}
inline std::vector<WriterMarker> writer_pending;
inline std::map<PresentKey, WriterAssignment> writer_roles;

inline void CaptureWriter(EVENT_RECORD* event) {
  if (event->EventHeader.ProcessId != target_pid) return;
  if (auto marker = DecodeWriter(event)) {
    watermark = (std::max)(watermark, uint64_t(event->EventHeader.TimeStamp.QuadPart));
    writer_pending.push_back(*marker);
  }
}

inline void ObserveRequest(EVENT_RECORD* record, EventMetadata& meta, uint32_t source, uint32_t token, uint64_t delay) {
  EventDataDesc field{L"presentId"};
  uint32_t n = 1;
  meta.GetEventData(record, &field, &n);
  if (n) {
    requests[record->EventHeader.ThreadId] = {field.GetData<uint64_t>(), uint64_t(record->EventHeader.TimeStamp.QuadPart), delay, source, token};
#if defined(NR_NEXUS_DEV_CONTROL)
    if (source_pid) source_scan.requests[record->EventHeader.ThreadId] = requests.at(record->EventHeader.ThreadId);
#endif
  }
}

inline void NativeCall(const EVENT_HEADER& h, uint64_t chain, bool start, bool ok) {
  primary.Call(h, chain, start, ok, watermark);
}

inline void NativeScan::Call(const EVENT_HEADER& h, uint64_t chain, bool start, bool ok, uint64_t& clock) {
  const auto q = static_cast<uint64_t>(h.TimeStamp.QuadPart);
  clock = (std::max)(clock, q);
  if (start) {
    const PresentKey key{chain, q};
    bool nested = false;
    if (auto it = native_open.find(h.ThreadId); it != native_open.end()) {
      native[it->second].ambiguous = true;
      native[it->second].call_ambiguous = true;
      nested = true;
    }
    if (!ok) {
      // DXGI_PRESENT_TEST is an occlusion query, never a new display owner.
      native_open.erase(h.ThreadId);
      return;
    }
    native_open[h.ThreadId] = key;
    auto [entry, inserted] = native.try_emplace(key);
    latest = key;
    entry->second.object = windows.Snapshot(chain, q);
    entry->second.binding_conflict = entry->second.object.created && !entry->second.object.hwnd;
    entry->second.call_tid = h.ThreadId;
    entry->second.call_ambiguous = nested || !inserted;
  } else if (const auto it = native_open.find(h.ThreadId); it != native_open.end()) {
    auto& r = native[it->second];
    r.end = q;
    r.ok = ok;
    native_open.erase(it);
  }
}

inline void NativeScan::Object(EventMetadata& meta, EVENT_RECORD* record) {
  EventDataDesc fields[] = {{L"pIDXGISwapChain"}, {L"OutputWindow"}};
  uint32_t count = ARRAYSIZE(fields);
  meta.GetEventData(record, fields, &count);
  if (!count || (fields[0].size_ != 4 && fields[0].size_ != 8)) return;
  const auto& h = record->EventHeader;
  const auto event = h.EventDescriptor.Id;
  const auto chain = fields[0].GetData<uint64_t>();
  const auto hwnd = count == 2 && (fields[1].size_ == 4 || fields[1].size_ == 8) ? fields[1].GetData<uint64_t>() : 0;
  windows.Object(event, chain, hwnd, static_cast<uint64_t>(h.TimeStamp.QuadPart));
  if (chain == latest.first && event != 12) latest = {};
}

inline DriverWindow NativeScan::ObserveKernel(PMTraceConsumer& consumer, EVENT_RECORD* record, DWORD pid, uint64_t& clock, bool diagnostics) {
  const auto& h = record->EventHeader;
  const auto id = h.EventDescriptor.Id;
  if ((id != 168 && id != 252 && id != 178 && id != 184) || h.ProcessId != pid ||
      native_open.contains(h.ThreadId)) {
    Kernel(consumer.mMetadata, record, pid, clock, diagnostics);
    return DriverWindow::None;
  }
  const auto missing = id == 184 ? DriverWindow::Missing : DriverWindow::None;
  const auto event = consumer.mPresentByThreadId.find(h.ThreadId);
  if (event == consumer.mPresentByThreadId.end()) return missing;
  const auto& p = *event->second;
  if (p.ProcessId != pid || p.Runtime != Runtime::DXGI || p.DriverThreadId != h.ThreadId ||
      p.ThreadId == h.ThreadId || p.IsLost || p.SeenDxgkPresent) return missing;
  const PresentKey key{p.SwapChainAddress, p.PresentStartTime};
  const auto raw = native.find(key);
  if (raw == native.end() || raw->second.call_tid != p.ThreadId) return missing;
  auto& r = raw->second;
  const auto qpc = static_cast<uint64_t>(h.TimeStamp.QuadPart);
  // PresentData may select the oldest unassigned call from this process.
  // Reject that inference if a newer real DXGI call has already started.
  if (key != latest || qpc < key.second || (r.driver_tid && r.driver_tid != h.ThreadId) ||
      windows.Snapshot(key.first, qpc).created != r.object.created) {
    r.binding_conflict = true;
    return id == 184 ? DriverWindow::Stale : DriverWindow::None;
  }
  if (r.binding_conflict) return missing;
  r.driver_tid = h.ThreadId;
  native_open.emplace(h.ThreadId, key);
  Kernel(consumer.mMetadata, record, pid, clock, diagnostics, true);
  native_open.erase(h.ThreadId);
  if (id != 184) return missing;
  // Present_Info.hContext is a 32-bit KMT handle. Only QueuePacket and
  // IndependentFlip use the kernel context pointer. Consult PresentData's
  // live sequence/context index before it clears the present's transient keys.
  const auto queue = consumer.mPresentBySubmitSequence.find(p.QueueSubmitSequence);
  uint64_t context = 0;
  if (queue != consumer.mPresentBySubmitSequence.end()) {
    for (const auto& [handle, current] : queue->second) {
      if (current.get() != &p) continue;
      if (context) {
        context = 0;
        break;
      }
      context = handle;
    }
  }
  if (DriverOwnsCall(r, h.ThreadId, p.QueueSubmitSequence, context, qpc)) {
    r.driver_completed = qpc;
    return DriverWindow::Verified;
  }
  r.binding_conflict = true;
  return DriverWindow::Conflict;
}

inline void NativeKernel(PMTraceConsumer& consumer, EVENT_RECORD* rec) {
  primary.ObserveKernel(consumer, rec, target_pid, watermark, diagnose_scan);
#if defined(NR_NEXUS_DEV_CONTROL)
  if (source_pid) SourceKernel(consumer, rec);
#endif
}

inline void NativeScan::Kernel(EventMetadata& meta, EVENT_RECORD* rec, DWORD pid, uint64_t& clock, bool diagnostics, bool driver) {
  const auto& h = rec->EventHeader;
  const auto id = h.EventDescriptor.Id;
  const auto q = static_cast<uint64_t>(h.TimeStamp.QuadPart);
  if (diagnostics) {
    if (id == 17 || id == 116 || id == 259 || id == 266 || id == 273 || id == 382 || id == 386) {
      ++kernel_events[{id, h.EventDescriptor.Version}];
    }
    if (!sequence_owner.empty() && id == 116) {
      EventDataDesc d[] = {{L"FlipSubmitSequence"}, {L"Flags"}};
      uint32_t count = ARRAYSIZE(d);
      meta.GetEventData(rec, d, &count);
      if (count == ARRAYSIZE(d)) {
        if (auto* link = TraceSequence(d[0].GetData<uint32_t>())) {
          ++link->mmio;
          link->mmio_flags = d[1].GetData<uint32_t>();
        }
      }
    }
  }
  if (id == 168 || id == 252 || id == 178 || id == 184) {
    if (h.ProcessId != pid) {
      return;
    }
    const auto call = native_open.find(h.ThreadId);
    if (call == native_open.end()) {
      return;
    }
    auto& r = native[call->second];
    if (id == 168 || id == 252) {
      EventDataDesc source{L"VidPnSourceId"};
      uint32_t count = 1;
      meta.GetEventData(rec, &source, &count);
      if (count && !r.n_packets) {
        r.direct = true;
        r.direct_source = source.GetData<uint32_t>();
      }
    } else if (id == 178) {
      EventDataDesc d[] = {{L"bPresent"}, {L"SubmitSequence"}, {L"hContext"}, {L"PacketType"}};
      uint32_t found = ARRAYSIZE(d);
      meta.GetEventData(rec, d, &found);
      if (found != ARRAYSIZE(d)) return;
      const auto type = d[3].GetData<uint32_t>();
      // Same candidates as PresentData's HandleDxgkQueueSubmit. For a
      // deferred call the live context index must confirm this exact packet.
      if (!d[0].GetData<bool>() && !(driver && (type == 3 || type == 7))) return;
      ++r.n_packets;
      r.seq = d[1].GetData<uint32_t>();
      r.packet_context = d[2].GetData<uint64_t>();
      r.packet_type = type;
      r.packet_qpc = q;
      const auto [it, inserted] = sequence_owner.emplace(r.seq, call->second);
      if (!inserted && it->second != call->second) {
        r.ambiguous = true;
        native[it->second].ambiguous = true;
      }
    } else {
      EventDataDesc d[] = {{L"hWindow"}, {L"VidPnSourceId"}, {L"ReturnStatus"}};
      uint32_t found = ARRAYSIZE(d);
      meta.GetEventData(rec, d, &found);
      if (found != ARRAYSIZE(d)) {
        return;
      }
      ++r.n_windows;
      r.hwnd = d[0].GetData<uint64_t>();
      r.source = d[1].GetData<uint32_t>();
      r.window_qpc = q;
      r.kernel_ok = (d[2].GetData<uint32_t>() == 0);
    }
    return;
  }
  if (id == 17 || id == 273) {
    clock = (std::max)(clock, q);
  }
  if (id == 17) {
    if (diagnostics && !sequence_owner.empty()) {
      EventDataDesc fence{L"FlipFenceId"};
      uint32_t count = 1;
      meta.GetEventData(rec, &fence, &count);
      if (count) {
        if (auto* link = TraceSequence(static_cast<uint32_t>(fence.GetData<uint64_t>() >> 32))) {
          ++link->fences;
        }
      }
    }
    EventDataDesc d[] = {{L"pDxgAdapter"}, {L"VidPnSourceId"}, {L"FrameNumber"}, {L"FrameQPCTime"}};
    uint32_t n = ARRAYSIZE(d);
    meta.GetEventData(rec, d, &n);
    if (n == ARRAYSIZE(d)) {
      auto& pulse = pulses[{d[0].GetData<uint64_t>(), d[1].GetData<uint32_t>(), d[2].GetData<uint32_t>()}];
      const auto stamp = d[3].GetData<uint64_t>();
      pulse.stamp = (pulse.record && pulse.stamp != stamp ? 0 : stamp);
      pulse.record = q;
    }
    return;
  }
  if (sequence_owner.empty()) {
    return;
  }
  if (id == 266) {
    // IndependentFlip can run in an unrelated kernel thread. SubmitSequence
    // alone is reused across contexts, even on simultaneous game/carrier queues.
    EventDataDesc d[] = {{L"SubmitSequence"}, {L"hContext"}, {L"VidPnSourceId"}};
    uint32_t count = ARRAYSIZE(d);
    meta.GetEventData(rec, d, &count);
    if (count != ARRAYSIZE(d)) return;
    const auto owner = sequence_owner.find(d[0].GetData<uint32_t>());
    if (owner == sequence_owner.end()) return;
    auto& r = native[owner->second];
    if (diagnostics) ++scan_links[owner->second].independent;
    ObserveIndependent(r, d[1].GetData<uint64_t>(), d[2].GetData<uint32_t>(), q);
    return;
  }
  if (id == 386 && h.EventDescriptor.Version >= 8) {
    EventDataDesc d[] = {{L"FlipSubmitSequence"}, {L"FlipPresentId"}, {L"pDxgAdapter"}, {L"VidPnSourceId"}, {L"LayerIndex"}, {L"PresentId"}};
    uint32_t n = ARRAYSIZE(d);
    meta.GetEventData(rec, d, &n);
    if (diagnostics && n == ARRAYSIZE(d)) {
      if (auto* link = TraceSequence(d[0].GetData<uint32_t>())) link->planes = d[4].count_;
    }
    if (n != ARRAYSIZE(d) || d[4].count_ != 1 || d[5].count_ != 1) {
      return;
    }
    auto owner = sequence_owner.find(d[0].GetData<uint32_t>());
    if (owner == sequence_owner.end()) {
      return;
    }
    auto& r = native[owner->second];
    if (r.mpo_at) {
      r.ambiguous = true;
      return;
    }
    r.mpo_tid = h.ThreadId;
    r.mpo_at = q;
    r.mpo_token = d[1].GetData<uint32_t>();
    r.mpo_id = d[5].GetData<uint64_t>();
    r.plane = {d[2].GetData<uint64_t>(), d[3].GetData<uint32_t>(), d[4].GetData<uint32_t>()};
    return;
  }
  if (id == 259 && h.EventDescriptor.Version >= 3) {
    EventDataDesc d[] = {{L"FlipSubmitSequence"}, {L"FlipEntryStatusAfterFlip"}, {L"pDxgAdapter"}, {L"VidPnSourceId"}, {L"LayerIndex"}, {L"Enabled"}, {L"FlipPresentId"}};
    uint32_t found = ARRAYSIZE(d);
    meta.GetEventData(rec, d, &found);
    if (found != ARRAYSIZE(d)) {
      return;
    }
    const auto seq = static_cast<uint32_t>(d[0].GetData<uint64_t>() >> 32);
    const auto it = sequence_owner.find(seq);
    if (it == sequence_owner.end()) {
      return;
    }
    auto& r = native[it->second];
    ++r.n_flips;
    const Plane p{d[2].GetData<uint64_t>(), d[3].GetData<uint32_t>(), d[4].GetData<uint32_t>()};
    r.flip_qpc = q;
    r.status = d[1].GetData<uint32_t>();
    r.flip_id = d[6].GetData<uint32_t>();
    if (!d[5].GetData<bool>()) {
      r.ambiguous = true;
    }
    if (r.mpo_at && r.mpo_at <= q && r.mpo_tid == h.ThreadId && r.mpo_token == r.flip_id && r.plane == p && r.mpo_id) {
      const auto [it2, inserted] = scan_ids.emplace(std::tuple{p, r.mpo_id}, it->second);
      if (!inserted && it2->second != it->second) {
        r.ambiguous = true;
        native[it2->second].ambiguous = true;
      }
      if (auto req = requests.find(h.ThreadId); req != requests.end()) {
        const auto& w = req->second;
        if (r.status == 11 && w.at <= r.mpo_at && w.id == r.mpo_id && w.source == std::get<1>(p) && w.token) {
          r.corrected = q + w.delay;
        }
        requests.erase(req);
      }
    } else {
      r.mpo_id = 0;
    }
    r.plane = p;
  } else if (id == 273 || id == 382) {
    if (id == 273 && h.EventDescriptor.Version >= 1 && !scan_ids.empty()) {
      EventDataDesc d[] = {{L"pDxgAdapter"}, {L"VidPnSourceId"}, {L"FrameNumber"}, {L"PresentIdOrPhysicalAddress"}};
      uint32_t n = ARRAYSIZE(d);
      meta.GetEventData(rec, d, &n);
      if (n == ARRAYSIZE(d) && d[3].size_ == sizeof(uint64_t)) {
        const auto adapter = d[0].GetData<uint64_t>();
        const auto source = d[1].GetData<uint32_t>();
        const auto pulse = pulses.find({adapter, source, d[2].GetData<uint32_t>()});
        const auto* ids = d[3].GetArray<uint64_t>(d[3].count_);
        for (uint32_t i = 0; i < d[3].count_; ++i) {
          const auto hit = scan_ids.find({Plane{adapter, source, i}, ids[i]});
          if (hit == scan_ids.end()) {
            continue;
          }
          auto& r = native[hit->second];
          if (diagnostics) ++scan_links[hit->second].id_hits;
          // FrameQPCTime measures the preceding refresh; the DPC header
          // timestamps when its notification ran, often measurably later.
          if (pulse != pulses.end() && r.flip_qpc <= pulse->second.record && pulse->second.record <= q && hit->second.second <= pulse->second.stamp && pulse->second.stamp <= q && !r.whole) {
            r.whole = pulse->second.stamp;
            scan_ids.erase(hit);
          }
        }
      }
    }
    EventDataDesc d[] = {{L"pDxgAdapter"}, {L"VidPnSourceId"}, {L"FlipSubmitSequence"}};
    uint32_t found = ARRAYSIZE(d);
    meta.GetEventData(rec, d, &found);
    if (found != ARRAYSIZE(d) || d[2].size_ != sizeof(uint64_t)) {
      return;
    }
    const auto adapter = d[0].GetData<uint64_t>();
    const auto source = d[1].GetData<uint32_t>();
    const auto* seq = d[2].GetArray<uint64_t>(d[2].count_);
    for (uint32_t i = 0; i < d[2].count_; ++i) {
      const auto it = sequence_owner.find(static_cast<uint32_t>(seq[i] >> 32));
      if (it == sequence_owner.end()) {
        continue;
      }
      auto& r = native[it->second];
      if (diagnostics) {
        auto& link = scan_links[it->second];
        if (id == 273) ++link.vsync;
        else ++link.hsync;
      }
      if (!r.scan && r.flip_qpc && r.flip_qpc <= q && std::get<0>(r.plane) == adapter && std::get<1>(r.plane) == source) {
        r.scan = q;
      }
    }
  }
}

}  // namespace nexus
