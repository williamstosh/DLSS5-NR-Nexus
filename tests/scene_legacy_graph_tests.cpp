/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "../bridge/scene_legacy_events.hpp"

#include <array>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string_view>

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

void MotionRejection() {
  // A normal map in the higher-ranked format must not hide a working
  // secondary candidate once the carrier actually rejects it.
  Graph graph;
  const auto normals = Target(9, api::format::r16g16_float, 2);
  const std::array targets{color, motion, normals};
  const auto render = [&](uint64_t sequence, uint64_t key, uint64_t rejected_sequence, bool both) {
    graph.Begin(sequence, 1920, 1080, guides, {.key = key, .sequence = rejected_sequence});
    const std::array primary{color, normals};
    Draw draw{.sequence = sequence, .vertices = 42, .instances = 1, .depth_write = true,
              .colors = both ? std::span<const Surface>(targets) : std::span<const Surface>(primary), .depth = depth};
    for (uint32_t i = 0; i < 16; ++i) {
      draw.order = i + 1;
      graph.Record(draw);
    }
    graph.Transfer(display, color, false, true, 17);
    auto result = graph.Finish(display);
    CHECK(result.depth.id == depth.id && result.depth);
    return result.motion.id;
  };
  CHECK(render(1, 0, 0, true) == normals.id);
  CHECK(render(2, 0, 0, true) == normals.id);
  CHECK(render(3, normals.id, 2, true) == motion.id);
  CHECK(render(4, normals.id, 2, true) == motion.id);
  CHECK(render(5, motion.id, 1, true) == motion.id);
  CHECK(!render(6, normals.id, 2, false));
  CHECK(!render(121, normals.id, 2, false));
  CHECK(render(122, normals.id, 2, false) == normals.id);
  CHECK(render(123, normals.id, 2, true) == normals.id);

  graph.Begin(124, 1920, 1080, guides, {.key = normals.id, .sequence = 123});
  Geometry(graph, 124);
  graph.Record({.sequence = 124, .order = 25, .vertices = 9, .instances = 1, .colors = std::span(&normals, 1)});
  CHECK(!graph.BeforeWrite(normals, 26).motion);
  const std::array reads{color, normals, motion, depth};
  const auto pass = graph.Record({.sequence = 124, .order = 27, .vertices = 3, .instances = 1,
                                 .reads = reads, .colors = std::span(&display, 1)});
  CHECK(pass.motion.id == motion.id && pass.depth);
  const auto delivered = graph.Finish(display);
  CHECK(delivered.motion.id == motion.id && delivered.linked_motion && delivered.depth);
}

