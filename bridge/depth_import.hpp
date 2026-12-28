/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <bit>
#include <cstdint>

#include "protocol.hpp"

namespace renodx::addons::dlss5::bridge {

struct DepthImportResult {
  HRESULT hr = S_OK;
  const char* stage = nullptr;
};

// One instance per child / route generation. The slot retains both directed
// duplicates until process exit, even if the underlying view could not open.
// Only a permanently rejected half-float contract changes the requested format.
class DepthImportPlan {
  struct Slot {
    uint64_t half = 0, full = 0, opened = 0;
    uint32_t delay = 0;
  };
  std::array<Slot, SLOT_COUNT> slots_{};
  DepthDemand preferred_ = DepthDemand::AUTO;
  bool half_supported_ = false, full_supported_ = false;
  uint32_t probe_delay_ = 0;
  uint64_t retry_at_ = 0, report_at_ = 0;

  static bool SameHandle(uint64_t a, uint64_t b) noexcept {
    if (!a || !b) return false;
    // Two different DuplicateHandle results may still reference the same
    // allocation. Compare only on first binding, never per presented frame.
    static const auto compare = std::bit_cast<decltype(&CompareObjectHandles)>(
        GetProcAddress(GetModuleHandleW(L"kernelbase.dll"), "CompareObjectHandles"));
    return a == b || (compare && compare(Inherited(a), Inherited(b)));
  }

  bool Bind(Slot& slot, const auto& frame) noexcept {
    const bool half = frame.format == DXGI_FORMAT_R16_FLOAT;
    if (half && slot.full) return false;
    auto& handle = half ? slot.half : slot.full;
    if (handle) return handle == frame.texture;
    for (const auto& other : slots_) {
      if (SameHandle(other.half, frame.texture) || SameHandle(other.full, frame.texture)) return false;
    }
    handle = frame.texture;
    slot.delay = 0;
    return true;
  }

  void Failed(uint32_t index, DXGI_FORMAT format, DepthImportResult failure, uint64_t now,
              const auto& report) noexcept {
    const auto hr = failure.hr;
    const bool unsupported = hr == DXGI_ERROR_UNSUPPORTED || hr == E_INVALIDARG || hr == E_NOTIMPL
        || hr == E_NOINTERFACE || hr == HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
    if (unsupported && format == DXGI_FORMAT_R16_FLOAT && preferred_ == DepthDemand::AUTO) {
      preferred_ = DepthDemand::FLOAT32;
      probe_delay_ = 0;
      report(index, format, failure, preferred_, 0u);
      return;
    }
    // Suppress redundant producer copies across the whole ring. A working
    // adjacent slot must not reset a failing slot's backoff.
    auto& delay = index == SLOT_COUNT ? probe_delay_ : slots_[index].delay;
    delay = !delay ? 250u : (delay < 4000u ? delay * 2u : 4000u);
    retry_at_ = now + delay;
    if (now >= report_at_) {
      report_at_ = now + 5000;
      report(index, format, failure, DepthDemand::NONE, delay);
    }
  }

  bool Check(DXGI_FORMAT format, uint64_t now, const auto& probe, const auto& report) noexcept {
    auto& supported = format == DXGI_FORMAT_R16_FLOAT ? half_supported_ : full_supported_;
    if (supported) return true;
    const auto hr = probe(format);
    if (FAILED(hr)) {
      Failed(SLOT_COUNT, format, {hr, "support"}, now, report);
      return false;
    }
    probe_delay_ = 0;
    supported = true;
    return true;
  }

 public:
  DepthDemand Demand(bool requested, uint64_t now, const auto& probe, const auto& report) noexcept {
    if (!requested || now < retry_at_) return DepthDemand::NONE;
    if (preferred_ == DepthDemand::AUTO && !Check(DXGI_FORMAT_R16_FLOAT, now, probe, report)
        && preferred_ != DepthDemand::FLOAT32) return DepthDemand::NONE;
    if (preferred_ == DepthDemand::FLOAT32 && !Check(DXGI_FORMAT_R32_FLOAT, now, probe, report)) {
      return DepthDemand::NONE;
    }
    return preferred_;
  }

  // Use one plan per fixed-format plane. Failed raw imports must not
  // throttle an already decoded field or a before-UI image of the same format.
  bool PlaneDemand(uint64_t now, const auto& probe, const auto& report, DXGI_FORMAT format = DXGI_FORMAT_R16G16_FLOAT) noexcept {
    return now >= retry_at_ && Check(format, now, probe, report);
  }

  // Call after validating that plane, claiming the slot and waiting for the source GPU.
  bool Offer(uint32_t index, const auto& frame, bool reading, uint64_t now,
             const auto& probe, const auto& open, const auto& report) noexcept {
    if (index >= SLOT_COUNT || reading || now < retry_at_
        || (preferred_ == DepthDemand::FLOAT32 && frame.format != DXGI_FORMAT_R32_FLOAT)) return false;
    auto& slot = slots_[index];
    if (!Bind(slot, frame)) {
      Failed(index, frame.format, {E_HANDLE, "binding"}, now, report);
      return false;
    }
    if (slot.opened == frame.texture) return true;
    if (!Check(frame.format, now, probe, report)) return false;
    const auto result = open();
    if (FAILED(result.hr)) {
      Failed(index, frame.format, result, now, report);
      return false;
    }
    slot.delay = 0;
    slot.opened = frame.texture;
    return true;
  }
};

}  // namespace renodx::addons::dlss5::bridge
