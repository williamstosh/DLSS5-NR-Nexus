/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "../bridge/scene_legacy_events.hpp"

#include <array>
#include <cstdio>

#pragma warning(push)
#pragma warning(disable : 4100)
#include "vulkan_test_api_stubs.hpp"
#pragma warning(pop)

namespace {

using namespace renodx::addons::dlss5::bridge::legacy;

int failures = 0;
#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr); ++failures; } } while (false)

Surface Target(uint64_t id, api::format format = api::format::r16g16b16a16_float, uint32_t slot = 0) {
  return {.resource = {1000 + id}, .view = {2000 + id}, .id = id, .format = format, .width = 1920, .height = 1080,
          .slot = slot, .depth = events::DepthFormat(format), .storage_height = 1080};
}

const auto color = Target(1);
const auto motion = Target(2, api::format::r16g16_snorm, 1);
const auto depth = Target(3, api::format::d32_float);
const auto display = Target(4);
constexpr Demand guides{.motion = true, .depth = true, .temporal = true};

void Geometry(Graph& graph, uint64_t sequence, bool write_depth = true) {
  const std::array targets{color, motion};
  Draw geometry{.sequence = sequence, .pipeline = 100, .vertices = 72, .instances = 1, .depth_write = write_depth,
                .viewport = {0, 0, 1920, 1080}, .colors = targets, .depth = depth, .reversed = true};
  for (uint32_t i = 0; i < 24; ++i) {
    geometry.order = i + 1;
    graph.Record(geometry);
  }
}

void Temporal(bool compute) {
  Graph graph;
  for (uint64_t frame = 1; frame <= 7; ++frame) {
    graph.Begin(frame, 1920, 1080, guides);
    Geometry(graph, frame);
    const auto history = Target(10 + (frame & 1));
    const auto output = Target(11 - (frame & 1));
    Surface sampled_m = motion;
    sampled_m.view = {301};
    const std::array inputs{color, sampled_m, depth, history};
    const Draw pass{.sequence = frame, .pipeline = 101, .order = 25, .vertices = 3, .instances = 1, .compute = compute,
                    .reads = inputs, .colors = std::span(&output, 1)};
    const auto sample = graph.Record(pass);
    CHECK(sample.depth && sample.motion && sample.motion.view.handle == 301);
    CHECK(sample.depth_order == 25 && sample.motion_order == 25);
    if (frame > 1) CHECK(sample.temporal && sample.history.id == history.id && sample.color.id == color.id);
    if (frame >= 5) CHECK(sample.stable);
    graph.Transfer(display, output, false, true, 26);
    if (frame == 5) graph.ReleaseView(sampled_m.view);
    if (frame == 6) {
      const float conventional = 1;
      graph.Clear(depth, &conventional, true, 27);
    }
    if (frame == 7) graph.Destroy(motion.resource);
    const auto delivered = graph.Finish(display);
    if (frame > 1) {
      CHECK(delivered.temporal && delivered.output.id == output.id && delivered.pipeline == pass.pipeline);
      CHECK(delivered.motion_order == 25 && delivered.depth_order == 25);
    }
    if (frame == 5) CHECK(delivered.motion && !delivered.motion.view.handle);
    if (frame >= 2 && frame < 6) CHECK(delivered.linked_motion && delivered.linked_depth);
    if (frame == 6) CHECK(delivered.motion && !delivered.depth && delivered.depth.id == depth.id && delivered.reversed == true);
    if (frame == 7) CHECK(!delivered.motion && delivered.motion.id == motion.id && delivered.depth);
  }
  graph.Begin(12, 1920, 1080, guides);
  CHECK(!graph.Finish(display).motion);
}

void Independent() {
  Graph graph;
  for (uint64_t frame = 1; frame <= 3; ++frame) {
    graph.Begin(frame, 1920, 1080, guides);
    Geometry(graph, frame, frame < 3);
    if (frame == 2) {
      const auto m = graph.BeforeWrite(motion, 25);
      const auto d = graph.BeforeWrite(depth, 26);
      CHECK(m.motion_stable && !m.depth && m.motion_order == 25);
      CHECK(d.depth_stable && !d.motion && d.depth_order == 26);
      graph.Clear(motion, nullptr, true, 25);
      const float normal = 1;
      graph.Clear(depth, &normal, true, 26);
    }
    graph.Transfer(display, color, false, true, 27);
    const auto fields = graph.Finish(display);
    CHECK(!fields.temporal && fields.motion.id == motion.id);
    if (frame == 1) CHECK(fields.depth && fields.motion && fields.reversed == true);
    if (frame == 2) {
      CHECK(!fields.motion && !fields.depth && fields.depth.id == depth.id);
      CHECK(fields.motion_order == 25 && fields.depth_order == 26 && fields.reversed == true);
    }
    if (frame == 3) CHECK(fields.motion && !fields.depth.id);
  }
  graph.Begin(4, 1920, 1080, {.depth = true});
  Geometry(graph, 4);
  graph.Transfer(display, color, false, true, 25);
  const auto fields = graph.Finish(display);
  CHECK(!fields.motion && fields.depth);
}

struct Seen {
  uint32_t draws = 0, passes = 0, edits = 0;
  bool depth_write = false;
  float top = 0;
  size_t outputs = 0;
};

void OutputAssociation() {
  Graph graph;
  graph.Begin(1, 1920, 1080, guides);
  Geometry(graph, 1);
  graph.Transfer(display, color, false, true, 25);
  auto fields = graph.Finish(display);
  CHECK(fields.depth && fields.linked_depth && fields.motion && !fields.linked_motion);
  graph.Begin(2, 1920, 1080, guides);
  Geometry(graph, 2);
  graph.Record({.sequence = 2, .order = 25, .vertices = 3, .instances = 1, .colors = std::span(&display, 1)});
  fields = graph.Finish(display);
  CHECK(fields.depth && fields.motion && !fields.linked_depth && !fields.linked_motion);
  graph.Begin(3, 1920, 1080, guides);
  Geometry(graph, 3);
  CHECK(graph.BeforeWrite(motion, 25).motion_order == 25);
  graph.Transfer(motion, {}, false, false, 25);
  fields = graph.Finish(display);
  CHECK(!fields.motion && fields.motion.id == motion.id && fields.motion_order == 25);
}

void MaterialBindings() {
  struct Device final : nr::test::vk::DeviceApiStubs {
    api::resource get_resource_from_view(api::resource_view view) const override { return {view.handle}; }
  } device;
  for (const auto type : {api::device_api::d3d9, api::device_api::opengl, api::device_api::d3d10}) {
    events::State state;
    state.device = &device;
    state.type = type;
    state.demand = guides;
    const auto texture = type == api::device_api::opengl ? (uint64_t{GL_TEXTURE_2D} << 40) | 6u : 6u;
    api::sampler_with_resource_view binding{{}, {texture}};
    const api::descriptor_table_update update{{}, 3, 0, 1, api::descriptor_type::sampler_with_resource_view, &binding};
    state.Descriptors(api::shader_stage::pixel, {}, 0, update);
    CHECK(state.images.empty() && state.reads.empty());
    if (type == api::device_api::d3d10) {
      CHECK(state.materials.empty());
      continue;
    }
    state.sink.edit = [](void*, const Draw& draw) noexcept {
      return draw.materials.size() == 1 && draw.materials[0].slot == 3 && draw.reads.empty();
    };
    CHECK(state.Execute({.vertices = 91, .instances = 1}));
    state.Destroy({texture}, true);
    CHECK(state.materials.empty());
    state.Descriptors(api::shader_stage::pixel, {}, 0, update);
    binding.view = {};
    state.Descriptors(api::shader_stage::pixel, {}, 0, update);
    CHECK(state.materials.empty());
  }
}

void SourceEvents() {
  namespace ev = renodx::addons::dlss5::bridge::legacy::events;
  ev::State state;
  state.type = api::device_api::opengl;
  state.viewport = {0, 360, 1280, 720};
  state.displayed = display;
  state.depth = depth;
  state.outputs = {color, motion};
  state.pixel = 40;
  state.demand = guides;
  state.sequence = 8;
  state.graph.Begin(state.sequence, 1920, 1080, guides);
  Seen result;
  state.sink.context = &result;
  state.sink.draw = [](void* context, const Draw& draw) noexcept {
    auto& s = *static_cast<Seen*>(context);
    ++s.draws;
    s.depth_write = draw.depth_write;
    s.top = draw.viewport.y;
    s.outputs = draw.colors.size();
  };
  state.sink.temporal = [](void* context, const Draw&, const Pass&) noexcept {
    ++static_cast<Seen*>(context)->passes;
    return false;
  };
  state.sink.edit = [](void* context, const Draw&) noexcept {
    ++static_cast<Seen*>(context)->edits;
    return true;
  };
  state.active = true;
  ev::observers.push_back(&state);
  ev::attached.store(true);
  {
    ScopedIgnore ignore;
    CHECK(!ev::DrawVertices(nullptr, 3, 1, 0, 0));
  }
  CHECK(!result.draws);
  state.compare = api::compare_op::equal;
  state.masks[1] = 0;
  CHECK(ev::DrawIndexed(nullptr, 32, 1, 0, 3, 0));
  CHECK(!result.depth_write && result.outputs == 1 && result.top == 0);
  state.compare = api::compare_op::less;
  state.masks[1] = 15;
  for (int i = 0; i < 16; ++i) CHECK(ev::DrawVertices(nullptr, 72, 1, 0, 0));
  CHECK(result.depth_write && result.outputs == 2);
  state.viewport = {0, 0, 1920, 1080};
  CHECK(ev::DrawVertices(nullptr, 3, 1, 0, 0));
  state.write = false;
  state.reads = {motion, depth, color};
  state.outputs = {display};
  CHECK(!ev::Indirect(nullptr, api::indirect_command::draw, {}, 0, 1, 0));
  CHECK(!result.depth_write && result.passes == 1 && result.edits == 18);
  const auto fields = state.graph.Finish(display);
  CHECK(fields.depth && fields.motion);
  CHECK(fields.depth.width == 1280 && fields.depth.height == 720 && fields.depth.storage_height == 1080);
  const auto image = ToImage(fields.motion);
  CHECK(image.format == DXGI_FORMAT_R16G16_SNORM && image.width == 1280 && image.height == 720);
  state.type = api::device_api::d3d9;
  const api::resource output{10}, unbound{};
  ev::StreamOutput(nullptr, 0, 1, &output, nullptr, nullptr, nullptr, nullptr);
  CHECK(!ev::DrawVertices(nullptr, 12, 1, 5, 0));
  CHECK(result.draws == 19 && result.edits == 18);
  ev::StreamOutput(nullptr, 0, 1, &unbound, nullptr, nullptr, nullptr, nullptr);
  CHECK(ev::DrawVertices(nullptr, 12, 1, 5, 0));
  state.type = api::device_api::d3d10;
  state.write = true;
  ev::StreamOutput(nullptr, 0, 1, &output, nullptr, nullptr, nullptr, nullptr);
  CHECK(!ev::DrawVertices(nullptr, 0, 0, 0, 0));
  CHECK(result.draws == 21 && result.edits == 19 && result.depth_write);
  bool discarded = false;
  state.sink.context = &discarded;
  state.sink.skip = [](void* data) noexcept { *static_cast<bool*>(data) = true; };
  ev::Skip(nullptr, reinterpret_cast<api::swapchain*>(uintptr_t{17}));
  CHECK(!discarded && state.active);
  ev::Skip(nullptr, state.owner);
  CHECK(discarded && !state.active && !state.sink.context);
  CHECK(!ev::DrawVertices(nullptr, 3, 1, 0, 0));
  CHECK(result.draws == 21);
  ev::observers.clear();
  ev::attached.store(false);
}

}  // namespace

int main() {
  Temporal(false);
  Temporal(true);
  Independent();
  OutputAssociation();
  MaterialBindings();
  SourceEvents();
  if (!failures) std::puts("legacy Scene Feed graph and source events (CPU mock) OK");
  return failures ? 1 : 0;
}
