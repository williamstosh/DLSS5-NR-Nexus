/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once
#include "layer_view_capture_submission.hpp"
#include <nvsdk_ngx.h>
#include <nvsdk_ngx_defs_dlssg.h>

namespace renodx::addons::dlss5::ui::layer_view {

// Native callers already establish the SDK feature identity and success.
// Keep the exact currently bound resources, not a Present estimate or a
// pre-replacement snapshot. A caller that cannot restore its command-list
// bindings can still publish all available metadata without adding commands.
struct NativeNgxShape {
  uint32_t render_width = 0, render_height = 0;
  uint32_t output_width = 0, output_height = 0;
  bool motion_low_res = true;
  bool depth_direction_known = false, near_one = false;
  Encoding picture_encoding = Encoding::SDR;
};

using NgxResource = ID3D12Resource* (*)(const NVSDK_NGX_Parameter*, const char*);

inline void ObserveNativeNgxDx12(Reader reader, ID3D12GraphicsCommandList* commands,
                                 const NVSDK_NGX_Handle* handle, const NVSDK_NGX_Parameter* parameters,
                                 NgxResource resource, NativeNgxShape shape,
                                 bool can_restore, uint64_t epoch = 0) noexcept {
  if (!ObserveWanted(reader) || !commands || !handle || !parameters || !resource) return;
  try {
    const auto ui = [&](const char* key, uint32_t fallback = 0) {
      uint32_t result = 0;
      return NVSDK_NGX_SUCCEED(parameters->Get(key, &result)) ? result : fallback;
    };
    const auto scalar = [&](const char* key, float& value) {
      return NVSDK_NGX_SUCCEED(parameters->Get(key, &value)) && std::isfinite(value);
    };
    const auto plane = [&](ID3D12Resource* texture, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
      if (!texture) return PlaneDetails{};
      const auto desc = texture->GetDesc();
      if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D) return PlaneDetails{};
      if (!w && x < desc.Width && desc.Width <= UINT32_MAX) w = static_cast<uint32_t>(desc.Width) - x;
      if (!h && y < desc.Height) h = desc.Height - y;
      if (!w || !h || uint64_t(x) + w > desc.Width || uint64_t(y) + h > desc.Height) w = h = 0;
      return PlaneDetails{reinterpret_cast<uintptr_t>(texture), static_cast<uint32_t>(desc.Format),
          {.x = x, .y = y, .width = w, .height = h}, Origin::GAME};
    };
    const bool fg = reader == Reader::FG;
    auto* motion = resource(parameters, fg ? NVSDK_NGX_DLSSG_Parameter_MVecs : NVSDK_NGX_Parameter_MotionVectors);
    auto* depth = resource(parameters, fg ? NVSDK_NGX_DLSSG_Parameter_Depth : NVSDK_NGX_Parameter_Depth);
    auto* color = resource(parameters, fg ? NVSDK_NGX_DLSSG_Parameter_HUDLess : NVSDK_NGX_Parameter_Color);
    if (fg && !color) color = resource(parameters, NVSDK_NGX_DLSSG_Parameter_Backbuffer);
    const bool hudless = fg && color && color == resource(parameters, NVSDK_NGX_DLSSG_Parameter_HUDLess);
    auto m = fg
        ? plane(motion, ui(NVSDK_NGX_DLSSG_Parameter_MVecsSubrectBaseX), ui(NVSDK_NGX_DLSSG_Parameter_MVecsSubrectBaseY),
                ui(NVSDK_NGX_DLSSG_Parameter_MVecsSubrectWidth), ui(NVSDK_NGX_DLSSG_Parameter_MVecsSubrectHeight))
        : plane(motion, ui(NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_X), ui(NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_Y),
                shape.motion_low_res ? shape.render_width : shape.output_width,
                shape.motion_low_res ? shape.render_height : shape.output_height);
    auto d = fg
        ? plane(depth, ui(NVSDK_NGX_DLSSG_Parameter_DepthSubrectBaseX), ui(NVSDK_NGX_DLSSG_Parameter_DepthSubrectBaseY),
                ui(NVSDK_NGX_DLSSG_Parameter_DepthSubrectWidth), ui(NVSDK_NGX_DLSSG_Parameter_DepthSubrectHeight))
        : plane(depth, ui(NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_X), ui(NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_Y),
                shape.render_width, shape.render_height);
    const auto c = fg
        ? plane(color, ui(hudless ? NVSDK_NGX_DLSSG_Parameter_HUDLessSubrectBaseX : NVSDK_NGX_DLSSG_Parameter_BackbufferSubrectBaseX),
                ui(hudless ? NVSDK_NGX_DLSSG_Parameter_HUDLessSubrectBaseY : NVSDK_NGX_DLSSG_Parameter_BackbufferSubrectBaseY),
                ui(hudless ? NVSDK_NGX_DLSSG_Parameter_HUDLessSubrectWidth : NVSDK_NGX_DLSSG_Parameter_BackbufferSubrectWidth),
                ui(hudless ? NVSDK_NGX_DLSSG_Parameter_HUDLessSubrectHeight : NVSDK_NGX_DLSSG_Parameter_BackbufferSubrectHeight))
        : plane(color, ui(NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_X), ui(NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_Y),
                shape.render_width, shape.render_height);
    float sx = 0.f, sy = 0.f, jx = 0.f, jy = 0.f;
    const bool scale_known = scalar(fg ? NVSDK_NGX_DLSSG_Parameter_MvecScaleX : NVSDK_NGX_Parameter_MV_Scale_X, sx)
        && scalar(fg ? NVSDK_NGX_DLSSG_Parameter_MvecScaleY : NVSDK_NGX_Parameter_MV_Scale_Y, sy);
    const bool jitter_known = scalar(fg ? NVSDK_NGX_DLSSG_Parameter_JitterOffsetX : NVSDK_NGX_Parameter_Jitter_Offset_X, jx)
        && scalar(fg ? NVSDK_NGX_DLSSG_Parameter_JitterOffsetY : NVSDK_NGX_Parameter_Jitter_Offset_Y, jy);
    if (fg) {
      uint32_t inverted = 0;
      shape.depth_direction_known = NVSDK_NGX_SUCCEED(parameters->Get(NVSDK_NGX_DLSSG_Parameter_DepthInverted, &inverted));
      shape.near_one = inverted != 0;
      shape.render_width = d.region.width ? d.region.width : m.region.width;
      shape.render_height = d.region.height ? d.region.height : m.region.height;
      // The actual backbuffer's declared extent is the display extent.
      shape.output_width = ui(NVSDK_NGX_DLSSG_Parameter_BackbufferSubrectWidth, c.region.width);
      shape.output_height = ui(NVSDK_NGX_DLSSG_Parameter_BackbufferSubrectHeight, c.region.height);
    }
    unsigned long long sequence = 0;
    if (fg) parameters->Get(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, &sequence);
    ComPtr<ID3D12Device> device;
    if (FAILED(commands->GetDevice(IID_PPV_ARGS(&device)))) return;
    Details details{.api = Api::DX12, .consumer = reader, .device = reinterpret_cast<uintptr_t>(device.Get()),
        .context = reinterpret_cast<uintptr_t>(handle), .color = c.resource, .epoch = epoch, .sequence = sequence,
        .motion = m, .depth = d, .motion_scale_x = sx, .motion_scale_y = sy, .jitter_x = jx, .jitter_y = jy,
        .jitter_known = jitter_known, .reset = ui(fg ? NVSDK_NGX_DLSSG_Parameter_Reset : NVSDK_NGX_Parameter_Reset) != 0,
        .depth_direction_known = shape.depth_direction_known, .depth_near_one = shape.near_one,
        .render_width = shape.render_width, .render_height = shape.render_height,
        .output_width = shape.output_width, .output_height = shape.output_height};
    // SDK D3D12 input contract uses NON_PIXEL_SHADER_RESOURCE. Host state
    // restoration is the caller's existing ComputeStateEnvelope. Avoid an
    // extra color COPY transition without the whole original read-state.
    Inputs input{.depth = d.region, .motion = m.region, .current = c.region,
        .motion_to_uv_x = scale_known && m.region.width ? sx / m.region.width : 0.f,
        .motion_to_uv_y = scale_known && m.region.height ? sy / m.region.height : 0.f,
        .depth_direction_known = details.depth_direction_known, .depth_near_one = details.depth_near_one,
        .picture_encoding = shape.picture_encoding};
    NativeBindingsDx12 bindings{.depth = {depth, d.resource ? FloatView(static_cast<DXGI_FORMAT>(d.format), true) : DXGI_FORMAT_UNKNOWN},
        .motion = {motion, m.resource ? FloatView(static_cast<DXGI_FORMAT>(m.format)) : DXGI_FORMAT_UNKNOWN},
        .current = {color, c.resource ? FloatView(static_cast<DXGI_FORMAT>(c.format)) : DXGI_FORMAT_UNKNOWN}};
    constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    ObserveBorrowedDx12(commands, details, input, bindings, {read, read, read}, can_restore);
  } catch (...) {
    // Accepted native SDK result never depends on diagnostic resources.
  }
}
} // namespace renodx::addons::dlss5::ui::layer_view