void Alternatives() {
  namespace bridge = renodx::addons::dlss5::bridge;
  Graph graph;
  const auto normals = Target(9, api::format::r16g16_float, 2);
  const auto other = Target(8, api::format::d24_unorm_s8_uint);
  const std::array targets{color, motion, normals};
  const auto scene = [&](uint64_t sequence, const bridge::MotionFeedback& feedback = {}, Demand demand = guides) {
    graph.Begin(sequence, 1920, 1080, demand, feedback);
    Draw draw{.sequence = sequence, .vertices = 42, .instances = 1, .depth_write = true,
              .colors = targets, .depth = depth, .reversed = true};
    for (uint32_t i = 1; i <= 29; ++i) {
      if (i == 18) {
        draw.depth = other;
        draw.reversed = false;
      }
      draw.order = i;
      graph.Record(draw);
    }
  };
  const auto present = [&] {
    graph.Transfer(display, color, false, true, 35);
    return graph.Finish(display);
  };
  scene(1);
  auto fields = present();
  CHECK(fields.motion.id == normals.id && fields.alternate_motion.image.id == motion.id);
  CHECK(fields.depth.id == depth.id && fields.alternate_depth.image.id == other.id);
  CHECK(fields.reversed == true && fields.alternate_depth.reversed == false && fields.alternate_depth.linked);
  scene(2);
  const std::array reads{color, motion, other, normals, depth};
  auto pass = graph.Record({.sequence = 2, .order = 30, .vertices = 3, .instances = 1,
                            .reads = reads, .colors = std::span(&display, 1)});
  CHECK(pass.motion.id == normals.id && pass.alternate_motion.image.id == motion.id);
  CHECK(pass.depth.id == depth.id && pass.alternate_depth.image.id == other.id);
  CHECK(pass.alternate_depth.order == 30 && pass.alternate_motion.order == 30);
  CHECK(graph.BeforeWrite(other, 31).depth.id == other.id);
  CHECK(graph.BeforeWrite(motion, 32).motion.id == motion.id);
  graph.Clear(other, nullptr, true, 31);
  graph.Clear(motion, nullptr, true, 32);
  fields = graph.Finish(display);
  CHECK(fields.motion && fields.depth && !fields.alternate_depth.image && !fields.alternate_motion.image);
  CHECK(fields.alternate_motion.image.id == motion.id && fields.alternate_motion.order == 32);
  CHECK(fields.alternate_depth.image.id == other.id && fields.alternate_depth.order == 31);
  scene(3, {.sequence = 2, .accepted_motion = motion.id, .accepted_depth = other.id});
  fields = present();
  CHECK(fields.motion.id == motion.id && !fields.alternate_motion.image);
  CHECK(fields.depth.id == other.id && !fields.alternate_depth.image);
  // Another slot can deliver a depth-only verdict after a later motion
  // verdict. Neither may discard or renew the other field's evidence.
  scene(5, {.sequence = 4, .accepted_motion = motion.id});
  present();
  scene(6, {.sequence = 3, .accepted_depth = depth.id});
  fields = present();
  CHECK(fields.motion.id == motion.id && fields.depth.id == depth.id && !fields.alternate_depth.image);
  // A standing result extends selection, not the age of its visual audit.
  scene(256, {.sequence = 255, .standing_motion = motion.id});
  fields = present();
  CHECK(fields.motion.id == motion.id && fields.alternate_motion.image.id == normals.id);
  scene(257, {.key = motion.id, .sequence = 256, .other_rejected = normals.id});
  fields = present();
  CHECK(!fields.motion && !fields.alternate_motion.image && fields.depth);
  scene(385, {}, {.depth = true});
  fields = present();
  CHECK(fields.depth && fields.alternate_depth.image && !fields.motion && !fields.alternate_motion.image);
  scene(386, {}, {.motion = true});
  fields = present();
  CHECK(fields.motion && fields.alternate_motion.image && !fields.depth && !fields.alternate_depth.image);
  scene(408);
  fields = present();
  CHECK(fields.motion && fields.depth && !fields.alternate_motion.image && !fields.alternate_depth.image);

  // The highest ranked target is unrelated to the displayed pass.
  // Its rank cannot prevent calibration between two tied contributors.
  Graph tied;
  tied.Begin(1, 1920, 1080, guides);
  const auto second = Target(13, api::format::r16g16_snorm, 2);
  const std::array written{color, motion, second, normals};
  tied.Record({.sequence = 1, .order = 1, .vertices = 20, .instances = 1, .colors = written});
  const std::array input{color, motion, second};
  tied.Record({.sequence = 1, .order = 2, .vertices = 3, .instances = 1,
               .reads = input, .colors = std::span(&display, 1)});
  fields = tied.Finish(display);
  CHECK(fields.motion && fields.alternate_motion.image && fields.motion.id != fields.alternate_motion.image.id);
  CHECK(fields.motion.id != normals.id && fields.alternate_motion.image.id != normals.id && !fields.linked_motion);
}

