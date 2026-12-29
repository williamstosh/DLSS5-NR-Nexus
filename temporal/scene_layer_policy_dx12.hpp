/*
 * Copyright (C) 2026
 * Copyright (c) 2026 ImDreamt
 * Portions adapted from MFG Unlocker, Copyright (c) 2026 Michael Robles.
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include "scene_offscreen_layer_dx12.hpp"
#include "scene_layer_rule.hpp"
#include "scene_program.hpp"
#include "scene_shader_metadata_dx12.hpp"

namespace renodx::addons::dlss5::internal::scene_layers {
namespace layers = ::scene_feed::layers;
namespace api = reshade::api;

// Slot numbers are resolved by each API's existing descriptor walk. Keep
// typed views here, before picture selection collapses aliases and sRGB.
struct ProgramLayers {
  layers::Read scene{}, panel{};
  uint64_t layout = 0;
  bool display = false, transmittance = false;

  void Bind(const scene_feed::database::program::Bindings& program, scene_feed::database::Field role,
            const layers::Read& image) noexcept {
    const auto& binding = program.Get(role);
    if (!binding.Direct() || !image.id) return;
    if (role == scene_feed::database::Field::HUDLESS) {
      scene = image;
      display = binding.value == "srv.display";
      layout = program.layout;
    } else if (role == scene_feed::database::Field::UI) {
      panel = image;
      transmittance = binding.value == "srv.transmittance";
      layout = program.layout;
    }
  }
};

// live_d3d12.cpp Blend/FlatBlend, using the accepted ReShade PSO description.
// A test on an unbound DSV cannot disqualify a screen-space draw.
struct Pipeline {
  layers::Draw normal = layers::Draw::Unknown;
  layers::Draw flat = layers::Draw::Unknown;
};

inline Pipeline Classify(const api::blend_desc& blend, bool tests) {
  using Factor = api::blend_factor;
  if (blend.alpha_to_coverage_enable || blend.logic_op_enable[0]
      || (blend.render_target_write_mask[0] & 7u) != 7u) return {};
  auto kind = layers::Draw::Unknown;
  if (!blend.blend_enable[0]) {
    kind = layers::Draw::Opaque;
  } else if (blend.color_blend_op[0] == api::blend_op::add) {
    const auto src = blend.source_color_blend_factor[0];
    const auto dst = blend.dest_color_blend_factor[0];
    if (dst == Factor::one_minus_source_alpha && (src == Factor::one || src == Factor::source_alpha)) {
      kind = layers::Draw::Alpha;
    } else if (src == Factor::one && dst == Factor::zero) {
      return {.flat = layers::Draw::Opaque};
    }
  }
  return {.normal = tests ? layers::Draw::Unknown : kind, .flat = kind};
}

inline constexpr GUID PIPELINE_TAG{0x93eda840, 0x43d0, 0x4927, {0x84, 0x51, 0xa2, 0xe9, 0xf9, 0xf6, 0xe3, 0x0f}};

// The PSO outlives the current demand. Preserve only the immutable blend
// classification at creation, like the depth writer tag.
inline void Remember(ID3D12PipelineState* state, const api::blend_desc& blend, bool tests) {
  const auto tag = Classify(blend, tests);
  if (tag.flat != layers::Draw::Unknown) {
    state->SetPrivateData(PIPELINE_TAG, sizeof(tag), &tag);
  }
}

enum class Origin : uint8_t { NONE, DIRECT, OFFSCREEN, REDRAW, APART };

template <typename Snapshot>
struct Drawing {
  layers::ListShare part;
  Snapshot before{};
  Origin origin = Origin::NONE;
  bool uncertain = false;
  scene_feed::layer_rule::Sample rule;

  void Lose() {
    part.Lose();
    before = {};
    origin = Origin::NONE;
    rule = {};
    uncertain = false;
  }

  void Replace(bool joined = false) {
    part.Draw(true);
    before = {};
    origin = Origin::NONE;
    rule = {};
    uncertain = joined;
  }

  bool Draw(layers::Draw kind, bool whole, uint32_t vertices, uint32_t instances) {
    if (!vertices || !instances) return false;
    if (kind == layers::Draw::Opaque && whole && instances == 1
        && (vertices == 3 || vertices == 4 || vertices == 6)) {
      Replace();
    } else if (kind == layers::Draw::Alpha && vertices >= 6 && vertices % 3 == 0) {
      return part.Draw(false) == layers::Step::Save;
    } else {
      Lose();
    }
    return false;
  }
};

template <typename Snapshot>
struct Boundary {
  layers::Frame frame;
  Snapshot before{};
  Origin origin = Origin::NONE;
  bool uncertain = false;
  scene_feed::layer_rule::Sample rule;

  // Whole() also accepts a known offscreen source with no draws. A swap
  // buffer needs a real replacement first; an empty recording proves nothing.
  bool NothingOver() const noexcept { return frame.drawn && frame.Whole() && !uncertain; }

  void Add(const Drawing<Snapshot>& recording) {
    auto share = recording.part;
    share.saved = bool(recording.before);
    // ListShare assumes that guessed layers overwrite one common texture.
    // Here each list retains its own snapshot, so the first survives.
    if (frame.saved && !share.replaced && !share.lost) {
      share.saved = false;
    }
    frame.Add(share);
    if (share.replaced || share.lost) {
      uncertain = recording.uncertain;
    }
    if (share.saved && frame.saved) {
      before = recording.before;
      origin = recording.origin;
      rule = recording.rule;
    }
    if (!frame.saved) {
      before = {};
      origin = Origin::NONE;
      rule = {};
    }
  }

  // LastCopyLocked: only the source writes BEFORE the copy contribute. A
  // later use of that texture, even on this list, belongs to another image.
  bool Display(Drawing<Snapshot> output, Boundary source, const Drawing<Snapshot>& prefix) {
    source.Add(prefix);
    if (source.frame.Kept()) {
      output.before = source.before;
      output.origin = source.origin;
      output.rule.Include(source.rule);
      output.part.over += source.frame.over;
    } else if (source.uncertain || !source.frame.Whole()) {
      output.uncertain = true;
    }
    Add(output);
    return source.frame.Kept();
  }
};
}  // namespace renodx::addons::dlss5::internal::scene_layers
