/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <TraceLoggingProvider.h>

#include <cstdint>

namespace renodx::addons::dlss5::temporal_backend::presentmon_writer {

enum class Role : uint8_t { BASE = 1, GENERATED = 2 };
enum class Backend : uint8_t {
  VFG_SOFTWARE = 1, XEFG_SOFTWARE = 2, XEFG_SDK_RELAY = 3, AMD_FFX = 4,
  CARRIER_DIRECT = 5, CARRIER_TEMPORAL_BASE = 6,
};

// Owned by one non-FG DirectWindow, never by an HWND or a process-wide map.
// A buffer resize can renew the registration while this chain remains live.
struct CarrierTemporalBinding {
  uintptr_t application = 0, physical = 0;
  uint64_t generation = 0, last_sequence = 0;

  bool Accepts(uintptr_t current, uint64_t source_generation, uint64_t sequence) const noexcept {
    return application && physical && physical == current && generation && generation == source_generation
        && sequence > last_sequence;
  }
};

inline TraceLoggingHProvider Provider() noexcept {
  TRACELOGGING_DEFINE_PROVIDER_STORAGE(
      provider, "NRNexus.PresentWriter",
      (0x493c0e7b, 0x43ae, 0x4243, 0xac, 0xf2, 0x90, 0x94, 0xd6, 0x5d, 0xac, 0xb4));
  struct Registration {
    Registration() noexcept { TraceLoggingRegister(&provider); }
    ~Registration() { TraceLoggingUnregister(&provider); }
  };
  static const Registration registration;
  return &provider;
}

// This receipt describes the physical API call, not whether a picture reached
// the screen. The ETW consumer must find one successful DXGI call inside this
// exact same-thread boundary, then use its own display evidence.
class PresentReceipt {
 public:
  void Begin() noexcept {
    if (!TraceLoggingProviderEnabled(Provider(), 5, 0)) return;
    QueryPerformanceCounter(&begin_);
  }

  void End() noexcept {
    if (!begin_.QuadPart) return;
    QueryPerformanceCounter(&end_);
  }

  explicit operator bool() const noexcept {
    return begin_.QuadPart > 0 && end_.QuadPart >= begin_.QuadPart;
  }

  void Publish(uint64_t chain, HRESULT result, Role role, uint64_t source_epoch,
               uint64_t source_sequence, uint32_t phase, Backend backend) const noexcept {
    if (!static_cast<bool>(*this) || !chain) return;
    TraceLoggingWrite(Provider(), "PhysicalPresent", TraceLoggingLevel(5),
        TraceLoggingUInt8(1, "Version"),
        TraceLoggingUInt64(chain, "PhysicalSwapChain"),
        TraceLoggingUInt64(static_cast<uint64_t>(begin_.QuadPart), "PresentBeginQpc"),
        TraceLoggingUInt64(static_cast<uint64_t>(end_.QuadPart), "PresentEndQpc"),
        TraceLoggingInt32(result, "HResult"),
        TraceLoggingUInt8(static_cast<uint8_t>(role), "Role"),
        TraceLoggingUInt64(source_epoch, "SourceEpoch"),
        TraceLoggingUInt64(source_sequence, "SourceSequence"),
        TraceLoggingUInt32(phase, "Phase"),
        TraceLoggingUInt8(static_cast<uint8_t>(backend), "Backend"));
  }

 private:
  LARGE_INTEGER begin_{}, end_{};
};

}  // namespace renodx::addons::dlss5::temporal_backend::presentmon_writer
