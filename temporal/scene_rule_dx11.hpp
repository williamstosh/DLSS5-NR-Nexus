/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <memory>

#include "../third_party/mfg-unlocker/source/native/scene_feed/scene_graph.h"
#include "scene_inputs_dx11.hpp"
#include "scene_motion_encoding.hpp"
#include "scene_program.hpp"
#include "scene_rule.hpp"

namespace renodx::addons::dlss5::scene_feed::dx11::discovery {

// Output registers belong to the producer. Their role follows the actual
// subresource until the next write, never a same-numbered input register.
struct ProgramWrite {
  database::State motion : 2 = database::State::UNKNOWN;
  database::State depth : 2 = database::State::UNKNOWN;
  database::State history : 2 = database::State::UNKNOWN;
#if defined(NR_NEXUS_DEV_CONTROL)
  database::RuleUse motion_rule, depth_rule;
#endif
};

// The observer compacts the actual views in register order. Unbound
// registers and a stencil alias can both change these indices each draw.
struct ProgramRoles {
  uint32_t color = UINT32_MAX, history = UINT32_MAX, output = UINT32_MAX;
  uint32_t depth = UINT32_MAX, motion = UINT32_MAX, unsupported_motion = UINT32_MAX;
  uint32_t hint_motion = UINT32_MAX, hint_depth = UINT32_MAX, hint_history = UINT32_MAX;
  std::array<ProgramWrite, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> writes{};
  struct DepthAttachment {
    Surface surface;
    ComPtr<ID3D11Texture2D> texture;
    database::State state = database::State::UNKNOWN;
  };
  const DepthAttachment* attachment = nullptr;

#if defined(NR_NEXUS_DEV_CONTROL)
  database::RuleUse motion_rule, depth_rule;
#endif

  using ShaderBindings = std::shared_ptr<const database::program::Bindings>;
  static ProgramRoles Read(Pass* pass, ShaderBindings* projection = nullptr) noexcept {
    return Resolve(pass, database::program::Read(pass->shader.program), projection);
  }

