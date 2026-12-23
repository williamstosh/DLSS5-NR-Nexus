// Exact native fallback for independent flips. PresentMon may discard a Present
// when a trace omits unrelated compositor events even though its scan was recorded.
#pragma once
#include "capture_evidence.hpp"
#include "writer_decode.hpp"

namespace nexus {
struct NativeReceipt {
  uint64_t mpo_at{}, mpo_id{}, whole{}, corrected{}, hwnd{}, end{}, packet_qpc{}, window_qpc{}, flip_qpc{}, scan{}, flip_id{};
  uint32_t call_tid{}, mpo_tid{}, mpo_token{}, seq{}, source{}, status{}, n_packets{}, n_windows{}, n_flips{};
  Plane plane{};
  bool ok{}, kernel_ok{}, ambiguous{}, call_ambiguous{};
};
inline std::map<DWORD, PresentKey> native_open;
inline std::map<PresentKey, NativeReceipt> native;
inline std::map<uint32_t, PresentKey> sequence_owner;
struct WriterAssignment {
  WriterMarker marker;
  bool ambiguous{};
};
inline std::vector<WriterMarker> writer_pending;
inline std::map<PresentKey, WriterAssignment> writer_roles;

inline void CaptureWriter(EVENT_RECORD* event) {
  if (event->EventHeader.ProcessId != target_pid) return;
  if (auto marker = DecodeWriter(event)) {
    watermark = (std::max)(watermark, uint64_t(event->EventHeader.TimeStamp.QuadPart));
    writer_pending.push_back(*marker);
  }
}

struct Pulse {
  uint64_t stamp{}, record{};
};
using Refresh = std::tuple<uint64_t, uint32_t, uint32_t>;
inline std::map<Refresh, Pulse> pulses;
inline std::map<std::tuple<Plane, uint64_t>, PresentKey> scan_ids;
struct Request {
  uint64_t id{}, at{}, delay{};
  uint32_t source{}, token{};
};
inline std::map<DWORD, Request> requests;
inline void ObserveRequest(EVENT_RECORD* record, EventMetadata& meta, uint32_t source, uint32_t token, uint64_t delay) {
  EventDataDesc field{L"presentId"};
  uint32_t n = 1;
  meta.GetEventData(record, &field, &n);
  if (n) {
    requests[record->EventHeader.ThreadId] = {field.GetData<uint64_t>(), uint64_t(record->EventHeader.TimeStamp.QuadPart), delay, source, token};
  }
}

inline void NativeCall(const EVENT_HEADER& h, uint64_t chain, bool start, bool ok) {
  const auto q = static_cast<uint64_t>(h.TimeStamp.QuadPart);
  watermark = (std::max)(watermark, q);
  if (start) {
    const PresentKey key{chain, q};
    bool nested = false;
    if (auto it = native_open.find(h.ThreadId); it != native_open.end()) {
      native[it->second].ambiguous = true;
      native[it->second].call_ambiguous = true;
      nested = true;
    }
    native_open[h.ThreadId] = key;
    auto [entry, inserted] = native.try_emplace(key);
    entry->second.call_tid = h.ThreadId;
    entry->second.call_ambiguous = nested || !inserted;
  } else if (const auto it = native_open.find(h.ThreadId); it != native_open.end()) {
    auto& r = native[it->second];
    r.end = q;
    r.ok = ok;
    native_open.erase(it);
  }
}

inline void NativeKernel(EventMetadata& meta, EVENT_RECORD* rec) {
  const auto& h = rec->EventHeader;
  const auto id = h.EventDescriptor.Id;
  const auto q = static_cast<uint64_t>(h.TimeStamp.QuadPart);
  if (id == 178 || id == 184) {
    if (h.ProcessId != target_pid) {
      return;
    }
    const auto call = native_open.find(h.ThreadId);
    if (call == native_open.end()) {
      return;
    }
    auto& r = native[call->second];
    if (id == 178) {
      EventDataDesc d[] = {{L"bPresent"}, {L"SubmitSequence"}};
      uint32_t found = ARRAYSIZE(d);
      meta.GetEventData(rec, d, &found);
      if (found != ARRAYSIZE(d) || !d[0].GetData<bool>()) {
        return;
      }
      ++r.n_packets;
      r.seq = d[1].GetData<uint32_t>();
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
    watermark = (std::max)(watermark, q);
  }
  if (id == 17) {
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
  if (id == 386 && h.EventDescriptor.Version >= 8) {
    EventDataDesc d[] = {{L"FlipSubmitSequence"}, {L"FlipPresentId"}, {L"pDxgAdapter"}, {L"VidPnSourceId"}, {L"LayerIndex"}, {L"PresentId"}};
    uint32_t n = ARRAYSIZE(d);
    meta.GetEventData(rec, d, &n);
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
      if (!r.scan && r.flip_qpc && r.flip_qpc <= q && std::get<0>(r.plane) == adapter && std::get<1>(r.plane) == source) {
        r.scan = q;
      }
    }
  }
}

inline bool Submitted(const NativeReceipt& r) {
  return r.n_packets == 1 && r.n_windows == 1 && r.ok && r.kernel_ok && r.hwnd && r.seq && r.packet_qpc <= r.window_qpc && r.window_qpc <= r.end;
}

inline bool Verified(const NativeReceipt& r) {
  return Submitted(r) && !r.ambiguous && r.n_flips == 1 && r.packet_qpc <= r.flip_qpc && (r.whole || r.corrected || (r.scan && r.scan >= r.flip_qpc && (r.status == 5 || r.status == 15))) && std::get<0>(r.plane) && std::get<1>(r.plane) == r.source;
}
}  // namespace nexus
