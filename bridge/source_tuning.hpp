/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <type_traits>

namespace renodx::addons::dlss5::bridge {

// The source owns its startup configuration and saves new preferences for the
// next game launch. The Carrier edits only the selected, live private session.
enum class SourceTuningField : uint32_t {
  DEPTH_DX9,
  DEPTH_DX10,
  DEPTH_DX11,
  DEPTH_GL,
  PRESERVE_SIZE,
  MAX_FRAME_LATENCY,
  SYNC_INTERVAL,
  UPGRADE_D3D9,
  COUNT,
};

inline constexpr size_t SOURCE_TUNING_COUNT = static_cast<size_t>(SourceTuningField::COUNT);
inline constexpr uint32_t SOURCE_TUNING_INHERIT = UINT32_MAX;
inline constexpr uint32_t SOURCE_TUNING_NO_REQUEST = UINT32_MAX - 1;
using SourceTuningValues = std::array<uint32_t, SOURCE_TUNING_COUNT>;

inline constexpr const char* SourceTuningKey(SourceTuningField field) noexcept {
  constexpr std::array keys = {"SourceDepthDX9", "SourceDepthDX10", "SourceDepthDX11", "SourceDepthGL",
                              "SourcePreserveSize", "SourceMaxFrameLatency", "SourceSyncInterval", "UpgradeD3D9"};
  const auto index = static_cast<size_t>(field);
  return index < keys.size() ? keys[index] : nullptr;
}

inline constexpr uint32_t SourceTuningDefault(SourceTuningField field) noexcept {
  // Legacy 0 (opt-out) and 1 both use automatic precision under Scene Feed.
  if (field <= SourceTuningField::DEPTH_GL) return 1;
  return field == SourceTuningField::SYNC_INTERVAL ? SOURCE_TUNING_INHERIT : 0;
}

inline constexpr bool SourceTuningValueAllowed(SourceTuningField field, uint32_t value) noexcept {
  switch (field) {
    case SourceTuningField::DEPTH_DX9:
    case SourceTuningField::DEPTH_DX10:
    case SourceTuningField::DEPTH_DX11:
    case SourceTuningField::DEPTH_GL: return value == 1 || value == 2;
    case SourceTuningField::PRESERVE_SIZE:
    case SourceTuningField::UPGRADE_D3D9: return value <= 1;
    case SourceTuningField::MAX_FRAME_LATENCY: return value <= 16;
    case SourceTuningField::SYNC_INTERVAL: return value <= 1 || value == SOURCE_TUNING_INHERIT;
    default: return false;
  }
}

inline constexpr bool SourceTuningSupported(uint32_t api, SourceTuningField field) noexcept {
  // ReShade's device_api wire values, identical to bridge::Api.
  constexpr uint32_t dx9 = 0x9000, dx10 = 0xa000, dx11 = 0xb000, dx12 = 0xc000, gl = 0x10000;
  switch (field) {
    case SourceTuningField::DEPTH_DX9:
    case SourceTuningField::UPGRADE_D3D9: return api == dx9;
    case SourceTuningField::DEPTH_DX10: return api == dx10;
    case SourceTuningField::DEPTH_DX11: return api == dx11;
    case SourceTuningField::DEPTH_GL: return api == gl;
    case SourceTuningField::PRESERVE_SIZE: return api == dx10 || api == dx11 || api == dx12;
    case SourceTuningField::MAX_FRAME_LATENCY: return api == dx10 || api == dx11;
    case SourceTuningField::SYNC_INTERVAL: return api == dx9 || api == dx10 || api == dx11 || api == dx12;
    default: return false;
  }
}

struct SourceTuningSnapshot {
  struct Entry {
    uint32_t active = 0;
    uint32_t saved = 0;
    uint32_t requested = SOURCE_TUNING_NO_REQUEST;
    uint32_t failed = 0;
  };

  uint32_t api = 0;
  std::array<Entry, SOURCE_TUNING_COUNT> entries{};

  bool Supports(SourceTuningField field) const noexcept { return SourceTuningSupported(api, field); }

  const Entry& Get(SourceTuningField field) const noexcept {
    return entries[static_cast<size_t>(field)];
  }
};

static_assert(sizeof(SourceTuningSnapshot) == 132 && std::is_trivially_copyable_v<SourceTuningSnapshot>);

struct SourceTuningControl {
  struct Entry {
    uint32_t active = 0;
    volatile LONG saved = 0;
    volatile LONG request = -2;
    volatile LONG failed = 0;
  };

  uint32_t api = 0;
  std::array<Entry, SOURCE_TUNING_COUNT> entries{};