void DirectedAttachments() {
  namespace bridge = renodx::addons::dlss5::bridge;
  struct Rule {
    database::Key key;
    database::Recipe recipe;
    database::State state{};
    uint32_t lookups = 0, proofs = 0, rejected = 0;
  };
  static Rule velocity, z;
  database::exchange.store([](uint32_t bytes, const database::Key* key, database::Evidence evidence,
                              const database::Recipe* recipe, database::Reading* reading) noexcept {
    CHECK(bytes == sizeof(database::Reading) && key->route == database::Route::PROCESS);
    auto& rule = (key->field == database::Field::MOTION ? velocity : z);
    if (evidence == database::Evidence::LOOKUP) {
      ++rule.lookups;
      if (key->layout == rule.key.layout && key->api == rule.key.api && key->format == rule.key.format) {
        *reading = {.recipe = rule.recipe, .state = rule.state};
      }
    } else if (evidence == database::Evidence::PROVEN) {
      ++rule.proofs;
      rule.key = *key;
      rule.recipe = *recipe;
    } else if (evidence == database::Evidence::CONTRADICTION) {
      ++rule.rejected;
    }
  });
  for (const auto source : {database::Api::DX9, database::Api::DX9EX, database::Api::DX10, database::Api::OPENGL}) {
    velocity = z = {};
    auto wanted = guides;
    wanted.source_api = source;
    const auto run = [&](Graph& graph, uint64_t frame, uint64_t base, bridge::MotionFeedback feedback = {},
                         uint32_t slot = 1) {
      graph.Begin(frame, 1920, 1080, wanted, feedback);
      const auto m = Target(base + 2, motion.format, slot);
      const auto normals = Target(base + 9, api::format::r16g16_float, 2);
      const auto other = Target(base + 8, api::format::d24_unorm_s8_uint);
      const std::array targets{color, m, normals};
      Draw draw{.sequence = frame, .pipeline = base + 25, .vertices = 42, .instances = 1, .depth_write = true,
                .viewport = {0, 0, 1280, 720}, .colors = targets, .depth = depth, .reversed = true};
      for (uint32_t i = 1; i <= 29; ++i) {
        if (i == 18) {
          draw.depth = other;
          draw.reversed = false;
        }
        draw.order = i;
        graph.Record(draw);
      }
      const std::array reads{color, m, other, normals, depth};
      graph.Record({.sequence = frame, .pipeline = base + 99, .order = 30, .vertices = 3, .instances = 1,
                    .reads = reads, .colors = std::span(&display, 1)});
      return graph.Finish(display);
    };
    Graph discover;
    auto result = run(discover, 1, 0);
    CHECK(result.motion.id == 9 && result.alternate_motion.image.id == 2);
    CHECK(result.depth.id == 3 && result.alternate_depth.image.id == 8);
    const auto layout = result.alternate_motion.image.Layout();
    CHECK(layout && layout != result.motion.Layout());
    run(discover, 2, 10);
    run(discover, 3, 20, {.sequence = 1, .accepted_motion = 2, .accepted_depth = 8});
    CHECK(velocity.lookups == 1 && z.lookups == 1 && velocity.proofs == 1 && z.proofs == 1);
    CHECK(velocity.key.api == source && z.key.api == source && velocity.recipe.words[0] == 1);
    velocity.state = database::State::CONFIRMED;
    z.state = database::State::LEARNING;
    Graph partial;
    result = run(partial, 1, 30);
    CHECK(result.motion.id == 32 && !result.alternate_motion.image && result.motion.Layout() == layout);
    CHECK(result.depth.id == 3 && result.alternate_depth.image.id == 38);
    // A known decoder keeps the live motion binding selected. Only the
    // independently measured depth attachment contributes a new proof.
    partial.Begin(2, 1920, 1080, wanted,
                  {.sequence = 1, .accepted_motion = 32, .accepted_depth = 38, .standing_motion = 32}, 32);
    CHECK(velocity.proofs == 1 && z.proofs == 2);
    z.state = database::State::CONFIRMED;
    Graph direct;
    result = run(direct, 1, 40);
    CHECK(result.motion.id == 42 && !result.alternate_motion.image && result.motion.width == 1280);
    CHECK(result.depth.id == 48 && !result.alternate_depth.image && result.reversed == false);
    result = run(direct, 2, 40, {.key = 42, .sequence = 1});
    CHECK(result.motion.id == 49 && result.depth.id == 48);
    CHECK(velocity.rejected == 1 && !z.rejected);
    Graph changed;
    result = run(changed, 1, 50, {}, 5);
    CHECK(result.motion.id == 59 && result.alternate_motion.image.id == 52);
    CHECK(result.depth.id == 58 && !result.alternate_depth.image);
    changed.Begin(7, 1920, 1080, wanted);
    CHECK(!changed.Finish(display).motion && !z.rejected);
  }
  database::exchange.store(nullptr);
}

template <class Interface>
struct Shader9 final : Interface {
  api::shader_desc shader;
  size_t calls = 0;
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
  ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
  ULONG STDMETHODCALLTYPE Release() override { return 1; }
  HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetFunction(void* data, UINT* size) override {
    ++calls;
    if (data && *size < shader.code_size) return D3DERR_INVALIDCALL;
    *size = static_cast<UINT>(shader.code_size);
    if (data) std::memcpy(data, shader.code, shader.code_size);
    return S_OK;
  }
};

