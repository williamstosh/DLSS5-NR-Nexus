/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include "driver_nvapi_meter.hpp"
#if defined(NR_NEXUS_DEV_CONTROL)
#include "dev_xefg_stage_timing.hpp"
#endif

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::sdk_direct {
namespace nvapi = nvidia_flip_meter::nvapi;

class DriverMeter : public nvidia_flip_meter::DriverMeter {
 public:
#if defined(NR_NEXUS_DEV_CONTROL)
  DriverMeter() noexcept : nvidia_flip_meter::DriverMeter(+[](ID3D12CommandQueue* queue, UINT outputs,
                                                            const Receipt& receipt) noexcept {
    if (xefg_stage_timing::Enabled()) {
      TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneXeFGDriverMeter", TraceLoggingLevel(5),
                        TraceLoggingPointer(queue, "Queue"), TraceLoggingUInt32(outputs, "Outputs"),
                        TraceLoggingInt32(receipt.status, "Status"), TraceLoggingUInt32(receipt.feedback, "Feedback"),
                        TraceLoggingUInt32(receipt.target.source, "DisplaySource"));
    }
  }) {}
#endif

  static constexpr bool SupportsPresent(UINT interval, UINT flags) noexcept {
    if (flags == 0) return interval <= 4;
    return interval == 0 && flags == DXGI_PRESENT_ALLOW_TEARING;
  }
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::sdk_direct
