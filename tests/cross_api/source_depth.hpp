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

struct SceneFieldCounts { uint32_t frames = 0, resets = 0; };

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
  bool camera = false;
  bool mapped_camera = false;
  bool snorm_motion = false;

  DXGI_FORMAT MotionFormat() const { return snorm_motion ? DXGI_FORMAT_R16G16B16A16_SNORM : DXGI_FORMAT_R16G16_FLOAT; }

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

// Draw the same foreground as the color upload, then the occluded background.
struct DepthScene {
  struct Camera {
    std::array<float, 16> view, projection;
  };
  static_assert(sizeof(Camera) == 128);

  // Left-handed, column vectors. At z = 1 and 3 these project to 0.2 and 0.8
  // (or the reverse). The rigid translation moves the near box by three
  // pixels for each pixel of the distant texture, including on the return leg.
  static Camera Matrices(Size size, Pattern::Box box, bool reversed) {
    const float tx = 2.f * static_cast<float>(box.left) / static_cast<float>(size.height);
    const float sx = static_cast<float>(size.height) / static_cast<float>(size.width);
    return {.view = {1, 0, 0, tx, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1},
            .projection = {sx, 0, 0, 0, 0, 1, 0, 0, 0, 0, reversed ? -.1f : 1.1f, reversed ? .9f : -.9f, 0, 0, 1, 0}};
  }

  template <typename Buffer>
  void BindCamera(auto* context, Buffer* buffer) {
    context->VSSetConstantBuffers(1, 1, &buffer);
    Microsoft::WRL::ComPtr<Buffer> bound_camera;
    context->VSGetConstantBuffers(1, 1, &bound_camera);
    Check(bound_camera.Get() == buffer, "unexpected VS camera binding");
    ++camera_frames;
  }

  void BindCamera(auto* context, auto* buffer, Size size, Pattern::Box box, bool reversed) {
    const auto camera = Matrices(size, box, reversed);
    context->UpdateSubresource(buffer, 0, nullptr, &camera, 0, 0);
    BindCamera(context, buffer);
  }

  static Microsoft::WRL::ComPtr<ID3DBlob> Compile(bool complementary = false, bool reversed = false,
                                                 bool camera = false, const char* profile = "vs_4_0", bool tiled = false,
                                                 bool background_first = false) {
    static constexpr char SHADER[] = R"(
      cbuffer Bounds : register(b0) {
        float4 foreground;
        #if TILED
        float2 tile;
        #endif
      }
      #if USE_CAMERA
      cbuffer Camera : register(b1) { row_major float4x4 view; row_major float4x4 projection; }
      #endif
      float4 main(uint vertex : SV_VertexID, uint instance : SV_InstanceID) : SV_Position {
        #if USE_CAMERA
        float4 box = instance == 0 ? foreground : float4(-2, 1, 2, -1);
        float z = instance == 0 ? 1.0 : 3.0;
        float x = (vertex & 1) ? box.z : box.x;
        float y = (vertex & 2) ? box.w : box.y;
        float4 world = float4(x * z / projection[0][0], y * z, z, 1);
        return mul(projection, mul(view, world));
        #else
        // Motion-only DX12 uses the same two instances without a depth test.
        #if BACKGROUND_FIRST
        instance ^= 1u;
        #endif
        float4 box = instance == 0 ? foreground : float4(-1, 1, 1, -1);
        #if TILED
        box.xz = clamp(box.xz, tile.x, tile.y);
        #endif
        return float4((vertex & 1) ? box.z : box.x, (vertex & 2) ? box.w : box.y,
                      instance == 0 ? NEAR_Z : FAR_Z, 1);
        #endif
      }
    )";
    static constexpr char PARTITION[] = R"(
      cbuffer Bounds : register(b0) { float4 plane; }
      float4 main(uint vertex : SV_VertexID) : SV_Position {
        return float4((vertex & 1) ? plane.y : plane.x, (vertex & 2) ? -1.0 : 1.0, plane.z, 1);
      }
    )";
    const D3D_SHADER_MACRO planes[] = {
        {"USE_CAMERA", camera ? "1" : "0"}, {"TILED", tiled ? "1" : "0"},
        {"BACKGROUND_FIRST", background_first ? "1" : "0"},
        {"NEAR_Z", reversed ? "0.8" : "0.2"}, {"FAR_Z", reversed ? "0.2" : "0.8"}, {nullptr, nullptr}};
    Microsoft::WRL::ComPtr<ID3DBlob> code, errors;
    const auto hr = D3DCompile(complementary ? PARTITION : SHADER, (complementary ? sizeof(PARTITION) : sizeof(SHADER)) - 1,
                               "depth_scene", planes, nullptr, "main", profile,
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

  static std::array<float, 4> Bounds(Size size, Pattern::Box box, bool camera = false) {
    if (camera) {
      // The geometry is fixed in world space. Only the view supplies its X displacement.
      box.right -= box.left;
      box.left = 0;
    }
    return {2.f * box.left / size.width - 1, 1 - 2.f * box.top / size.height,
            2.f * box.right / size.width - 1, 1 - 2.f * box.bottom / size.height};
  }

  uint32_t generation = 0;
  uint32_t camera_frames = 0;
  DXGI_FORMAT motion_format = DXGI_FORMAT_UNKNOWN;
  uint32_t samples = 1;
  bool bound = false;
  DepthAction performed = DepthAction::NONE;
  int64_t action_qpc = 0, action_return_qpc = 0;
  float viewport_max = 0;
  float complement_min = 0, complement_max = 0;
  int64_t clear_qpc = 0, clear_return_qpc = 0;
};

}  // namespace nr::test::source