void ProgramBindings() {
  namespace program = database::program;
  using Api = database::Api;
  using Field = database::Field;
  using Type = api::pipeline_subobject_type;
  constexpr char CODE[] = "synthetic fragment";
  const auto hash = program::Identify(Api::OPENGL, false, CODE, sizeof(CODE)).fnv;
  auto table = std::make_shared<program::Index>();
  auto& fragment = table->Add(Api::OPENGL, false, program::Hash::FNV32, hash);
  constexpr auto DIRECT = database::State::CONFIRMED;
  fragment.Get(Field::COLOR) = {.state = DIRECT, .method = "shader.sampler", .value = "picture"};
  fragment.Get(Field::DEPTH) = {.state = DIRECT, .method = "shader.sampler", .value = "scene_z"};
  fragment.Get(Field::CAMERA) = {.state = DIRECT, .method = "shader.constants", .value = "vp",
                                 .words = {4, 128}, .count = 2};
  fragment.Get(Field::MOTION) = {.state = DIRECT, .slot = 3, .format = DXGI_FORMAT_R16G16_SNORM,
                                .method = "shader.srv", .value = "srv"};
  for (const auto api : {Api::DX9, Api::DX9EX}) {
    auto& tone = table->Add(api, false, program::Hash::FNV32, hash);
    tone.pass = "tonemap";
    tone.Get(Field::COLOR) = {.state = DIRECT, .slot = 0, .method = "shader.srv", .value = "srv"};
    table->Named(api).Get(Field::CAMERA) = {.state = DIRECT, .method = "shader.ctab", .value = "fViewProj"};
  }
  events::State state;
  events::observers.push_back(&state);
  events::attached.store(true);
  state.type = api::device_api::opengl;
  state.active = true;
  state.demand = {.camera = true, .source_api = Api::OPENGL};
  constexpr api::pipeline PIXEL{32}, VERTEX{14};
  api::shader_desc ps{CODE, sizeof(CODE)};
  const api::pipeline_subobject part{Type::pixel_shader, 1, &ps};
  static uint32_t queries = 0;
  static GLint unit = 2;
  state.gl.location = [](GLuint name, const char* uniform) -> GLint {
    CHECK(name == PIXEL.handle);
    ++queries;
    return std::string_view(uniform) == "scene_z" ? 5 : 0;
  };
  state.gl.uniform = [](GLuint name, GLint location, GLint* result) {
    CHECK(name == PIXEL.handle);
    *result = location == 5 ? unit : 0;
  };
  events::InitPipeline(nullptr, {}, 1, &part, PIXEL);
  state.Pipeline(api::pipeline_stage::all_shader_stages, PIXEL);
  state.reads = {color, Target(5, depth.format, 1), Target(6, depth.format, 2), Target(7, motion.format, 3)};
  ProgramInputs inputs;
  state.sink.context = &inputs;
  state.sink.draw = [](void* context, const Draw& draw) noexcept {
    *static_cast<ProgramInputs*>(context) = draw.program;
  };
  const auto draw = [&]() { state.Execute({.vertices = 3, .instances = 1}); };
  draw();
  CHECK(!queries && !inputs.color && state.pending.size() == 1 && state.waiting);
  events::InitPipeline(nullptr, {}, 1, &part, {55});
  events::DestroyPipeline(nullptr, {55});
  CHECK(state.pending.size() == 1);
  program::Publish(table);
  draw();
  CHECK(!state.waiting && state.pending.empty());
  CHECK(inputs.color == color.id && inputs.depth == 6 && inputs.motion == 7 && inputs.camera == 32);
  unit = 1;
  state.reads.back().format = api::format::r16g16_float;
  draw();
  CHECK(inputs.depth == 5 && !inputs.motion && queries == 2);
  unit = -1;
  draw();
  CHECK(inputs.color == color.id && !inputs.depth && queries == 2);
  ps.code_size--;
  events::InitPipeline(nullptr, {}, 1, &part, PIXEL);
  draw();
  CHECK(!inputs.color && inputs.camera == UINT32_MAX && state.programs.empty());
  ps.code_size++;
  std::array<uint32_t, 19> code{D3DVS_VERSION(3, 0), D3DSHADER_COMMENT(16), MAKEFOURCC('C', 'T', 'A', 'B'),
                                28, 0, D3DVS_VERSION(3, 0), 1, 28, 0, 0, 48, (6 << 16) | 2, 4};
  std::memcpy(code.data() + 15, "fViewProj", sizeof("fViewProj"));
  code.back() = D3DSIO_END;
  api::shader_desc vs{code.data(), sizeof(code)};
  const api::pipeline_subobject vertex{Type::vertex_shader, 1, &vs};
  CHECK(events::CameraPosition(vs, "fView") == UINT32_MAX);
  state.type = api::device_api::d3d9;
  for (const auto source : {Api::DX9, Api::DX9EX}) {
    state.demand.source_api = source;
    events::InitPipeline(nullptr, {}, 1, &part, PIXEL);
    events::InitPipeline(nullptr, {}, 1, &vertex, VERTEX);
    state.Pipeline(api::pipeline_stage::pixel_shader, PIXEL);
    state.Pipeline(api::pipeline_stage::vertex_shader, VERTEX);
    draw();
    CHECK(inputs.color == color.id && inputs.tonemap && inputs.camera == 24 && !inputs.depth);
    code[7] = UINT32_MAX;
    events::InitPipeline(nullptr, {}, 1, &vertex, VERTEX);
    draw();
    CHECK(inputs.color == color.id && inputs.camera == UINT32_MAX);
    code[7] = 28;
    events::DestroyPipeline(nullptr, PIXEL);
    draw();
    CHECK(!inputs.color && !inputs.tonemap);
  }
  state.active = false;
  events::InitPipeline(nullptr, {}, 1, &part, PIXEL);
  CHECK(state.programs.empty());
  Shader9<IDirect3DVertexShader9> early_vs;
  Shader9<IDirect3DPixelShader9> early_ps;
  early_vs.shader = vs;
  early_ps.shader = ps;
  const auto bind = [&] {
    state.Pipeline(api::pipeline_stage::vertex_shader, {reinterpret_cast<uintptr_t>(&early_vs)});
    state.Pipeline(api::pipeline_stage::pixel_shader, {reinterpret_cast<uintptr_t>(&early_ps)});
  };
  bind();
  CHECK(!early_vs.calls && !early_ps.calls);
  state.active = true;
  program::Publish(nullptr);
  state.SeedPrograms9(nullptr, false);
  CHECK(state.seeded9 == program::revision.load());
  bind();
  CHECK(!early_vs.calls && !early_ps.calls);
  program::Publish(table);
  renodx::addons::dlss5::scene_feed::enabled.store(false);
  bind();
  CHECK(!early_vs.calls && !early_ps.calls);
  renodx::addons::dlss5::scene_feed::enabled.store(true);
  state.demand.camera = false;
  bind();
  CHECK(!early_vs.calls && !early_ps.calls);
  state.demand.camera = true;
  bind();
  draw();
  CHECK(inputs.camera == 24 && inputs.color == color.id && inputs.tonemap);
  CHECK(state.seeded9 != program::revision.load());
  state.SeedPrograms9(nullptr, false);
  CHECK(state.seeded9 == program::revision.load());
  bind();
  CHECK(early_vs.calls == 2 && early_ps.calls == 2);
  events::DestroyPipeline(nullptr, {reinterpret_cast<uintptr_t>(&early_ps)});
  --early_ps.shader.code_size;
  bind();
  draw();
  CHECK(!inputs.tonemap && !inputs.color && inputs.camera == 24);
  bind();
  CHECK(early_ps.calls == 4);
  events::observers.clear();
  events::attached.store(false);
  program::Publish(nullptr);
}

