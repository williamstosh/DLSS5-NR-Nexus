/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d11.h>

#include <algorithm>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <type_traits>

#include "../bridge/scene_camera.hpp"
#include "../third_party/mfg-unlocker/source/native/scene_feed/live_policy.h"
#include "scene_inputs_dx11.hpp"
#include "scene_program.hpp"

namespace renodx::addons::dlss5::scene_feed::dx11 {

struct MotionReceipt {
  Frame frame;
  uint32_t width = 0, height = 0;
  uint32_t native_pixels = 0, reconstructed_pixels = 0, unknown_pixels = 0;
  bool discovered_motion = false;
  ComPtr<ID3D11Texture2D> motion, coverage;
};

namespace internal {

// Both the camera finder and byte-addressed readers use the same PS/CS
// mirrors. Their byte zero is the start of the D3D11.1 bound range.
struct PassConstants {
  struct Range {
    uint32_t bytes = 0, offset = 0, size = 0, floats = 0;
    bool operator==(const Range&) const = default;
  };

  const Resources& resources;
  Range globals, view;
  std::array<uint32_t, 2> addressed_bytes{};
  uint32_t packed_bytes = 0, camera_bytes = 0;

  PassConstants(const Pass& pass, const Resources& data) noexcept : resources(data) {
    if (pass.compute != data.constants_compute || !pass.shader.reflected) return;
    const auto range = [](bool declared, uint32_t registers, uint32_t bytes, uint32_t offset,
                          uint32_t size, uint32_t available, uint32_t capacity) -> Range {
      if (!declared || !registers || registers > D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT
          || offset > bytes || size > bytes - offset || (size | offset | available) % 16
          || !available || available > size || available > capacity) return {};
      return {bytes, offset, size, std::min(available, registers * 16) / 4};
    };
    globals = range(pass.shader.buffers[0], pass.shader.globals_registers, data.globals_bytes,
                    data.globals_offset, data.globals_size, data.globals_valid_bytes, sizeof(data.globals));
    view = range(pass.shader.buffers[1], pass.shader.view_registers, data.view_bytes,
                 data.view_offset, data.view_size, data.view_valid_bytes, sizeof(data.view));
    const auto available = [&](uint32_t slot, uint32_t registers, uint32_t bound, uint32_t capacity, Range mirror) {
      if (!(data.mapped_constants & (1u << slot))) return mirror.floats * 4;
      if (!pass.shader.buffers[slot] || registers > D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT) return 0u;
      return std::min({registers * 16, bound, capacity});
    };
    addressed_bytes = {available(0, pass.shader.globals_registers, data.globals_size, sizeof(data.globals), globals),
                       available(1, pass.shader.view_registers, data.view_size, sizeof(data.view), view)};
    if (data.phase_size <= data.phase_bytes.size() && data.phase_slot < pass.shader.buffers.size()
        && pass.shader.buffers[data.phase_slot]) packed_bytes = data.phase_size;
    if (data.camera_size <= data.camera_bytes.size() && data.camera_slot < pass.shader.buffers.size()
        && pass.shader.buffers[data.camera_slot]) camera_bytes = data.camera_size;
  }

  template <typename T>
  bool Read(const database::program::Binding& binding, uint32_t word, T* result) const noexcept {
    if (!binding.Direct() || binding.method != "shader.cbv" || binding.count > 5 || word >= binding.count) return false;
    return ReadAt(binding.slot, binding.words[word], result);
  }

  template <typename T>
  bool ReadAt(uint32_t slot, uint32_t offset, T* result) const noexcept {
    static_assert(std::is_trivially_copyable_v<T>);
    if (offset % 4) return false;
    if (slot < 2 && offset <= addressed_bytes[slot] && sizeof(T) <= addressed_bytes[slot] - offset) {
      const auto* data = (slot ? resources.view.data() : resources.globals.data());
      std::memcpy(result, data + offset, sizeof(T));
      return true;
    }
    const bool camera = slot == resources.camera_slot;
    const auto size = camera ? camera_bytes : packed_bytes;
    if (!size || (!camera && slot != resources.phase_slot)) return false;
    const auto* data = camera ? resources.camera_bytes.data() : resources.phase_bytes.data();
    uint32_t at = 0;
    for (const auto& [source, bytes] : camera ? resources.camera_spans : resources.phase_spans) {
      if (!bytes || bytes > size - at) return false;
      if (source == offset && sizeof(T) <= bytes) {
        std::memcpy(result, data + at, sizeof(T));
        return true;
      }
      at += bytes;
      if (at == size) break;
    }
    return false;
  }

