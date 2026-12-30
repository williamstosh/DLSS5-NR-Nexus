/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <span>

#include "../temporal/scene_taa_sampling.hpp"
#include "scene_camera_vs.hpp"
#include "scene_legacy_draw.hpp"

namespace renodx::addons::dlss5::bridge::legacy {

struct CameraReading {
  SceneProjection camera;
  std::array<float, 2> jitter{};
  bool jitter_known = false;
};

// Register uploads have no underlying API resource. Expose them to the
// existing VS picker through a private buffer, never through a game handle.
class CameraObserver {
  using Offset = bool (*)(uint32_t, uint32_t, float&, float&) noexcept;
  struct Registers {
    std::array<float, 1024> values;
    uint32_t extent = 0;
    bool dirty = false;

    void Set(uint32_t first, uint32_t count, const void* data) noexcept {
      if (!data || !count || first >= values.size()) return;
      count = (std::min)(count, static_cast<uint32_t>(values.size()) - first);
      if (first > extent) std::fill(values.begin() + extent, values.begin() + first, std::numeric_limits<float>::quiet_NaN());
      std::memcpy(values.data() + first, data, count * sizeof(float));
      extent = (std::max)(extent, first + count);
      dirty = true;
    }
  };

  struct Phase {
    Surface color;
    ::scene_feed::live_policy::SceneRegion region;
    uint64_t frame = 0, generation = 0, shape = 0, pipeline = 0;
    float jitter_x = 0, jitter_y = 0;
    bool phase = false;
    uint64_t shader_layout = 0;
    database::Api api = database::Api::SOURCE;
  };
  struct History {
    ::renodx::addons::dlss5::scene_feed::taa::Sampling<Phase> sampling;
    uint64_t pipeline = 0, shape = 0, last = 0, shader_layout = 0;
    uint32_t order = 0;
    CameraReading reading;
  };
  struct State {
    api::device_api api_type{};
    database::Api source_api = database::Api::SOURCE;
    uint64_t generation = 0, sequence = 0;
    uint32_t width = 0, height = 0;
    Offset offset = nullptr;
    camera_vs::Observer buffers, registers;
    camera_vs::Tally bound, pushed;
    std::array<api::buffer_range, camera_vs::kSlots> pixel{};
    Registers vs, ps;
    uint64_t program = 0;
    uint32_t uniform_block = 0;
    Clip clip;
    uint32_t rank = 0;
    bool measured = false, directed = false, past_tonemap = false;
    ::scene_feed::live_policy::CameraOffsets offsets;
    uint64_t directed_frame = 0;
    CameraReading view;
    // Keep two simultaneous layouts separate when an intermediate TAA
    // (e.g. a reflection) precedes the displayed pass. Histories allocate
    // their rows lazily, only if the pass actually had readable uniforms.
    std::array<History, 2> histories;

    bool Gl() const noexcept { return api_type == api::device_api::opengl; }

    void Upload() noexcept {
      constexpr api::resource bank{1};
      if (!vs.dirty || vs.extent < 16) return;
      vs.dirty = false;
      if (!registers.Known(bank)) {
        const api::resource_desc desc(sizeof(vs.values), api::memory_heap::cpu_only, api::resource_usage::constant_buffer);
        registers.Init(bank, desc, nullptr);
        const api::buffer_range range{bank, 0, UINT64_MAX};
        registers.Bind({{}, 0, 0, 1, api::descriptor_type::constant_buffer, &range});
      }
      registers.Update(bank, 0, vs.extent * sizeof(float), vs.values.data(), &pushed);
    }

    CameraReading Read() noexcept {
      if (measured) return view;
      measured = true;
      const auto pick = [&](camera_vs::Observer& observer, const camera_vs::Tally& draws) {
        view.camera = observer.Pick(draws);
        if (view.camera) view.jitter_known = observer.Jitter(view.jitter);
      };
      if (!directed) {
        pick(buffers, bound);
        if (!view.camera) pick(registers, pushed);
      }
      if (!view.camera) return view;
      // Work in the source image's orientation and original device Z.
      // Depth conversion to the bridge's reverse Z happens downstream.
      auto& m = view.camera.world_to_clip;
      const double span = static_cast<double>(clip.max_depth) - clip.min_depth;
      const double scale = clip.zero_to_one ? span : span * .5;
      const double bias = clip.min_depth + (clip.zero_to_one ? 0. : scale);
      for (uint32_t i = 0; i < 4; ++i) {
        if (clip.upper_left) m[4 + i] = -m[4 + i];
        m[8 + i] = scale * m[8 + i] + bias * m[12 + i];
      }
      if (clip.upper_left) view.jitter[1] = -view.jitter[1];
      return view;
    }

