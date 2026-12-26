/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3dcompiler.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>

#include "source_frame.hpp"
#include "source_signal.hpp"

namespace nr::test::source {

enum class DepthAction { NONE, DISCARD_VIEW, DISCARD_RESOURCE, SWAP_STATE, REWRITE };

inline const char* DepthActionName(DepthAction action) {
  switch (action) {
    case DepthAction::DISCARD_VIEW: return "discard-view";
    case DepthAction::DISCARD_RESOURCE: return "discard-resource";
    case DepthAction::SWAP_STATE: return "swap-state";
    case DepthAction::REWRITE: return "rewrite";
    default: return "none";
  }
}

struct DepthSchedule {
  bool enabled = false;
  uint32_t gap_at = 0, gap_frames = 0;
  DepthAction action = DepthAction::NONE;
  bool clear_before_present = false;
  bool viewport_set = false;
  float viewport_max = 1.f;
  bool complementary = false;
  uint32_t samples = 0;
  bool reversed = false;

  uint32_t SampleCount() const { return samples ? samples : 1; }
  double NearDepth() const { return (reversed ? 0.8 : 0.2) * viewport_max; }
  double FarDepth() const {
    return complementary ? viewport_max + 0.8 * (1. - viewport_max) : (reversed ? 0.2 : 0.8) * viewport_max;
  }

  bool ObserveViewport() const { return clear_before_present || viewport_set; }

  bool InGap(uint32_t frame) const {
    return frame >= gap_at && frame < gap_at + gap_frames;
  }

  bool DrawAt(uint32_t frame) const {
    return enabled && (!InGap(frame) || action != DepthAction::NONE);
  }

  DepthAction ActionAt(uint32_t frame) const {
    return enabled && InGap(frame) ? action : DepthAction::NONE;
  }
};

// The color upload remains identical to the control run. A depth-only pass
// draws the foreground first, then the occluded full-screen background.
struct DepthScene {
  static Microsoft::WRL::ComPtr<ID3DBlob> Compile(bool complementary = false, bool reversed = false) {
    static constexpr char SHADER[] = R"(
      cbuffer Bounds : register(b0) { float4 foreground; }
      float4 main(uint vertex : SV_VertexID, uint instance : SV_InstanceID) : SV_Position {
        float4 box = instance == 0 ? foreground : float4(-1, 1, 1, -1);
        return float4((vertex & 1) ? box.z : box.x, (vertex & 2) ? box.w : box.y,
                      instance == 0 ? NEAR_Z : FAR_Z, 1);
      }
    )";
    static constexpr char PARTITION[] = R"(
      cbuffer Bounds : register(b0) { float4 plane; }
      float4 main(uint vertex : SV_VertexID) : SV_Position {
        return float4((vertex & 1) ? plane.y : plane.x, (vertex & 2) ? -1.0 : 1.0, plane.z, 1);
      }
    )";
    const D3D_SHADER_MACRO planes[] = {
        {"NEAR_Z", reversed ? "0.8" : "0.2"}, {"FAR_Z", reversed ? "0.2" : "0.8"}, {nullptr, nullptr}};
    Microsoft::WRL::ComPtr<ID3DBlob> code, errors;
    const auto hr = D3DCompile(complementary ? PARTITION : SHADER, (complementary ? sizeof(PARTITION) : sizeof(SHADER)) - 1,
                               "depth_scene", planes, nullptr, "main", "vs_4_0",
                               D3DCOMPILE_ENABLE_STRICTNESS, 0, &code, &errors);
    if (FAILED(hr) && errors) std::fputs(static_cast<const char*>(errors->GetBufferPointer()), stderr);
    CheckHr(hr, "Compile depth scene");
    return code;
  }

  static Pattern::Box Foreground(Signal signal, Size size, uint32_t pan) {
    if (signal == Signal::SDR8) return Pattern::Foreground(size, pan);
    // The wide-signal pattern has static steps and a ramp instead of a moving block.
    return {0, size.height * 3 / 8, size.width, size.height * 5 / 8};
  }

  static std::array<float, 4> Bounds(Size size, Pattern::Box box) {
    return {2.f * box.left / size.width - 1, 1 - 2.f * box.top / size.height,
            2.f * box.right / size.width - 1, 1 - 2.f * box.bottom / size.height};
  }

  uint32_t generation = 0;
  uint32_t samples = 1;
  bool bound = false;
  DepthAction performed = DepthAction::NONE;
  int64_t action_qpc = 0, action_return_qpc = 0;
  float viewport_max = 0;
  float complement_min = 0, complement_max = 0;
  int64_t clear_qpc = 0, clear_return_qpc = 0;
};

}  // namespace nr::test::source
