/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once
#include "../temporal_fg_api.hpp"
#include "layer_view_owned_dx12.hpp"

namespace renodx::addons::dlss5::ui::layer_view {
// FSR runs in an independent implementation DLL. Route its actual accepted
// guide binding back into the add-on's same consumer/preview state, not into
// a second instance of the UI globals inside that DLL.
inline void* ObserveCompanionFg(temporal_backend::FgGuideEventDx12 event,
    const temporal_backend::FgGuideObservationDx12* frame, void* cookie, uint64_t value) noexcept {
  using E = temporal_backend::FgGuideEventDx12;
  try {
    if (event == E::QUERY) return ObserveWanted(Reader::FG) ? reinterpret_cast<void*>(uintptr_t{1}) : nullptr;
    if (event == E::RECORD) {
      if (!frame || !ObserveWanted(Reader::FG) || !frame->commands) return nullptr;
      ComPtr<ID3D12Device> device;
      if (FAILED(frame->commands->GetDevice(IID_PPV_ARGS(&device)))) return nullptr;
      auto ticket = std::make_unique<OwnedGuideCapture>();
      const auto m = Dx12Plane(frame->motion, 0, 0, frame->width, frame->height);
      const auto d = Dx12Plane(frame->depth, 0, 0, frame->width, frame->height,
                               frame->fixed_depth ? Origin::PLANE : Origin::UNKNOWN);
      const auto c = Dx12Plane(frame->color, 0, 0, frame->output_width, frame->output_height);
      Details details{.api = Api::DX12, .consumer = Reader::FG, .device = reinterpret_cast<uintptr_t>(device.Get()),
          .context = frame->context, .color = c.resource, .epoch = frame->epoch, .sequence = frame->sequence,
          .motion = m, .depth = d, .motion_scale_x = frame->scale_x, .motion_scale_y = frame->scale_y,
          .jitter_x = frame->jitter_x, .jitter_y = frame->jitter_y, .jitter_known = true, .reset = frame->reset,
          .depth_direction_known = true, .depth_near_one = frame->inverted_depth,
          .render_width = frame->width, .render_height = frame->height,
          .output_width = frame->output_width, .output_height = frame->output_height};
      Inputs view{.depth = d.region, .motion = m.region, .current = c.region,
          .motion_to_uv_x = frame->width ? frame->scale_x / frame->width : 0.f,
          .motion_to_uv_y = frame->height ? frame->scale_y / frame->height : 0.f,
          .depth_direction_known = true, .depth_near_one = frame->inverted_depth,
          .picture_encoding = OutputEncoding(frame->color_space)};
      static std::mutex mutex;
      static std::unordered_map<uintptr_t, std::unique_ptr<CaptureDx12>> captures;
      std::lock_guard lock(mutex);
      auto& capture = captures[details.device];
      if (!capture) capture = std::make_unique<CaptureDx12>();
      constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      // The common capture selects the actual GUI's preview transport.
      ticket->Record(*capture, frame->commands, details, view,
          {.depth = Dx12Read(d, true), .motion = Dx12Read(m), .current = Dx12Read(c)},
          // All companion tickets here are recorded on the context's own
          // serial DIRECT queue (FG window, Opti FFX or Vulkan generator).
          // The preceding accepted submission on that exact owner's fence
          // orders its private history copy; the GUI still waits for actual completion.
          {read, read, frame->color_state}, frame->fence, true);
      return ticket.release();
    }
    auto* ticket = static_cast<OwnedGuideCapture*>(cookie);
    if (!ticket) return nullptr;
    switch (event) {
      case E::SUBMITTED: ticket->Submitted(); ticket->Signaled(value); break;
      case E::ACCEPTED: ticket->Accept(ticket->details.reset); break;
      case E::DISCARD: delete ticket; break;
      default: break;
    }
  } catch (...) {}
  return nullptr;
}
} // namespace renodx::addons::dlss5::ui::layer_view