    History& Track(const Pass& pass) noexcept {
      auto* oldest = &histories.front();
      History* compatible = nullptr;
      for (auto& h : histories) {
        if (h.pipeline == pass.pipeline && h.shape == pass.layout) {
          if (h.last == sequence && h.order == pass.order) return h;
          if (h.last != sequence && !compatible) compatible = &h;
        }
        if (h.last < oldest->last) oldest = &h;
      }
      return compatible ? *compatible : *oldest;
    }

    std::span<const float> Pixel(uint32_t slot) const noexcept {
      return buffers.BoundRange(pixel[slot]);
    }
  };
  std::unique_ptr<State> state_;

 public:
  void Reset() noexcept { state_.reset(); }

  void Begin(api::device_api api_type, uint64_t generation, uint64_t sequence, uint32_t width, uint32_t height,
             const Demand& demand, Offset offset = nullptr) noexcept {
    if (!demand.camera && !demand.temporal && !demand.motion) return Reset();
    if (state_ && (state_->api_type != api_type || state_->generation != generation || sequence < state_->sequence)) Reset();
    if (!state_) state_.reset(new (std::nothrow) State{});
    if (!state_) return;
    auto& s = *state_;
    s.api_type = api_type;
    s.source_api = demand.source_api;
    s.generation = generation;
    s.sequence = sequence;
    s.offset = offset;
    s.width = width;
    s.height = height;
    s.bound = {};
    s.pushed = {};
    s.rank = 0;
    s.measured = s.directed = s.past_tonemap = false;
    s.view = {};
    if (s.Gl()) {
      s.vs.extent = s.ps.extent = s.uniform_block = 0;
      s.program = 0;
    }
  }

  void Init(api::device*, const api::resource_desc& desc, const api::subresource_data* data, api::resource_usage,
            api::resource resource) noexcept {
    if (state_) state_->buffers.Init(resource, desc, data, true);
  }

  void Destroy(api::resource resource) noexcept {
    if (!state_) return;
    state_->buffers.Destroy(resource);
    for (auto& range : state_->pixel) {
      if (range.buffer == resource) range = {};
    }
  }

  void Copy(api::resource resource) noexcept {
    if (state_) state_->buffers.Invalidate(resource, &state_->bound);
  }

  void Update(api::device*, const void* data, api::resource resource, uint64_t offset, uint64_t size) noexcept {
    if (state_) state_->buffers.Update(resource, offset, size, data, &state_->bound);
  }

  void Map(api::device*, api::resource resource, uint64_t offset, uint64_t bytes, api::map_access access,
           void** data) noexcept {
    if (!state_ || access == api::map_access::read_only) return;
    // GL does not allow reading a mapping made without GL_MAP_READ_BIT.
    const bool readable = access == api::map_access::read_write
        || (state_->api_type == api::device_api::d3d10 && access == api::map_access::write_discard);
    state_->buffers.Map(resource, offset, bytes, readable && data ? *data : nullptr, &state_->bound);
  }

  void Unmap(api::device*, api::resource resource) noexcept {
    if (state_) state_->buffers.Unmap(resource, &state_->bound);
  }

  void Descriptors(api::command_list* list, api::shader_stage stages, api::pipeline_layout, uint32_t,
                   const api::descriptor_table_update& update) noexcept {
    if (!state_ || update.type != api::descriptor_type::constant_buffer) return;
    auto& s = *state_;
    const auto* ranges = static_cast<const api::buffer_range*>(update.descriptors);
    for (uint32_t i = 0; i < update.count && update.binding + i < s.pixel.size(); ++i) {
      const auto range = ranges ? ranges[i] : api::buffer_range{};
      if (list && range.buffer.handle && !s.buffers.Known(range.buffer)) {
        auto* device = list->get_device();
        auto desc = device->get_resource_desc(range.buffer);
        // A GL buffer can be initialized under a different target. This
        // binding proves its current use as a UBO.
        desc.usage |= api::resource_usage::constant_buffer;
        s.buffers.Init(range.buffer, desc, nullptr, true);
      }
      if ((stages & (api::shader_stage::pixel | api::shader_stage::compute)) != 0) s.pixel[update.binding + i] = range;
    }
    if ((stages & api::shader_stage::vertex) != 0) s.buffers.Bind(update);
  }

