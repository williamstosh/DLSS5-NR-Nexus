/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d11.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>

#include "../third_party/mfg-unlocker/source/native/scene_feed/live_policy.h"
#include "scene_inputs_dx11.hpp"

namespace renodx::addons::dlss5::scene_feed::dx11 {

struct MotionReceipt {
  Frame frame;
  uint32_t width = 0, height = 0;
  uint32_t native_pixels = 0, reconstructed_pixels = 0, unknown_pixels = 0;
  bool discovered_motion = false;
  ComPtr<ID3D11Texture2D> motion, coverage;
};

namespace internal {

// Sums in sixteenths of one R8 step over identical valid points. X and
// Y alone are controls, never alternative conventions admitted for output.
struct PhaseCosts {
  uint32_t samples = 0, raw = 0, shifted = 0, x_only = 0, y_only = 0;
};

class MotionConvention {
  std::array<uint32_t, 2> wins_{}, directions_{};
  uint32_t attempts_ = 0;
  std::optional<bool> includes_;

 public:
  void Reset() noexcept { *this = {}; }
  std::optional<bool> IncludesJitter() const noexcept { return includes_; }
  uint32_t Votes() const noexcept { return wins_[0] + wins_[1]; }
  bool Learning() const noexcept {
    return !includes_ && attempts_ < ::scene_feed::live_policy::kRejectAuditPairs;
  }

  void Add(const PhaseCosts& costs, uint32_t signs) noexcept {
    namespace policy = ::scene_feed::live_policy;
    if (Learning()) {
      ++attempts_;
    }
    if (costs.samples < policy::kMinAuditSamples) return;
    const bool raw_wins = costs.raw < costs.shifted;
    const double best = std::min(costs.raw, costs.shifted);
    const double other = std::min({std::max(costs.raw, costs.shifted), costs.x_only, costs.y_only});
    // Reuse the upstream photometric margin and signal floor. If either
    // axis is uninformative, or only one axis benefits, this is not a vote.
    if (other < best * policy::kDominantMargin || other - best < costs.samples * 16.0 * policy::kMinStillCost) return;
    if (includes_) {
      if (*includes_ != raw_wins) {
        Reset();
      }
      return;
    }
    directions_[raw_wins] |= signs;
    const uint32_t wins = ++wins_[raw_wins];
    if (Votes() >= policy::kMinAuditPairs && wins >= policy::kWinShare * Votes() && directions_[raw_wins] == 15u) {
      // A raw vector which predicts the jittered images already contains
      // their raster difference. Subtract that difference once at decode.
      includes_ = raw_wins;
    } else if (Votes() >= policy::kRejectAuditPairs) {
      wins_ = {};
      directions_ = {};
    }
  }
};

// Two result words from one decode and an optional read-only reference.
// Results belong to the originating immediate context and application frame.
class MotionReadback {
  struct Slot {
    ComPtr<ID3D11Buffer> staging;
    ComPtr<ID3D11Query> ready;
    bool busy = false;
  };
  std::array<Slot, 2> slots_;
  bool skipped_ = false;
  ComPtr<ID3D11Buffer> gpu_;
  ComPtr<ID3D11UnorderedAccessView> view_;
  ComPtr<ID3D11DeviceContext> owner_;
  std::optional<std::array<uint32_t, 2>> completed_;
#if defined(NR_NEXUS_DEV_CONTROL)
  bool prepare_failed_ = false;
  HRESULT poll_ = E_FAIL;
#endif

 protected:
  Frame frame_;
  uint32_t ticket_ = 0;
  uint32_t third_word_ = 0;

 public:
#if defined(NR_NEXUS_DEV_CONTROL)
  struct Report {
    bool prepare_failed = false, queued = false;
    HRESULT poll = E_FAIL;
    std::optional<std::array<uint32_t, 2>> words;
  };

  Report LastRead() const noexcept { return {prepare_failed_, owner_ != nullptr, poll_, completed_}; }
#endif

  // Expire the previous publication even if this frame never dispatches.
  void Expire() noexcept {
    owner_.Reset();
    completed_.reset();
#if defined(NR_NEXUS_DEV_CONTROL)
    prepare_failed_ = false;
    poll_ = E_FAIL;
#endif
  }

