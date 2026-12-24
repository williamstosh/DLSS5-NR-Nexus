// Narrow callbacks from the pinned PresentData decoder. The ETW processing thread
// owns this state and drains it at buffer boundaries; the add-on never sees ETW payloads.
#pragma once
#include <algorithm>
#include <map>
#include <set>
#include <tuple>
#include "marker_decode.hpp"
#include "PresentMonTraceConsumer.hpp"

namespace nexus {
inline DWORD target_pid;
inline bool pcl_enabled;
inline uint64_t frequency, watermark;
using PresentKey = std::pair<uint64_t, uint64_t>;        // swap chain, DXGI start QPC
using Plane = std::tuple<uint64_t, uint32_t, uint32_t>;  // adapter, VidPn source, layer
struct Batch {
  uint64_t ping{}, input{}, begin{}, simulation{};
  bool ambiguous_simulation{};
  uint32_t tid{}, count{};
  bool invalid{};
  struct Phase {
    uint64_t begin{}, end{}, start{}, stop{}, chain{};
    unsigned calls{};
  };
  std::vector<Phase> phases;
};
struct Group {
  uint64_t token{}, input{};
  unsigned phase{}, count{};
};
inline std::map<uint64_t, Batch> batches;
inline std::map<DWORD, uint64_t> open_phase;
inline std::map<PresentKey, Group> groups;
inline std::map<PresentKey, uint64_t> group_candidates;
inline std::set<std::tuple<DWORD, uint32_t, uint32_t>> senders;
inline uint64_t input_qpc{}, previous_ping{};
inline unsigned pending_inputs{};
inline bool multiple_senders{};

inline void ObserveInput(const EVENT_HEADER& h, uint32_t msg, uint32_t destination) {
  if (!multiple_senders) {
    senders.emplace(h.ThreadId, msg, destination);
    multiple_senders = senders.size() > 1;
  }
  input_qpc = h.TimeStamp.QuadPart;
  pending_inputs = (std::min)(2u, pending_inputs + 1);
}

inline void ObserveMarker(const EVENT_HEADER& h, unsigned marker, uint64_t token, uint64_t value) {
  if (!token || (marker != 0 && marker != 8 && marker != 11 && marker != 12 && marker != 22)) {
    return;
  }
  auto& b = batches[token];
  const auto qpc = static_cast<uint64_t>(h.TimeStamp.QuadPart);
  watermark = (std::max)(watermark, qpc);
  if (marker == 0) {
    if (b.simulation) b.ambiguous_simulation = true;
    b.simulation = qpc;
    return;
  }
  if (marker == 8) {
    if (b.ping) {
      b.invalid = true;
    }
    b.input = (!multiple_senders && pending_inputs == 1 && previous_ping && input_qpc > previous_ping && input_qpc < qpc ? input_qpc : 0);
    b.ping = qpc;
    previous_ping = qpc;
    pending_inputs = 0;
    return;
  }
  if (marker == 22) {
    if (b.begin) {
      b.invalid = true;
    }
    b.begin = qpc;
    b.tid = h.ThreadId;
    b.count = (value <= 32 ? static_cast<unsigned>(value) : 0);
    return;
  }
  if (!b.begin || !b.count || b.count > 32 || b.tid != h.ThreadId || b.invalid) {
    return;
  }
  if (marker == 11) {
    if (auto it = open_phase.find(h.ThreadId); it != open_phase.end()) {
      batches[it->second].invalid = true;
      open_phase.erase(it);
      b.invalid = true;
    }
    if (b.invalid || b.phases.size() >= b.count) {
      b.invalid = true;
      return;
    }
    b.phases.push_back({.begin = qpc});
    open_phase[h.ThreadId] = token;
    return;
  }
  const auto active = open_phase.find(h.ThreadId);
  if (active == open_phase.end() || active->second != token || b.phases.empty()) {
    b.invalid = true;
    return;
  }
  open_phase.erase(active);
  auto& phase = b.phases.back();
  phase.end = qpc;
  if (!(phase.calls == 1 && phase.begin <= phase.start && phase.start < phase.stop && phase.stop <= qpc && phase.chain)) {
    b.invalid = true;
    return;
  }
  if (b.phases.size() != b.count) {
    return;
  }
  for (const auto& f : b.phases) {
    if (f.chain != b.phases.front().chain) {
      b.invalid = true;
      return;
    }
  }
  for (unsigned i = 0; i < b.count; ++i) {
    const auto& f = b.phases[i];
    groups[{f.chain, f.start}] = {token, (b.input && b.ping < b.begin ? b.input : 0), i + 1, b.count};
  }
}

inline void CaptureMarkers(EVENT_RECORD* event) {
  if (event->EventHeader.ProcessId != target_pid) {
    return;
  }
  const auto record = DecodeMarker(event);
  if (record.kind == RecordKind::INPUT && pcl_enabled) {
    ObserveInput(event->EventHeader, static_cast<uint32_t>(record.message), static_cast<uint32_t>(record.destination));
  } else if (record.kind == RecordKind::MARKER && (((record.marker == 0 || record.marker == 8) && pcl_enabled) || record.marker == 11 || record.marker == 12 || record.marker == 22)) {
    ObserveMarker(event->EventHeader, static_cast<unsigned>(record.marker), record.token, record.value);
  }
}

// Exactly one complete, successful API call must be enclosed by each same-thread
// 11/12 bracket. A desired multiplier or a nearby timestamp cannot supply a phase.
inline void ObserveDxgi(const EVENT_HEADER& h, uint64_t chain, bool start, bool ok) {
  const auto active = open_phase.find(h.ThreadId);
  if (active == open_phase.end()) {
    return;
  }
  auto& batch = batches[active->second];
  if (batch.invalid || batch.phases.empty()) {
    return;
  }
  auto& phase = batch.phases.back();
  if (start) {
    ++phase.calls;
    phase.start = h.TimeStamp.QuadPart;
    phase.chain = chain;
    group_candidates[{chain, phase.start}] = active->second;
  } else {
    if (!ok || phase.stop) {
      batch.invalid = true;
    }
    phase.stop = h.TimeStamp.QuadPart;
  }
}

inline void Prune() {
  const auto cutoff = (watermark > frequency * 3 ? watermark - frequency * 3 : 0);
  std::erase_if(groups, [&](const auto& entry) { return entry.first.second < cutoff; });
  std::erase_if(group_candidates, [&](const auto& entry) { return entry.first.second < cutoff; });
  std::erase_if(batches, [&](const auto& entry) { return (std::max)({entry.second.simulation, entry.second.ping, entry.second.begin}) < cutoff; });
  std::erase_if(open_phase, [](const auto& entry) { return !batches.contains(entry.second); });
}
}  // namespace nexus