void ProgramGraph() {
  const auto other = Target(9, api::format::d24_unorm_s8_uint);
  const auto normals = Target(10, api::format::r16g16_float, 2);
  const auto scratch = Target(12);
  const std::array input{color, motion, depth, other, normals};
  for (const bool displayed : {true, false}) {
    Graph graph;
    graph.Begin(1, 1920, 1080, guides);
    Geometry(graph, 1);
    graph.Record({.sequence = 1, .order = 25, .vertices = 10, .instances = 1, .depth_write = true,
                  .colors = {&normals, 1}, .depth = other, .reversed = false});
    const auto& output = (displayed ? display : scratch);
    const auto candidate = graph.Record({.sequence = 1, .pipeline = 71, .order = 26, .vertices = 3, .instances = 1,
                                         .reads = input, .colors = {&output, 1},
                                         .program = {.color = color.id, .depth = other.id, .motion = motion.id}});
    CHECK(candidate.depth.id == other.id && candidate.motion.id == motion.id && candidate.color.id == color.id);
    CHECK(candidate.depth_stable && candidate.motion_stable && !candidate.temporal);
    if (!displayed) graph.Transfer(display, color, false, true, 27);
    const auto result = graph.Finish(display);
    if (displayed) {
      CHECK(result.depth.id == other.id && result.linked_depth && result.reversed == false);
      CHECK(result.motion.id == motion.id && result.linked_motion && result.motion_stable);
      CHECK(!result.alternate_depth.image && !result.alternate_motion.image);
    } else {
      CHECK(result.depth.id == depth.id && result.linked_depth && !result.linked_motion);
    }
  }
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
  MotionRejection();
  Alternatives();
  DirectedAttachments();
  ProgramBindings();
  ProgramGraph();
  MaterialBindings();
  SourceEvents();
  if (!failures) std::puts("legacy Scene Feed graph and source events (CPU mock) OK");
  return failures ? 1 : 0;
}
