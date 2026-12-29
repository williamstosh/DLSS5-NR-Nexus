/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <dxgiformat.h>

#include <array>
#include <cstdint>
#include <string_view>

#include "../third_party/mfg-unlocker/source/native/scene_feed/engine_motion.h"

namespace renodx::addons::dlss5::scene_feed {

// An explicit binding can identify RGBA16F velocity without making ordinary
// scene colour a velocity candidate. Keep the actual typed view for sampling.
inline DXGI_FORMAT MotionReadingFormat(DXGI_FORMAT view) noexcept {
  return (view == DXGI_FORMAT_R16G16B16A16_FLOAT ? DXGI_FORMAT_R16G16_FLOAT : view);
}

struct MotionEncoding {
  enum class Basis : uint8_t { AUTO, NDC_CURRENT, NDC, INVERSE_NDC, UV, INVERSE_UV, HEIGHT, UE4, UE5, UNSUPPORTED };
  Basis basis = Basis::AUTO;
  bool yz = false;
  bool operator==(const MotionEncoding&) const = default;

  bool Direct() const noexcept { return basis != Basis::AUTO && basis != Basis::UNSUPPORTED; }
  bool CurrentJitter() const noexcept { return basis == Basis::NDC_CURRENT; }
  bool ObjectVelocity() const noexcept { return basis == Basis::UE4 || basis == Basis::UE5; }
  bool Linear() const noexcept { return Direct() && !ObjectVelocity(); }

  // b0.truth.z in scene_audit_phase.hlsli. Current-only NDC is dense:
  // zero before removing jitter is a written displacement too.
  uint32_t ShaderFlags() const noexcept { return (yz ? 4u : 0u) | (CurrentJitter() ? 8u : 0u); }

  bool Supported(DXGI_FORMAT view) const noexcept {
    namespace policy = ::scene_feed::live_policy;
    if (basis == Basis::UNSUPPORTED || !policy::VelocityRank(MotionReadingFormat(view))) return false;
    if (yz && view != DXGI_FORMAT_R16G16B16A16_FLOAT && view != DXGI_FORMAT_R16G16B16A16_SNORM
        && view != DXGI_FORMAT_R16G16B16A16_UNORM) return false;
    if (ObjectVelocity()) return view == DXGI_FORMAT_R16G16_UNORM || view == DXGI_FORMAT_R16G16B16A16_UNORM;
    return !Direct() || !policy::UnormVelocity(view);
  }

  // Use the same signs, units and sparse markers as the image-based reader.
  ::scene_feed::live_policy::Hypothesis Reading() const noexcept {
    namespace policy = ::scene_feed::live_policy;
    using enum policy::Units;
    using enum policy::Bias;
    switch (basis) {
      case Basis::NDC_CURRENT:
      case Basis::NDC: return {eNone, eNdc, 1, -1};
      case Basis::INVERSE_NDC: return {eNone, eNdc, -1, 1};
      case Basis::UV: return {eNone, eUv, 1, 1};
      case Basis::INVERSE_UV: return {eNone, eUv, -1, -1};
      case Basis::HEIGHT: return {eNone, eHeight, -1, -1};
      case Basis::UE4: return {eUnreal, eNdc, -1, 1};
      case Basis::UE5: return {eUnreal5, eNdc, -1, 1};
      default: return {};
    }
  }

  // Bridge's linear decoder uses UV displacement and subtracts cancellation.
  std::array<float, 2> UvScale(uint32_t width, uint32_t height) const noexcept {
    const auto scale = ::scene_feed::live_policy::DecodeOf(Reading(), width, height);
    return {scale.scaleX / width, scale.scaleY / height};
  }

  std::array<float, 2> Cancellation(float x, float y, uint32_t width, uint32_t height) const noexcept {
    if (!CurrentJitter()) return {};
    return {-x / width, -y / height};
  }
};

inline MotionEncoding ParseMotionEncoding(std::string_view value, bool confirmed) noexcept {
  using enum MotionEncoding::Basis;
  if (value == "srv") return {};
  const bool yz = value.starts_with("srv.yz");
  if (!yz && !value.starts_with("srv.xy")) return {UNSUPPORTED};
  value.remove_prefix(6);
  if (value.empty()) return {AUTO, yz};
  if (!value.starts_with('.')) return {UNSUPPORTED};
  if (!confirmed) return {AUTO, yz};
  if (value == ".ndc+-.current") return {NDC_CURRENT, yz};
  if (value == ".ndc+-") return {NDC, yz};
  if (value == ".ndc-+") return {INVERSE_NDC, yz};
  if (value == ".uv++") return {UV, yz};
  if (value == ".uv--") return {INVERSE_UV, yz};
  if (value == ".height--") return {HEIGHT, yz};
  if (value == ".ue4") return {UE4, yz};
  if (value == ".ue5") return {UE5, yz};
  return {AUTO, yz};
}

}  // namespace renodx::addons::dlss5::scene_feed
