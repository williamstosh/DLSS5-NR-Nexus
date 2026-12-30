/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d11_4.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>

#include "../../utils/directx.hpp"
#include "frame_dx11.hpp"
#include "provider_activity.hpp"

namespace renodx::addons::dlss5::sr {

// The translator and original SDK reader share device, alias and region
// checks. The reader never writes output or touches the optional auxiliaries.
inline bool ValidateResources11(FrameDx11& frame, const void* identity, bool read_only = false) noexcept {
  using Microsoft::WRL::ComPtr;
  using renodx::utils::directx::NativeFromReShadeProxy;
  using renodx::utils::directx::NativeIdentity;
  std::array<ID3D11Resource*, 6> resources{};
  size_t count = 0;
  bool alias = false;
  const auto bind = [&](ResourceDx11* region, uint32_t width, uint32_t height, bool output = false) {
    if (!region->resource) return false;
    NativeFromReShadeProxy(&region->resource);
    if (std::ranges::find(resources, region->resource) != resources.end()) {
      alias = true;
      return false;
    }
    resources[count++] = region->resource;
    ComPtr<ID3D11Texture2D> texture;
    if (FAILED(region->resource->QueryInterface(IID_PPV_ARGS(&texture)))) return false;
    ComPtr<ID3D11Device> origin;
    texture->GetDevice(&origin);
    if (NativeIdentity(origin.Get()) != identity) return false;
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    return desc.ArraySize == 1 && desc.SampleDesc.Count == 1
        && desc.Width >= uint64_t(region->x) + width && desc.Height >= uint64_t(region->y) + height
        && (read_only || (desc.BindFlags & (output ? D3D11_BIND_UNORDERED_ACCESS : D3D11_BIND_SHADER_RESOURCE)) != 0);
  };
  if (!bind(&frame.color, frame.render_width, frame.render_height)) return false;
  const bool depth = bind(&frame.depth, frame.render_width, frame.render_height);
  if (!read_only && !depth) return false;
  const bool motion = bind(&frame.motion, frame.motion_low_res ? frame.render_width : frame.output_width,
                           frame.motion_low_res ? frame.render_height : frame.output_height);
  if ((!read_only && !motion) || alias || !bind(&frame.output, frame.output_width, frame.output_height, true)) return false;
  if (!read_only) {
    return (!frame.exposure.resource || (!frame.exposure.x && !frame.exposure.y && bind(&frame.exposure, 1, 1)))
        && (!frame.bias.resource || bind(&frame.bias, frame.render_width, frame.render_height));
  }
  // Aliases contradict the source roles. A missing or unusable guide
  // affects just that field, including a missing FFX motion multiplier.
  if (!depth) frame.depth = {};
  if (!motion || !std::isfinite(frame.mv_scale_x) || !std::isfinite(frame.mv_scale_y)
      || !frame.mv_scale_x || !frame.mv_scale_y
      || (frame.motion_jittered && (!std::isfinite(frame.jitter_x) || !std::isfinite(frame.jitter_y)))) {
    frame.motion = {};
  }
  return frame.depth.resource || frame.motion.resource;
}

namespace provider_activity {

struct OriginalReader11 {
  uint64_t (*requested)() noexcept;
  void (*observe)(const FrameDx11&, const OriginalCall&) noexcept;
};
inline std::atomic<const OriginalReader11*> original_reader11{nullptr};

inline OriginalCall BeginOriginal11(const std::shared_ptr<OriginalContext>& context) noexcept {
  if (!context) return {};
  const auto* reader = original_reader11.load(std::memory_order_acquire);
  const auto sequence = context->latest.fetch_add(1, std::memory_order_acq_rel) + 1;
  return {context, sequence, reader ? reader->requested() : 0};
}

// Only a recognized backend's own immediate context may be touched. Keep
// the original dispatch and the private copies in the same device section.
class OriginalScope11 {
 public:
  OriginalScope11(const OriginalCall& call, ID3D11DeviceContext* native) noexcept : call_(call) {
    if (!call.configuration || !native || native->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE
        || FAILED(native->QueryInterface(IID_PPV_ARGS(&section_)))) return;
    section_->Enter();
    if (Unconditional(native)) native_ = native;
  }
  OriginalScope11(const OriginalScope11&) = delete;
  OriginalScope11& operator=(const OriginalScope11&) = delete;
  ~OriginalScope11() {
    if (section_) section_->Leave();
  }

  bool Ready() const noexcept { return native_ != nullptr; }

  bool Observe(FrameDx11 frame) const noexcept {
    const auto* reader = original_reader11.load(std::memory_order_acquire);
    if (!native_ || !reader || reader->requested() != call_.configuration || !call_.Current()
        || !Unconditional(native_) || frame.source != Source::FFX || !frame.context || !frame.immediate) return false;
    utils::directx::NativeFromReShadeProxy(&frame.immediate);
    if (frame.immediate != native_) return false;
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    native_->GetDevice(&device);
    const auto* identity = utils::directx::NativeIdentity(device.Get());
    if (!identity || !ValidateResources11(frame, identity, true)) return false;
    reader->observe(frame, call_);
    return true;
  }

 private:
  static bool Unconditional(ID3D11DeviceContext* context) noexcept {
    Microsoft::WRL::ComPtr<ID3D11Predicate> predicate;
    BOOL value = FALSE;
    context->GetPredication(&predicate, &value);
    return !predicate;
  }

  const OriginalCall& call_;
  ID3D11DeviceContext* native_ = nullptr;
  Microsoft::WRL::ComPtr<ID3D11Multithread> section_;
};

}  // namespace provider_activity
}  // namespace renodx::addons::dlss5::sr
