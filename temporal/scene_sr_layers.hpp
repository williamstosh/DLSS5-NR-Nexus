/*
 * Copyright (C) 2026
 * Portions adapted from MFG Unlocker, Copyright (c) 2026 Michael Robles.
 * SPDX-License-Identifier: MIT
 */
#pragma once

// Included after present_path.hpp. A retained slot belongs to the SR list,
// not to the observer's two rotating detector surfaces.
namespace scene_layers {

struct SrTurn {
  native_fg_input::Receipt before, after;
  bool quiet = false;
  bool exported = false;

  // The owner's runtime lock protects the existing snapshot pool and stream.
  void Begin(PresentStream& stream, ID3D12Device* device, ID3D12CommandQueue* queue,
             const D3D12_RESOURCE_DESC& input, const D3D12_RESOURCE_DESC& output) {
    const auto epoch = stream.temporal_epoch;
    const auto sequence = stream.temporal_source.pair.current.source.sequence;
    const auto& game = stream.native_input;
    const auto fits = [&](const native_fg_input::Image& image) {
      auto shape = input;
      if (image.texture && native_dlaa::internal::PackedLayer(input.Format, image.texture->GetDesc().Format)) {
        shape.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
      }
      return image.FitsLayer(shape);
    };
    if (game.Matches(stream.temporal_frontend, epoch, sequence) && fits(game.hudless)
        && game.hudless.Ready(queue, device)) {
      before.hudless = game.hudless;
      if (game.ui.FitsLayer(input) && game.ui.texture != game.hudless.texture && game.ui.Ready(queue, device)) {
        before.ui = game.ui;
      }
    } else if (const auto* found = Current(stream.discovered_layers, epoch, sequence);
               found && fits(found->hudless)) {
      const auto& h = found->hudless;
      if (!renodx::utils::directx::SameNativeObject(queue, stream.discovered_layers->work.queue.Get())) {
        const auto& producer = h.snapshot->read;
        if (producer && FAILED(queue->Wait(producer.fence.Get(), producer.value))) return;
      }
      before.hudless = h;
    } else {
      quiet = NothingOver(stream.discovered_layers, epoch, sequence);
      if (!quiet) return;
    }
    before.epoch = after.epoch = epoch;
    before.sequence = after.sequence = sequence;
    // Export in SR's color domain. The output pass later supplies the same
    // transfer as the complete picture to the active layer consumer.
    if (!stream.temporal_fg_layers) return;
    const bool pack = before.hudless.texture
        && native_dlaa::internal::PackedLayer(output.Format, before.hudless.texture->GetDesc().Format);
    auto shape = output;
    if (pack) shape.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    auto copy = native_fg_input::Acquire(pack ? native_fg_input::Role::PACKED_HUDLESS
                                             : native_fg_input::Role::HUDLESS, device, shape);
    if (!copy) return;
    copy->recording.reset();
    after.hudless = {.texture = copy->image, .state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                     .identity = reinterpret_cast<uintptr_t>(copy->image.Get()),
                     .width = static_cast<uint32_t>(output.Width), .height = output.Height, .snapshot = copy,
                     .separated_overlay = before.hudless.separated_overlay};
  }

  native_dlaa::PresentLayerDx12 Input(bool edited = false) noexcept {
    const auto& h = edited ? before.edited_hudless : before.hudless;
    const auto& ui = edited ? before.edited_ui : before.ui;
    if (!h.texture && !quiet) return {};
    if (ui.texture && ui.FitsLayer(after.hudless.texture ? after.hudless.texture->GetDesc() : D3D12_RESOURCE_DESC{})) {
      after.ui = ui;
    }
    return {.clean = h.texture.Get(), .state = h.state, .exported = after.hudless.texture.Get(),
            .ui = ui.texture.Get(), .ui_state = ui.state, .clean_owner = h.snapshot,
            .export_owner = after.hudless.snapshot, .ui_owner = ui.snapshot,
            .vertex = ::scene_feed::dxbc::EnlargeVS,
            .overlay = ui.texture ? ::scene_feed::dxbc::EnlargePS : ::scene_feed::dxbc::InterfacePS,
            .pack = ::scene_feed::dxbc::EnlargePS, .quiet = quiet};
  }

  // A same-size fallback copied the input, including any preceding NR
  // group, to the output. Its clean counterpart can be borrowed as-is.
  // Leave a missing edit empty rather than pairing two different images.
  void ForwardCopy(bool edited) noexcept {
    after.hudless = edited ? before.edited_hudless : before.hudless;
    after.ui = edited ? before.edited_ui : before.ui;
    exported = after.hudless.texture != nullptr;
  }

  void Deliver(PresentStream& stream, ID3D12Fence* fence, uint64_t value) noexcept {
    if (!exported || !after.hudless.texture || !fence || !value || value == UINT64_MAX) return;
    after.hudless.MarkRead({fence, value});
    stream.sr_layers = std::move(after);
  }
};

}  // namespace scene_layers