  // Called by the producer before publishing a new generation to its child.
  void Initialize(uint32_t source_api, const SourceTuningValues& active, const SourceTuningValues& saved) noexcept {
    api = source_api;
    for (size_t i = 0; i < entries.size(); ++i) {
      const auto field = static_cast<SourceTuningField>(i);
      const uint32_t current = (SourceTuningValueAllowed(field, active[i]) ? active[i] : SourceTuningDefault(field));
      const auto preference = field <= SourceTuningField::DEPTH_GL && !saved[i] ? SourceTuningDefault(field)
          : SourceTuningValueAllowed(field, saved[i]) ? saved[i] : current;
      entries[i].active = current;
      entries[i].saved = std::bit_cast<LONG>(preference);
      entries[i].request = std::bit_cast<LONG>(SOURCE_TUNING_NO_REQUEST);
      entries[i].failed = 0;
    }
  }

  bool Request(SourceTuningField field, uint32_t value) noexcept {
    if (!SourceTuningSupported(api, field) || !SourceTuningValueAllowed(field, value)) return false;
    auto& entry = entries[static_cast<size_t>(field)];
    // No request is overwritten while the source saves and verifies it.
    const auto idle = std::bit_cast<LONG>(SOURCE_TUNING_NO_REQUEST);
    return InterlockedCompareExchange(&entry.request, std::bit_cast<LONG>(value), idle) == idle;
  }

  SourceTuningSnapshot Read() noexcept {
    SourceTuningSnapshot snapshot{.api = api};
    for (size_t i = 0; i < entries.size(); ++i) {
      auto& field = entries[i];
      const auto requested = std::bit_cast<uint32_t>(InterlockedCompareExchange(&field.request, 0, 0));
      snapshot.entries[i] = {
          .active = field.active,
          .saved = std::bit_cast<uint32_t>(InterlockedCompareExchange(&field.saved, 0, 0)),
          .requested = requested,
          .failed = static_cast<uint32_t>(InterlockedCompareExchange(&field.failed, 0, 0)),
      };
    }
    return snapshot;
  }

  template <class Apply>
  void Receive(Apply apply) noexcept {
    for (size_t i = 0; i < entries.size(); ++i) {
      auto& entry = entries[i];
      if (entry.request == std::bit_cast<LONG>(SOURCE_TUNING_NO_REQUEST)) continue;
      const auto value = std::bit_cast<uint32_t>(InterlockedCompareExchange(&entry.request, 0, 0));
      if (value == SOURCE_TUNING_NO_REQUEST) continue;
      const auto field = static_cast<SourceTuningField>(i);
      bool accepted = false;
      if (SourceTuningSupported(api, field) && SourceTuningValueAllowed(field, value)) {
        try {
          accepted = apply(field, value);
        } catch (...) {
          // No saved acknowledgement when the game-side config API fails.
        }
      }
      if (accepted) InterlockedExchange(&entry.saved, std::bit_cast<LONG>(value));
      InterlockedExchange(&entry.failed, accepted ? 0 : 1);
      InterlockedExchange(&entry.request, std::bit_cast<LONG>(SOURCE_TUNING_NO_REQUEST));
    }
  }
};

static_assert(sizeof(SourceTuningControl) == 132 && std::is_trivially_copyable_v<SourceTuningControl>);
static_assert(std::is_standard_layout_v<SourceTuningControl> && offsetof(SourceTuningControl, entries) == 4);

#if defined(NR_NEXUS_CARRIER_HOST)
class SourceTuningBinding {
  static inline std::shared_mutex mutex_;
  static inline SourceTuningControl* control_ = nullptr;

 public:
  explicit SourceTuningBinding(SourceTuningControl& control) noexcept {
    std::unique_lock lock(mutex_);
    control_ = &control;
  }
  SourceTuningBinding(const SourceTuningBinding&) = delete;
  SourceTuningBinding& operator=(const SourceTuningBinding&) = delete;
  ~SourceTuningBinding() {
    std::unique_lock lock(mutex_);
    control_ = nullptr;
  }

  static BOOL Exchange(uint32_t size, uint32_t field, uint32_t value, SourceTuningSnapshot* snapshot) noexcept {
    if (!snapshot || size != sizeof(SourceTuningSnapshot)) return FALSE;
    std::shared_lock lock(mutex_);
    if (!control_ || !control_->api) return FALSE;
    if (field != UINT32_MAX && !control_->Request(static_cast<SourceTuningField>(field), value)) return FALSE;
    *snapshot = control_->Read();
    return TRUE;
  }
};

extern "C" __declspec(dllexport) BOOL WINAPI NexusSourceTuningV1(
    uint32_t size, uint32_t field, uint32_t value, SourceTuningSnapshot* snapshot) noexcept {
  return SourceTuningBinding::Exchange(size, field, value, snapshot);
}
#endif

inline bool SourceTuningExchange(SourceTuningSnapshot* snapshot,
                                 uint32_t field = UINT32_MAX, uint32_t value = 0) noexcept {
  using Exchange = BOOL(WINAPI*)(uint32_t, uint32_t, uint32_t, SourceTuningSnapshot*) noexcept;
  static const auto exchange = std::bit_cast<Exchange>(GetProcAddress(GetModuleHandleW(nullptr), "NexusSourceTuningV1"));
  return exchange && exchange(sizeof(SourceTuningSnapshot), field, value, snapshot);
}

}  // namespace renodx::addons::dlss5::bridge