  static ProgramRoles Resolve(Pass* pass, const ShaderBindings& program, ShaderBindings* projection,
                              const DepthAttachment* dsv = nullptr) noexcept {
    if (!program) return {};
    using enum database::Field;
    const auto find = [](const auto& views, uint32_t count, uint32_t slot) {
      const auto end = views.begin() + count;
      const auto view = std::lower_bound(views.begin(), end, slot,
                                         [](const Surface& surface, uint32_t reg) { return surface.slot < reg; });
      if (view == end || view->slot != slot || !view->id || view->mip || view->samples != 1) return UINT32_MAX;
      return static_cast<uint32_t>(view - views.begin());
    };
    const auto srv = [&](database::Field field) {
      const auto& binding = program->Get(field);
      if (!binding.Known() || binding.method != "shader.srv") return UINT32_MAX;
      const auto index = find(pass->inputs, pass->input_count, binding.slot);
      if (index == UINT32_MAX) return UINT32_MAX;
      const auto& surface = pass->inputs[index];
      return binding.Srv(surface.slot, surface.format) ? index : UINT32_MAX;
    };
    const auto picture = [&](database::Field field) {
      const auto index = srv(field);
      return index != UINT32_MAX && ::scene_feed::live_policy::PictureFormat(pass->inputs[index].format)
          ? index : UINT32_MAX;
    };
    ProgramRoles roles;
    if (dsv && dsv->state != database::State::UNKNOWN && dsv->surface.id) roles.attachment = dsv;
    if (program->Get(COLOR).Direct()) roles.color = picture(COLOR);
    (program->Get(HISTORY).Direct() ? roles.history : roles.hint_history) = picture(HISTORY);
    const auto& target = program->Get(PASS);
    if (target.Direct() && target.method == "shader.output" && target.value == (pass->compute ? "uav" : "rtv")) {
      const auto index = find(pass->outputs, pass->output_count, target.slot);
      if (index != UINT32_MAX && target.Fits(pass->outputs[index].format)
          && ::scene_feed::live_policy::PictureFormat(pass->outputs[index].format)) {
        roles.output = index;
      }
    }
    if (const auto index = srv(DEPTH); index != UINT32_MAX) {
      auto& input = pass->inputs[index];
      const auto& binding = program->Get(DEPTH);
      const auto& value = binding.value;
      if ((value == "srv" || value == "srv.x") && input.kind == Kind::DEPTH) {
        (binding.Direct() ? roles.depth : roles.hint_depth) = index;
        const auto& camera = program->Get(CAMERA);
        if (projection && binding.Direct() && camera.Direct() && camera.method == "shader.cbv"
            && ((camera.count == 3 && (camera.value == "inverse-vp-origin" || camera.value == "inverse-vp-prev"))
                || (camera.count == 4 && camera.value == "inverse-vp-origin-xyw"))) {
          *projection = program;
        }
      } else if (binding.Direct() && value == "srv.x.linear" && LinearViewDepthFormat(input.format)) {
        input.depth_encoding = DepthEncoding::LINEAR_X;
        roles.depth = index;
        const auto& camera = program->Get(CAMERA);
        if (projection && camera.Direct() && camera.method == "shader.cbv"
            && ((camera.value == "vp-prev" && camera.count == 3) || (camera.value == "vp" && camera.count == 2))) {
          *projection = program;
        }
      } else if (binding.Direct() && input.format == DXGI_FORMAT_R16G16B16A16_FLOAT
                 && (value == "srv.w.linear" || value == "srv.w.signed-square")) {
        input.depth_encoding = (value == "srv.w.linear" ? DepthEncoding::LINEAR_W : DepthEncoding::SIGNED_SQUARE_W);
        roles.depth = index;
      }
    }
    if (const auto index = srv(MOTION); index != UINT32_MAX) {
      auto& input = pass->inputs[index];
      const auto& binding = program->Get(MOTION);
      const auto encoding = ParseMotionEncoding(binding.value, binding.Direct());
      if (encoding.Supported(input.format)) {
        input.motion_encoding = encoding;
        (binding.Direct() ? roles.motion : roles.hint_motion) = index;
      } else if (binding.Direct()) {
        // A known non-XY channel cannot be retried as ordinary XY data.
        roles.unsupported_motion = index;
      }
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto rule = [&](database::Field field, database::RuleUse::Method method) {
      const auto& value = (method == database::RuleUse::Method::RTV || method == database::RuleUse::Method::UAV)
          ? program->Output(field) : program->Get(field);
      return database::RuleUse{value.layout, value.format, method, value.source, value.Direct()};
    };
    using Method = database::RuleUse::Method;
    if (roles.motion != UINT32_MAX) roles.motion_rule = rule(MOTION, Method::SRV);
    if (roles.depth != UINT32_MAX) roles.depth_rule = rule(DEPTH, Method::SRV);
    if (roles.attachment) roles.depth_rule = rule(DEPTH, Method::DSV);
#endif
    for (auto field : {MOTION, DEPTH, HISTORY}) {
      const auto& binding = program->Output(field);
      if (!binding.Known() || binding.method != (pass->compute ? "shader.uav" : "shader.rtv")
          || binding.value != (pass->compute ? "uav" : "rtv")) continue;
      const auto i = find(pass->outputs, pass->output_count, binding.slot);
      if (i == UINT32_MAX || !binding.Fits(pass->outputs[i].format)) continue;
      const auto& view = pass->outputs[i];
      if (field == MOTION && MotionEncoding{}.Supported(view.format)) {
        roles.writes[i].motion = binding.state;
#if defined(NR_NEXUS_DEV_CONTROL)
        roles.writes[i].motion_rule = rule(field, pass->compute ? Method::UAV : Method::RTV);
#endif
      } else if (field == DEPTH && view.kind == Kind::DEPTH && program->pass != "linear-depth") {
        roles.writes[i].depth = binding.state;
#if defined(NR_NEXUS_DEV_CONTROL)
        roles.writes[i].depth_rule = rule(field, pass->compute ? Method::UAV : Method::RTV);
#endif
      } else if (field == HISTORY && ::scene_feed::live_policy::PictureFormat(view.format)) {
        roles.writes[i].history = binding.state;
      }
    }
    return roles;
  }
};

// The two hash namespaces name the same bytecode. Graph::Describe's shape
// also includes this frame's history, which is not a persistent binding.
struct BindingLayout {
  uint64_t primary = 0, upstream = 0;

  // The history tracker already visits every typed view. Fold both hash
  // namespaces into that walk, even when D and stencil share a resource.
  template <class Observe>
  static BindingLayout Visit(const Pass& pass, bool identify, Observe observe) noexcept {
    using ::scene_feed::graph::Mix;
    const auto seed = [&](uint32_t algorithm, uint32_t identity) {
      auto hash = Mix(1469598103934665603ull, algorithm);
      hash = Mix(hash, identity);
      hash = Mix(hash, pass.compute);
      hash = Mix(hash, pass.input_count);
      return Mix(hash, pass.output_count);
    };
    const bool crc = identify && pass.shader.reflected && pass.shader.crc32 && database::Ready();
    const bool fnv = crc && pass.shader.taa_fnv32;
    BindingLayout result{(crc ? seed(1, pass.shader.crc32) : 0), (fnv ? seed(2, pass.shader.taa_fnv32) : 0)};
    const auto add = [&](const Surface& surface) {
      const auto binding = (uint64_t{surface.slot} << 32) | uint32_t(surface.format);
      observe(surface, binding);
      if (crc) result.primary = Mix(result.primary, binding);
      if (fnv) result.upstream = Mix(result.upstream, binding);
    };
    for (uint32_t i = 0; i < pass.input_count; ++i) add(pass.inputs[i]);
    for (uint32_t i = 0; i < pass.output_count; ++i) add(pass.outputs[i]);
    return result;
  }