  static bool ClipToPrevious(const std::array<double, 16>& transform, std::array<float, 11>& out) noexcept {
    if (!(transform[15] > 1.e-9)) return false;
    std::array<float, 16> rows;
    for (uint32_t i = 0; i < rows.size(); ++i) {
      rows[4 * (i % 4) + i / 4] = static_cast<float>(transform[i] / transform[15]);
    }
    return ::scene_feed::live_policy::UnrealCamera(rows.data(), out.data());
  }

  // Keep the absolute pose separate from a shader's adjacent-frame
  // transform. Only the former can represent a different source interval.
  bridge::SceneProjection RelativeProjection(const database::program::Binding& binding,
                                             std::optional<std::array<float, 11>>* pair = nullptr) const noexcept {
    namespace policy = ::scene_feed::live_policy;
    const bool composed = binding.value == "inverse-vp-prev" && binding.count == 3;
    const bool xyw = binding.value == "inverse-vp-origin-xyw" && binding.count == 4;
    if (pair) pair->reset();
    if (!composed && !xyw && !(binding.value == "inverse-vp-origin" && binding.count == 3)) return {};
    std::array<float, 16> relative;
    if (!Read(binding, 1, &relative)) return {};
    std::array<double, 16> inverse, previous{};
    std::ranges::copy(relative, inverse.begin());
    bridge::SceneProjection pose;
    if (composed) {
      // The column-major row-vector pair may already contain the product
      // followed by identity. Neither field alone establishes a pose.
      std::array<float, 16> before;
      if (!pair || !Read(binding, 2, &before)) return {};
      std::ranges::copy(before, previous.begin());
    } else {
      // The Evil Within reconstructs camera-relative positions, then
      // adds the current world origin before projecting into previous XYW.
      std::array<float, 3> origin;
      auto& m = pose.world_to_clip;
      if (!Read(binding, 2, &origin) || !policy::Invert4(inverse.data(), m.data())) return {};
      for (uint32_t i = 0; i < m.size(); i += 4) {
        m[i + 3] -= m[i] * origin[0] + m[i + 1] * origin[1] + m[i + 2] * origin[2];
        if (!std::isfinite(m[i + 3])) return {};
      }
      std::array<float, 12> before;
      if (!pair || !xyw || !Read(binding, 3, &before)) return pose;
      std::copy_n(before.begin(), 8, previous.begin());
      std::copy_n(before.begin() + 8, 4, previous.begin() + 12);
      for (uint32_t i = 0; i < 3; ++i) {
        for (uint32_t j = 0; j < 4; ++j) inverse[4 * i + j] += origin[i] * inverse[12 + j];
      }
    }
    std::array<double, 16> transform;
    policy::Multiply4(previous.data(), inverse.data(), transform.data());
    std::array<float, 11> coefficients;
    if (ClipToPrevious(transform, coefficients)) *pair = coefficients;
    return pose;
  }

  void ApplyDimensions(const database::program::Binding& dimensions, Pass* pass) const noexcept {
    auto& graph = pass->graph;
    if (!graph.temporal || !graph.accepted || graph.color >= pass->input_count
        || graph.color >= pass->inputs.size()) return;
    const auto& image = pass->inputs[graph.color];
    // The first pair is the active render size. Keep the allocation and
    // display dimensions intact for downstream consumers.
    std::array<uint32_t, 2> size;
    if (dimensions.value == "float2") {
      std::array<float, 2> values;
      if (!Read(dimensions, 1, &values)) return;
      for (size_t i = 0; i < values.size(); ++i) {
        if (!(values[i] > 0 && values[i] <= D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION)
            || values[i] != std::floor(values[i])) return;
        size[i] = static_cast<uint32_t>(values[i]);
      }
    } else if (dimensions.value != "uint2" || !Read(dimensions, 1, &size)) {
      return;
    }
    const auto [width, height] = size;
    if (!width || !height || width > image.width || height > image.height) return;
    graph.width = width;
    graph.height = height;
    graph.part = width != image.width || height != image.height;
  }
};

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
        // The GPU produced both the UVs and their validity mask.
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
    if (native || third_word_) {
      result.discovered_motion = !third_word_;
      result.motion = motion;
      result.coverage = coverage;
    }
    return result;
  }
};

}  // namespace internal
}  // namespace renodx::addons::dlss5::scene_feed::dx11