  void ForgetProgram(uint64_t pipeline) noexcept {
    if (!state_ || !state_->Gl() || state_->program != pipeline) return;
    state_->program = 0;
    state_->vs.extent = state_->ps.extent = state_->uniform_block = 0;
  }

  void Constants(api::command_list*, api::shader_stage stages, api::pipeline_layout, uint32_t param,
                 uint32_t first, uint32_t count, const void* data, uint64_t pipeline = 0) noexcept {
    if (!state_ || !data || !count) return;
    auto& s = *state_;
    if (s.api_type == api::device_api::d3d9) {
      if (param == 2 && (stages & api::shader_stage::vertex) != 0) s.vs.Set(first, count, data);
      if (param == 5 && (stages & api::shader_stage::pixel) != 0) s.ps.Set(first, count, data);
    } else if (s.Gl() && param == 4) {
      if (s.program != pipeline) {
        s.vs.extent = s.ps.extent = s.uniform_block = 0;
        s.program = pipeline;
      }
      // The host exposes GL locations in units of four floats. A mat4
      // occupies one location, so an adjacent scalar must not overwrite
      // its remaining rows. Keep a separate matrix bank for the VS picker.
      if (count >= 16 && count % 16 == 0 && first < s.vs.values.size() / 4) s.vs.Set(first * 4, count, data);
      s.ps.Set(first, count, data);
      // Array offsets are relative to one upload starting at location 0.
      // Do not splice a later uniform into a partially observed matrix.
      s.uniform_block = (first ? (std::min)(first, s.uniform_block) : (std::min)(count, s.ps.extent));
    }
  }

  void Draw(const legacy::Draw& draw) noexcept {
    if (!state_ || draw.compute || (draw.colors.empty() && !draw.depth)) return;
    auto& s = *state_;
    const auto& image = draw.depth ? draw.depth : draw.colors.front();
    const auto width = image.width, height = image.height;
    if (!width || !height || s.directed) return;
    const auto clip = [&] {
      return s.Gl() ? (draw.clip ? draw.clip() : Clip{})
                    : Clip{false, true, draw.viewport.min_depth, draw.viewport.max_depth};
    };
    s.past_tonemap |= draw.program.tonemap;
    if (!s.past_tonemap && draw.program.camera != UINT32_MAX) {
      // GL supplies world-to-clip rows to a post effect. D3D9 supplies
      // columns in the VS register file of a scene-sized geometry draw.
      const auto& bank = (s.Gl() ? s.ps : s.vs);
      const bool applicable = (s.Gl() ? s.program && s.program == draw.pipeline
          : s.api_type == api::device_api::d3d9 && !draw.colors.empty() && !draw.colors.front().slot
              && draw.colors.front().width == s.width && draw.colors.front().height == s.height);
      if (applicable) {
        const auto camera = ::scene_feed::live_policy::SceneCameraAt(
            bank.values.data(), s.Gl() ? s.uniform_block : bank.extent, draw.program.camera, !s.Gl(), width, height);
        if (camera.found && !camera.turnOnly) {
          s.directed = true;
          s.measured = false;
          s.view = {};
          std::copy_n(camera.viewProjection, s.view.camera.world_to_clip.size(), s.view.camera.world_to_clip.begin());
          if (s.directed_frame + 1 != s.sequence) s.offsets = {};
          s.directed_frame = s.sequence;
          s.offsets.Add(camera.jitterX, camera.jitterY);
          if (s.offsets.Known()) {
            s.view.jitter_known = true;
            s.view.jitter = {camera.jitterX / width, camera.jitterY / height};
          }
          s.clip = clip();
          return;
        }
      }
    }
    // Prefer an output-sized geometry target over shadow and HUD draws.
    // A color-only draw can still carry a valid absolute projection.
    const uint32_t rank = 1u + (draw.depth_write ? 8u : 0u) + (draw.depth ? 4u : 0u)
        + (width == s.width && height == s.height ? 2u : 0u);
    if (rank < s.rank) return;
    if (rank > s.rank) {
      s.rank = rank;
      s.bound = {};
      s.pushed = {};
      s.measured = false;
      s.view = {};
      s.clip = clip();
    }
    if (s.measured && !s.view.camera) s.measured = false;
    s.buffers.Draw(s.bound, width, height);
    if (!s.Gl() || !s.program || s.program == draw.pipeline) {
      s.Upload();
      if (s.vs.extent >= 16) s.registers.Draw(s.pushed, width, height);
    }
  }