  static BindingLayout Of(const Pass& pass) noexcept {
    return Visit(pass, true, [](const Surface&, uint64_t) {});
  }
};

// A slot recipe knows only where to look. The graph still owns writes,
// the previous output, display association and the lifetime of each view.
struct BindingRule {
  database::Key key;
  uint64_t primary = 0;
  const char* name = nullptr;
  uint32_t slot = UINT32_MAX, output = UINT32_MAX, index = UINT32_MAX;
  uint32_t observed = UINT32_MAX, destination = UINT32_MAX;
  database::State state = database::State::UNKNOWN;
  database::Evidence sent = database::Evidence::LOOKUP;
#if defined(NR_NEXUS_DEV_CONTROL)
  database::Source origin = database::Source::NONE;

  database::RuleUse Applied() const noexcept {
    if (state == database::State::UNKNOWN || slot == UINT32_MAX || slot != observed) return {};
    return {key.layout, key.format, database::RuleUse::Method::TEMPORAL, origin, Direct(observed)};
  }
#endif

  void Read(BindingLayout layout, const char* method, database::Field field, DXGI_FORMAT format,
            const char* value, uint32_t slots = D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT) noexcept {
    if (primary == layout.primary && key.format == uint32_t(format)) return;
    *this = {};
    if (!layout.primary || !format) return;
    primary = layout.primary;
    name = value;
    key = {.api = database::Api::DX11, .field = field, .format = uint32_t(format),
           .layout = primary, .method = method};
    const bool picture = field == database::Field::PASS;
    const auto read = [&](uint64_t fingerprint) {
      auto candidate = key;
      candidate.layout = fingerprint;
      const auto result = database::Lookup(candidate);
      const auto& recipe = result.recipe;
      if (!result.Known() || result.state <= state || recipe.count != (picture ? 2u : 1u)
          || std::memcmp(recipe.value, value, std::strlen(value) + 1) || recipe.words[0] >= slots
          || (picture && recipe.words[1] >= D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT)) return;
      key = candidate;
      state = result.state;
#if defined(NR_NEXUS_DEV_CONTROL)
      origin = result.source;
#endif
      slot = recipe.words[0];
      if (picture) {
        output = recipe.words[1];
      }
    };
    read(primary);
    if (layout.upstream && state != database::State::CONFIRMED) {
      read(layout.upstream);
    }
  }

  template <class Source>
  uint32_t Index(uint32_t count, const Source& input) noexcept {
    if (slot == UINT32_MAX) return count;
    if (index < count && input(index).slot == slot) return index;
    index = 0;
    while (index < count && input(index).slot != slot) ++index;
    return index;
  }

  bool Direct(uint32_t source) const noexcept {
    return state == database::State::CONFIRMED && source == slot;
  }

  void Select(uint32_t source, uint32_t target = UINT32_MAX) noexcept {
    if (source == observed && target == destination) return;
    observed = source;
    destination = target;
    sent = database::Evidence::LOOKUP;
  }

  void Report(database::Evidence evidence) noexcept {
    using enum database::Evidence;
    if (!primary || observed == UINT32_MAX || sent == PROVEN || sent == evidence) return;
    if (state == database::State::CONFIRMED && (evidence != PROVEN || (slot == observed && output == destination))) return;
    database::Recipe recipe;
    recipe.Set(name);
    recipe.count = (destination == UINT32_MAX ? 1u : 2u);
    if (state == database::State::CONFIRMED) {
      // Missing views are not contradictions. Only a different binding
      // proven on this exact layout can retire a confirmed reading.
      recipe.words[0] = slot;
      if (recipe.count == 2) {
        recipe.words[1] = output;
      }
      database::Record(key, recipe, CONTRADICTION);
      state = database::State::UNKNOWN;
      slot = output = UINT32_MAX;
    }
    recipe.words[0] = observed;
    if (recipe.count == 2) {
      recipe.words[1] = destination;
    }
    database::Record(key, recipe, evidence);
    sent = evidence;
    if (evidence == PROVEN) {
      // Local evidence may promote this slot immediately. Refresh on that
      // edge only; an old or differently shaped answer cannot replace it.
      const auto update = database::Lookup(key);
      if (update.Known() && update.recipe.count == recipe.count
          && !std::memcmp(update.recipe.value, name, std::strlen(name) + 1)
          && update.recipe.words[0] == observed && (recipe.count == 1 || update.recipe.words[1] == destination)) {
        state = update.state;
#if defined(NR_NEXUS_DEV_CONTROL)
        origin = update.source;
#endif
        slot = observed;
        output = destination;
      }
    }
  }
};

}  // namespace renodx::addons::dlss5::scene_feed::dx11::discovery
