// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <map>
#include <tuple>

namespace nexus {
using Plane = std::tuple<uint64_t, uint32_t, uint32_t>;  // adapter, VidPn source, layer

struct DxgiWindow {
  uint64_t hwnd{}, created{};
};

// Snapshot the DXGI object at call start. An object rundown is never
// back-dated, and a reused address must acquire fresh window evidence.
class DxgiWindows {
 public:
  void Object(uint16_t event, uint64_t chain, uint64_t hwnd, uint64_t qpc) {
    if (!chain || !qpc) return;
    const auto active = windows_.find(chain);
    if (active != windows_.end() && active->second.created > qpc) return;
    if (event == 11 || !hwnd) {
      windows_.erase(chain);
    } else if (event == 10 || active == windows_.end()) {
      windows_[chain] = {hwnd, qpc};
    } else if (active->second.hwnd != hwnd) {
      active->second = {0, qpc};
    }
  }
  DxgiWindow Snapshot(uint64_t chain, uint64_t start) const {
    const auto it = windows_.find(chain);
    return it != windows_.end() && it->second.created <= start ? it->second : DxgiWindow{};
  }

 private:
  std::map<uint64_t, DxgiWindow> windows_;
};

struct NativeReceipt {
  DxgiWindow object{};
  uint64_t driver_completed{};
  uint32_t driver_tid{};
  bool binding_conflict{};
  uint64_t mpo_at{}, mpo_id{}, whole{}, corrected{}, hwnd{}, end{}, packet_qpc{}, window_qpc{}, flip_qpc{}, scan{}, flip_id{};
  uint64_t packet_context{}, independent_qpc{};
  uint32_t call_tid{}, mpo_tid{}, mpo_token{}, seq{}, source{}, status{}, n_packets{}, n_windows{}, n_flips{};
  uint32_t packet_type{}, independent_source{}, direct_source{};
  Plane plane{};
  bool ok{}, kernel_ok{}, ambiguous{}, call_ambiguous{}, context_conflict{}, direct{};
};

inline bool DriverOwnsCall(const NativeReceipt& r, uint32_t tid, uint32_t sequence, uint64_t context, uint64_t event_qpc) {
  return !r.binding_conflict && !r.call_ambiguous && !r.ambiguous && r.call_tid && tid && r.call_tid != tid && r.driver_tid == tid &&
         r.n_packets == 1 && r.n_windows == 1 && r.kernel_ok && r.hwnd && r.window_qpc == event_qpc &&
         r.packet_qpc <= event_qpc && r.seq && r.seq == sequence && r.packet_context && r.packet_context == context &&
         (!r.object.hwnd || r.object.hwnd == r.hwnd);
}

inline bool DriverPlaneMatches(const NativeReceipt& r, uint64_t source, uint32_t layer, uint64_t id) {
  return !r.driver_tid || (source == r.source && layer == std::get<2>(r.plane) && (!r.mpo_id || !id || id == r.mpo_id));
}

inline bool WindowConflict(const NativeReceipt& r, uint64_t decoded) {
  const auto kernel = r.n_windows == 1 && r.kernel_ok ? r.hwnd : 0;
  return (kernel && decoded && kernel != decoded) || (r.object.hwnd &&
         ((kernel && kernel != r.object.hwnd) || (decoded && decoded != r.object.hwnd)));
}

inline uint64_t PresentationWindow(const NativeReceipt& r, uint64_t decoded) {
  if (WindowConflict(r, decoded)) return 0;
  if (r.object.hwnd) return r.object.hwnd;
  if (r.n_windows == 1 && r.kernel_ok && r.hwnd && r.ok && !r.call_ambiguous && !r.binding_conflict &&
      (!r.driver_tid || r.driver_completed)) return r.hwnd;
  return decoded;
}

inline void ObserveIndependent(NativeReceipt& r, uint64_t context, uint32_t source, uint64_t qpc) {
  if (!r.packet_context || context != r.packet_context || r.independent_qpc) {
    r.context_conflict = true;
    return;
  }
  r.independent_qpc = qpc;
  r.independent_source = source;
}

inline bool Submitted(const NativeReceipt& r) {
  // DXGI can return before a deferred driver thread submits. Its separate
  // endpoint must come from this packet's successful kernel Present_Info.
  return !r.binding_conflict && !WindowConflict(r, 0) && r.n_packets == 1 && r.n_windows == 1 && r.ok && r.kernel_ok && r.hwnd && r.seq &&
         r.packet_qpc <= r.window_qpc && (r.driver_tid ? (r.driver_completed && r.window_qpc == r.driver_completed) : r.window_qpc <= r.end);
}

inline bool OwnsFlip(const NativeReceipt& r) {
  // A direct MMIO queue packet must follow its own Flip_Info. Other queues
  // can reach a plane only after promotion by this exact graphics context.
  if (r.context_conflict || r.call_ambiguous || !r.packet_context) return false;
  if (r.packet_type == 3) return r.direct && r.direct_source == r.source;
  return r.independent_qpc && r.packet_qpc <= r.independent_qpc &&
         r.independent_qpc <= r.flip_qpc && r.independent_source == r.source;
}

inline bool Verified(const NativeReceipt& r) {
  return Submitted(r) && OwnsFlip(r) && !r.ambiguous && r.n_flips == 1 && r.packet_qpc <= r.flip_qpc &&
         (r.whole || r.corrected || (r.scan && r.scan >= r.flip_qpc && (r.status == 5 || r.status == 15))) &&
         std::get<0>(r.plane) && std::get<1>(r.plane) == r.source;
}
}  // namespace nexus