  CameraReading Temporal(const legacy::Draw& draw, const Pass& pass) noexcept {
    if (!state_ || !pass.temporal) return {};
    auto& s = *state_;
    auto result = s.Read();
    auto& h = s.Track(pass);
    if (h.last == s.sequence && h.order == pass.order && h.pipeline == pass.pipeline && h.shape == pass.layout) return h.reading;
    std::array<std::span<const float>, 4> values{};
    // The program is an API handle. Persist the actual effect layout and
    // constant sources in the same order that Sampling will see them.
    uint64_t layout = pass.layout;
    uint32_t count = 0;
    if (s.ps.extent && (!s.Gl() || !s.program || s.program == draw.pipeline)) {
      values[count++] = {s.ps.values.data(), s.ps.extent};
      layout = database::Layout({layout, UINT32_MAX, s.ps.extent});
    }
    for (uint32_t i = 0; i < s.pixel.size() && count < values.size(); ++i) {
      if (const auto source = s.Pixel(i); !source.empty()) {
        values[count++] = source;
        layout = database::Layout({layout, i, s.pixel[i].offset, source.size()});
      }
    }
    const auto width = pass.color.width ? pass.color.width : s.width;
    const auto height = pass.color.height ? pass.color.height : s.height;
    if (count && width && height) {
      Phase phase{pass.color, {width, height}, s.sequence, s.generation, pass.layout, pass.pipeline};
      if (pass.layout && database::Ready()) {
        // The two existing histories can describe different effects with
        // identical bindings. Keep their positions separate across runs.
        h.shader_layout = database::Layout({layout, pass.color.slot, pass.motion.slot, pass.depth.slot,
                                            pass.history.slot, pass.output.slot, draw.compute});
        const auto& histories = s.histories;
        const auto& peer = (&h == &histories.front() ? histories.back() : histories.front());
        const bool repeated = peer.last == s.sequence && peer.shader_layout == h.shader_layout;
        phase.shader_layout = database::Layout({h.shader_layout, repeated});
        phase.api = s.source_api;
      }
      try {
        h.sampling.Observe(phase, count, [&](size_t i, std::span<float> dst) {
          const auto n = (std::min)(dst.size(), values[i].size());
          std::copy_n(values[i].data(), n, dst.data());
          return n;
        });
      } catch (const std::bad_alloc&) {
        h.sampling = {};
      }
      if (phase.phase && phase.region.width && phase.region.height) {
        const float sign = s.Gl() && s.clip.upper_left ? -1.f : 1.f;
        result.jitter = {phase.jitter_x / phase.region.width, sign * phase.jitter_y / phase.region.height};
        result.jitter_known = true;
      }
    }
    h.pipeline = pass.pipeline;
    h.shape = pass.layout;
    h.last = s.sequence;
    h.order = pass.order;
    return h.reading = result;
  }

  CameraReading Finish(const Pass* selected = nullptr) noexcept {
    if (!state_) return {};
    const auto complete = [&](CameraReading reading) {
      // The engine's own sample is in clip space, including genuine
      // zero. Map to top-down UV just as in DX11's EnginePhase.
      float x = 0.f, y = 0.f;
      if (!reading.jitter_known && state_->offset && state_->offset(state_->width, state_->height, x, y)) {
        reading.jitter = {.5f * x, -.5f * y};
        reading.jitter_known = true;
      }
      return reading;
    };
    if (selected) {
      for (const auto& h : state_->histories) {
        if (h.last == state_->sequence && h.order == selected->order && h.pipeline == selected->pipeline
            && h.shape == selected->layout) return complete(h.reading);
      }
    }
    return complete(state_->Read());
  }
};

}  // namespace renodx::addons::dlss5::bridge::legacy