  // A busy slot is skipped. Late results never authorize a different frame.
  bool Prepare(ID3D11Device* device, ID3D11DeviceContext* context, const Frame& frame, bool allow_busy = false) noexcept {
    skipped_ = false;
#if defined(NR_NEXUS_DEV_CONTROL)
    prepare_failed_ = true;
#endif
    auto& slot = slots_[frame.sequence % slots_.size()];
    if (slot.busy) {
      const auto ready = context->GetData(slot.ready.Get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH);
      if (ready != S_OK) {
        if (!allow_busy || ready != S_FALSE) return false;
        // Reuse the GPU buffer in order without touching the in-flight copy.
        skipped_ = true;
      }
    }
    constexpr UINT BYTES = 4 * sizeof(UINT);
    if (!view_) {
      D3D11_BUFFER_DESC desc{.ByteWidth = BYTES, .BindFlags = D3D11_BIND_UNORDERED_ACCESS,
                              .MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS};
      D3D11_UNORDERED_ACCESS_VIEW_DESC uav{.Format = DXGI_FORMAT_R32_TYPELESS,
                                          .ViewDimension = D3D11_UAV_DIMENSION_BUFFER};
      uav.Buffer = {0, BYTES / sizeof(UINT), D3D11_BUFFER_UAV_FLAG_RAW};
      if (FAILED(device->CreateBuffer(&desc, nullptr, &gpu_))
          || FAILED(device->CreateUnorderedAccessView(gpu_.Get(), &uav, &view_))) return false;
    }
    if (!slot.ready) {
      D3D11_BUFFER_DESC staging{.ByteWidth = BYTES, .Usage = D3D11_USAGE_STAGING,
                                .CPUAccessFlags = D3D11_CPU_ACCESS_READ};
      D3D11_QUERY_DESC event{D3D11_QUERY_EVENT, 0};
      if (FAILED(device->CreateBuffer(&staging, nullptr, slot.staging.ReleaseAndGetAddressOf()))
          || FAILED(device->CreateQuery(&event, &slot.ready))) {
        // A readback allocation is optional for GPU-checked, dense UVs.
        // Keep the dispatch buffer, never substitute a previous CPU result.
        if (!allow_busy || FAILED(device->GetDeviceRemovedReason())) return false;
        slot.staging.Reset();
        skipped_ = true;
      }
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    prepare_failed_ = skipped_;
#endif
    frame_ = frame;
    if (++ticket_ == 0) {
      ++ticket_;
    }
    return true;
  }
  uint32_t Ticket() const noexcept { return ticket_; }
  ID3D11UnorderedAccessView* View() const noexcept { return view_.Get(); }

  // The last two words are immutable throughout the dispatch. This avoids
  // another binding or a second pass to compare the history on the GPU.
  void Initialize(ID3D11DeviceContext* context, const std::array<uint32_t, 4>& words) noexcept {
    context->UpdateSubresource(gpu_.Get(), 0, nullptr, words.data(), 0, 0);
  }

  void Submit(ID3D11DeviceContext* context) noexcept {
    if (!skipped_) {
      auto& slot = slots_[frame_.sequence % slots_.size()];
      context->CopyResource(slot.staging.Get(), gpu_.Get());
      context->End(slot.ready.Get());
      slot.busy = true;
    }
    owner_ = context;
  }

  std::optional<std::array<uint32_t, 2>> PollWords(ID3D11DeviceContext* context, uint64_t sequence, uint64_t epoch,
                                                  bool* pending = nullptr) noexcept {
    if (pending) *pending = false;
    if (!context || owner_.Get() != context || sequence != frame_.sequence || epoch != frame_.epoch) return std::nullopt;
    if (skipped_) {
      if (pending) *pending = true;
      return std::nullopt;
    }
    if (!completed_) {
      auto& slot = slots_[sequence % slots_.size()];
      if (!slot.busy) return std::nullopt;
      const auto ready = context->GetData(slot.ready.Get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH);
      if (ready != S_OK) {
        if (pending) *pending = ready == S_FALSE;
#if defined(NR_NEXUS_DEV_CONTROL)
        poll_ = ready;
#endif
        return std::nullopt;
      }
      D3D11_MAPPED_SUBRESOURCE mapped{};
      const auto result = context->Map(slot.staging.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
#if defined(NR_NEXUS_DEV_CONTROL)
      poll_ = result;
#endif
      if (result != S_OK) {
        if (pending) *pending = result == DXGI_ERROR_WAS_STILL_DRAWING;
        return std::nullopt;
      }
      const auto* words = static_cast<const uint32_t*>(mapped.pData);
      completed_ = std::array{words[0], words[1]};
      third_word_ = words[2];
      context->Unmap(slot.staging.Get(), 0);
      slot.busy = false;
    }
    return completed_;
  }
};

// Keep camera-filled pixels distinct from positive native observations.
// The decoder writes both counts into the same frame's 16-byte receipt.
class MotionCoverage : public MotionReadback {
 public:
  std::optional<MotionReceipt> Poll(ID3D11DeviceContext* context, uint64_t sequence, uint64_t epoch,
                                     ID3D11Texture2D* motion, ID3D11Texture2D* coverage,
                                     uint32_t width, uint32_t height, bool* pending = nullptr) noexcept {
    if (pending) *pending = false;
    if (!motion || !coverage) return std::nullopt;
    const auto words = PollWords(context, sequence, epoch, pending);
    if (!words) return std::nullopt;
    const auto [native, ticket] = *words;
    const auto total = width * height;
    if (ticket != ticket_ || native > total || third_word_ > total - native) return std::nullopt;
    MotionReceipt result{.frame = frame_, .width = width, .height = height,
                         .native_pixels = native, .reconstructed_pixels = third_word_,
                         .unknown_pixels = total - native - third_word_};
    if (!result.unknown_pixels) {
      result.discovered_motion = native == total;
      result.motion = motion;
      result.coverage = coverage;
    }
    return result;
  }
};

}  // namespace internal
}  // namespace renodx::addons::dlss5::scene_feed::dx11
