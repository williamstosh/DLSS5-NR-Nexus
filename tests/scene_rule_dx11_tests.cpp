/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <d3dcompiler.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "../scene_database_catalog.hpp"
#include "../temporal/scene_constants_dx11.hpp"
#include "../temporal/scene_graph_dx11.hpp"
#include "../temporal/scene_ue4_dx11.hpp"

namespace {
using namespace renodx::addons::dlss5::scene_feed::dx11;
namespace db = renodx::addons::dlss5::scene_feed::database;
namespace program = db::program;

void Check(bool ok, const char* reason) {
  if (!ok) throw std::runtime_error(reason);
}

constexpr uint32_t WIDTH = 320, HEIGHT = 192;
constexpr uint64_t STRAY_CRC = 0x5ba06cad7955b004, STRAY_FNV = 0x8ab052acc36e70c6;
constexpr uint64_t BRIDGE_CRC = 0x53ecb5a8a65b5e31;

struct Probe {
  db::State state = db::State::UNKNOWN;
  bool upstream = false, promote = false;
  uint32_t motion = 3, history = 5, picture = 1;
  struct Counts {
    unsigned lookups = 0, located = 0, proven = 0, conflicts = 0;
    uint32_t slot = UINT32_MAX;
  };
  std::array<Counts, static_cast<size_t>(db::Field::COLOR) + 1> counts{};
  bool bad = false;
  db::catalog::Catalog* bridge = nullptr;

  Counts& operator[](db::Field field) { return counts[static_cast<unsigned>(field)]; }
};
Probe probe;

void __stdcall Exchange(uint32_t bytes, const db::Key* key, db::Evidence event, const db::Recipe* recipe,
                        db::Reading* answer) noexcept {
  if (bytes != sizeof(db::Reading) || !key || key->api != db::Api::DX11 || !key->layout || !key->method) {
    probe.bad = true;
    return;
  }
  auto& tally = probe[key->field];
  if (event != db::Evidence::LOOKUP) {
    if (!recipe || !recipe->count || answer) {
      probe.bad = true;
      return;
    }
    tally.located += event == db::Evidence::LOCATED;
    tally.proven += event == db::Evidence::PROVEN;
    tally.conflicts += event == db::Evidence::CONTRADICTION;
    tally.slot = recipe->words[0];
    return;
  }
  ++tally.lookups;
  if (probe.bridge) {
    if (key->route != db::Route::PROCESS) probe.bad = true;
    *answer = probe.bridge->Find({key->api, db::Route::BRIDGE, key->field, key->format, key->layout, key->method});
    return;
  }
  if (std::string_view(key->method) == "dx11.unity.camera" && key->format == DXGI_FORMAT_R16G16_UNORM) return;
  if (std::string_view(key->method) == "dx11.temporal") {
    if (key->layout == BRIDGE_CRC) {
      if (key->field == db::Field::MOTION) return;
    } else if (key->layout != (probe.upstream ? STRAY_FNV : STRAY_CRC)) {
      return;
    }
  }
  answer->state = (probe.promote && tally.proven ? db::State::CONFIRMED : probe.state);
  answer->score = (answer->state == db::State::CONFIRMED ? 96 : 55);
  answer->source = probe.upstream ? db::Source::SHARED : db::Source::LOCAL;
  auto& binding = answer->recipe;
  binding.count = 1;
  switch (key->field) {
    case db::Field::PASS:
      binding.Set("picture");
      binding.words[0] = probe.picture;
      binding.count = 2;
      break;
    case db::Field::HISTORY:
      binding.Set("feedback");
      binding.words[0] = probe.history;
      break;
    case db::Field::DEPTH:
      binding.Set("depth");
      binding.words[0] = 2;
      break;
    case db::Field::MOTION:
      binding.Set("velocity");
      binding.words[0] = probe.motion;
      break;
    default: probe.bad = true; break;
  }
}

Surface Plane(uintptr_t id, uint32_t slot, DXGI_FORMAT format, Kind kind) {
  return {.id = id, .slot = slot, .width = WIDTH, .height = HEIGHT, .format = format, .storage = format, .kind = kind};
}

Pass Temporal(uint64_t sequence) {
  Pass pass{.frame = {sequence, 20, WIDTH, HEIGHT}, .index = 2, .compute = true,
            .shader = {.crc32 = ue4::SHADER_CRC32, .size = ue4::SHADER_BYTES, .threads = {8, 8, 1},
                       .textures = 63, .buffers = 3, .reflected = true, .generation = 123,
                       .globals_registers = 29, .view_registers = 145, .taa_srvs = 6, .taa_fnv32 = 0x37876d91},
            .groups = {WIDTH / 8, HEIGHT / 8, 1}, .input_count = 6, .output_count = 1};
  pass.inputs[0] = {.id = 7, .width = 1, .height = 1, .format = DXGI_FORMAT_R32G32B32A32_FLOAT};
  pass.inputs[1] = Plane(1, 1, DXGI_FORMAT_R11G11B10_FLOAT, Kind::COLOR);
  pass.inputs[2] = Plane(2, 2, DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS, Kind::DEPTH);
  pass.inputs[2].storage = DXGI_FORMAT_R32G8X24_TYPELESS;
  pass.inputs[2].depth_stencil = true;
  pass.inputs[3] = Plane(3, 3, DXGI_FORMAT_R16G16B16A16_UNORM, Kind::MOTION);
  pass.inputs[4] = Plane(2, 4, DXGI_FORMAT_X32_TYPELESS_G8X24_UINT, Kind::OTHER);
  pass.inputs[5] = Plane(10 + ((sequence + 1) % 2), 5, DXGI_FORMAT_R16G16B16A16_FLOAT, Kind::COLOR);
  pass.outputs[0] = Plane(10 + (sequence % 2), 0, DXGI_FORMAT_R16G16B16A16_FLOAT, Kind::COLOR);
  return pass;
}

void Replay(Probe test, bool demand = true, ID3D11DeviceContext* context = nullptr) {
  probe = test;
  discovery::Tracker tracker;
  std::array<ComPtr<ID3D11Texture2D>, 2> depth;
  program::Tag post_shader;
  Resources post_inputs;
  if (context) {
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    D3D11_TEXTURE2D_DESC desc{.Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = 1,
                              .Format = DXGI_FORMAT_R32G8X24_TYPELESS, .SampleDesc = {1, 0},
                              .BindFlags = D3D11_BIND_DEPTH_STENCIL};
    for (auto& image : depth) {
      Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &image)), "depth candidate");
    }
    post_inputs.inputs[2] = depth[1];
    if (test.state == db::State::LEARNING) {
      // A later post effect has a valid auxiliary depth read. Its hint
      // must not displace the graph's stronger temporal depth candidate.
      auto index = std::make_shared<program::Index>();
      index->Add(db::Api::DX11, false, program::Hash::FNV32, 0x78ab).Get(db::Field::DEPTH) = {
          .state = db::State::LEARNING, .slot = 7, .method = "shader.srv", .value = "srv"};
      program::Publish(std::move(index));
      post_shader = program::Identify(db::Api::DX11, false, nullptr, 0, 0, 0x78ab);
      Check(post_shader.entry != 0, "missing auxiliary shader hint");
    }
  }
  for (uint64_t n = 1; n <= 7; ++n) {
    auto pass = Temporal(n);
    tracker.Begin(pass.frame, demand, false, demand);
    discovery::Geometry geometry;
    geometry.colors[0] = pass.inputs[1];
    geometry.colors[1] = pass.inputs[3];
    geometry.colors[2] = Plane(4, 2, DXGI_FORMAT_R16G16_FLOAT, Kind::MOTION);
    geometry.depth = pass.inputs[2];
    geometry.depth.format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    geometry.viewport = {.Width = float(WIDTH), .Height = float(HEIGHT), .MaxDepth = 1};
    geometry.depth_writable = true;
    geometry.depth_reversed = true;
    if (context) {
      tracker.BindDepth(geometry.depth, depth[0]);
    }
    tracker.Draw(geometry, 18);
    if (context) {
      auto other = geometry;
      other.colors = {};
      other.depth.id = 6;
      tracker.BindDepth(other.depth, depth[1]);
      tracker.Draw(other, 15);
    }
    if (n == 7) {
      tracker.Transfer(pass.inputs[5].id, 0, discovery::graph::Kind::Clear);
    }
    tracker.Record(&pass);
    Pass post{.frame = pass.frame, .index = 3, .shader = {.reflected = true, .generation = 65},
              .input_count = 2, .output_count = 1};
    post.inputs[0] = pass.outputs[0];
    post.inputs[1] = geometry.colors[2];
    if (context) {
      post.inputs[2] = pass.inputs[2];
      post.inputs[2].id = 6;
      post.inputs[2].slot = 7;
      post.shader.program = post_shader;
      ++post.input_count;
    }
    post.outputs[0] = Plane(30, 0, DXGI_FORMAT_R8G8B8A8_UNORM, Kind::COLOR);
    tracker.Record(&post, false, nullptr, nullptr, &post_inputs);
    if (n == 6) {
      tracker.scene.feedback.Observe(3, true, n);
      tracker.measured_motion_key = 3;
    }
    const auto result = tracker.Finish(30, context);
    if (post_shader.entry && n == 4) {
      Check(tracker.scene.last.depth.Winner() == 2 && result.independent_depth == 2 && result.other_depth == 6,
            "a lower-ranked learning hint suppressed the displayed main depth or its comparison");
    }
    Check(result.confirmed == (n >= 4 && n < 7), "history, write and display proof");
    if (!result.confirmed) continue;
    Check(pass.graph.color == 1 && pass.graph.motion == 3 && pass.graph.depth == 2 && pass.graph.history == 5,
          "actual compact input roles");
#if defined(NR_NEXUS_DEV_CONTROL)
    if (demand && test.state == db::State::CONFIRMED && test.motion == 3) {
      Check(result.motion_rule.direct && result.motion_rule.layout == (test.upstream ? STRAY_FNV : STRAY_CRC)
                && result.motion_rule.source == (test.upstream || test.bridge ? db::Source::SHARED : db::Source::LOCAL)
                && result.motion_rule.method == db::RuleUse::Method::TEMPORAL,
            "actual displayed Stray lookup");
    } else if (n == 4) {
      Check(!result.motion_rule.direct, "a missing or replaced binding is not direct");
    }
#endif
    const bool bound = n == 6 || (demand && test.state == db::State::CONFIRMED && test.motion == 3);
    if (demand) {
      Check(result.motion == 3 && result.other_motion == (bound ? 0 : 4), "independent motion probe");
    }
    if (context) {
      Check(result.independent_depth == 2 && tracker.next_depth == (test.state == db::State::CONFIRMED ? 0 : 6),
            "confirmed depth must stop only the corresponding probe");
    }
    Check(!probe.bad, "rule exchange contract");
  }
  if (post_shader.entry) program::Publish(nullptr);
  for (auto field : {db::Field::PASS, db::Field::HISTORY, db::Field::MOTION, db::Field::DEPTH}) {
    const auto& counts = probe[field];
    if (!demand && (field == db::Field::MOTION || field == db::Field::DEPTH)) {
      Check(!counts.lookups && !counts.proven, "SDK-supplied field queried");
      continue;
    }
    Check(counts.lookups <= 2 + counts.proven && counts.lookups, "lookup repeated on stable layout");
    const bool wrong = (field == db::Field::HISTORY && test.history != 5)
                    || (field == db::Field::PASS && test.picture != 1)
                    || (field == db::Field::MOTION && test.motion != 3);
    Check(counts.proven == unsigned(test.state != db::State::CONFIRMED || wrong), "proof must be edge triggered");
    const bool valid = field != db::Field::MOTION || test.motion < D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT;
    Check(counts.conflicts == unsigned(wrong && valid && test.state == db::State::CONFIRMED),
          "only a proven, different binding contradicts a rule");
  }
}

void DualOutput(db::catalog::Catalog& forest) {
  probe = {.bridge = &forest};
  auto tracker = std::make_unique<discovery::Tracker>();
  for (uint64_t n = 1; n <= 8; ++n) {
    Pass pass{.frame = {n, 20, WIDTH, HEIGHT}, .index = 2,
              .shader = {.crc32 = 0xdf04e04d, .textures = 15, .reflected = true, .generation = 17},
              .viewport = {.Width = float(WIDTH), .Height = float(HEIGHT), .MaxDepth = 1},
              .input_count = 4, .output_count = 2};
    pass.inputs[0] = Plane(5, 0, DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS, Kind::DEPTH);
    pass.inputs[1] = Plane(3, 1, DXGI_FORMAT_R16G16_FLOAT, Kind::MOTION);
    pass.inputs[2] = Plane(1, 2, DXGI_FORMAT_R16G16B16A16_FLOAT, Kind::COLOR);
    pass.inputs[3] = Plane(10 + (n + 1) % 2, 3, DXGI_FORMAT_R16G16B16A16_FLOAT, Kind::COLOR);
    pass.outputs[0] = Plane(30, 0, DXGI_FORMAT_R16G16B16A16_FLOAT, Kind::COLOR);
    pass.outputs[1] = Plane(10 + n % 2, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, Kind::COLOR);
    Check(discovery::BindingLayout::Of(pass).primary == 0xe715836b01e8e70e, "The Forest PS layout");
    tracker->Begin(pass.frame, true, false, true);
    tracker->Draw({.colors = {pass.inputs[2], pass.inputs[1]},
                   .depth = Plane(4, 0, DXGI_FORMAT_D32_FLOAT, Kind::DEPTH), .viewport = pass.viewport,
                   .depth_writable = true}, 24);
    // Keep the same compact order while moving the two picture registers.
    if (n == 6) {
      pass.shader.textures = 0xc3;
      pass.inputs[2].slot = 6;
      pass.inputs[3].slot = 7;
    }
    if (n == 8) tracker->Transfer(pass.inputs[3].id, 0, discovery::graph::Kind::Clear);
    tracker->Record(&pass);
    const auto proof = tracker->Finish(30);
    Check(proof.confirmed == (n >= 4 && n < 8), "dual output discovery and history invalidation");
    if (!proof.confirmed) continue;
    Check(pass.graph.color == 2 && pass.graph.history == 3 && pass.graph.output == 0
          && pass.graph.motion == 1 && pass.graph.depth == UINT32_MAX
          && tracker->scene.last.outputs.Has(pass.outputs[1].id), "screen, rotating history and independent depth");
#if defined(NR_NEXUS_DEV_CONTROL)
    Check(proof.motion_rule.direct == (n != 6), "sparse fallback cannot borrow the confirmed layout");
#endif
  }
  const auto& picture = probe[db::Field::PASS];
  Check(!probe.bad && !probe[db::Field::DEPTH].lookups && picture.proven == 1 && picture.slot == 6
        && !picture.conflicts, "only the sparse fallback needs a new picture rule");
}

void BridgeLayouts() {
  using enum db::Route;
  using enum db::Field;
  const auto root = std::filesystem::path(__FILE__).parent_path().parent_path();
  std::ifstream file(root / "database/scene-feed.json");
  Check(file.good(), "offline catalog");
  const auto data = db::catalog::Json::parse(file);
  db::catalog::Catalog stray;
  stray.Import(data, {"Stray-Win64-Shipping.exe"}, BRIDGE);
  stray.Restore({});
  Replay({.state = db::State::CONFIRMED, .bridge = &stray});
  for (auto field : {PASS, HISTORY, MOTION, DEPTH}) {
    const auto format = field == MOTION ? DXGI_FORMAT_R16G16B16A16_UNORM
                      : field == DEPTH ? DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS : DXGI_FORMAT_R16G16B16A16_FLOAT;
    const db::catalog::Locator key{db::Api::DX11, BRIDGE, field, format, STRAY_CRC, "dx11.temporal"};
    Check(stray.entries.at(key).active && stray.Find(key).Direct(), "bridge graph used the exact shared field");
  }

  const db::catalog::Application app{"TheForest.exe"};
  db::catalog::Catalog forest;
  forest.Import(data, app, BRIDGE);
  const db::catalog::Locator camera{db::Api::DX11, BRIDGE, CAMERA, 0, 0xe263e8287f25ea26, "camera.vs"};
  db::catalog::Locator motion{db::Api::DX11, BRIDGE, MOTION, DXGI_FORMAT_R16G16_FLOAT, 0x3d9e8eea2a948e84, "motion.decode"};
  forest.Restore({});
  DualOutput(forest);
  Replay({.bridge = &forest});  // Unrelated layout must still discover the displayed pass.
  probe = {};
  const auto shared = forest.Find(motion);
  Check(shared.Direct() && forest.Find(camera).Direct(), "bridge motion and VS layouts");
  Check(forest.Record({motion, shared.recipe, db::Evidence::CONTRADICTION}, {"launch", "2026-12-29"})
            && !forest.Find(motion).Known() && forest.Find(camera).Direct(), "bridge conflict stays on the actual reading");
  db::catalog::Catalog native;
  native.Import(data, app, NATIVE);
  native.Restore({{motion, forest.entries.at(motion).learned}});
  motion.route = NATIVE;
  Check(native.Find(motion).Direct(), "bridge conflict cannot suppress the native layout");
  db::catalog::Catalog carrier;
  carrier.Import(data, app, CARRIER);
  carrier.Restore({});
  motion.route = CARRIER;
  Check(!carrier.Find(motion).Known(), "source layout cannot identify a Carrier plane");
  std::cout << "PASS MOCK DX11 Bridge shared layouts, local conflicts and Carrier isolation\n";
}

void Directed(ID3D11DeviceContext* context, bool compute, bool depth_only) {
  using enum db::Field;
  auto catalog = std::make_shared<program::Index>();
  auto& rule = catalog->Add(db::Api::DX11, compute, program::Hash::FNV32, 0x4f98c5);
  rule.pass = "taa";
  const auto bind = [&](db::Field field, uint32_t slot) {
    auto& site = rule.Get(field);
    site = {.state = db::State::CONFIRMED, .slot = slot, .method = "shader.srv", .value = "srv",
            .words = {slot}, .count = 1, .source = db::Source::SHARED, .layout = 500 + slot};
  };
  bind(COLOR, 2);
  bind(DEPTH, 4);
  bind(HISTORY, 11);
  bind(PASS, 3);
  rule.Get(PASS).method = "shader.output";
  rule.Get(PASS).value = (compute ? "uav" : "rtv");
  rule.Get(DEPTH).format = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
  if (!depth_only) {
    bind(MOTION, 7);
    rule.Get(MOTION).value = "srv.yz.ndc+-.current";
  }
  program::Publish(std::move(catalog));
  const auto tag = program::Identify(db::Api::DX11, compute, nullptr, 0, 0, 0x4f98c5);
  Check(!program::Read(program::Identify(db::Api::DX11, !compute, nullptr, 0, 0, 0x4f98c5)), "wrong program stage");
  const auto sample = Temporal(1);
  Resources resources;
  ComPtr<ID3D11Device> device;
  context->GetDevice(&device);
  const auto texture = [&](DXGI_FORMAT format, UINT flags, ComPtr<ID3D11Texture2D>* image) {
    const D3D11_TEXTURE2D_DESC desc{.Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = 1,
                                   .Format = format, .SampleDesc = {1, 0}, .BindFlags = flags | D3D11_BIND_SHADER_RESOURCE};
    Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, image->GetAddressOf())), "shader input");
  };
  for (auto index : {2u, 6u}) {
    texture(sample.inputs[2].storage, D3D11_BIND_DEPTH_STENCIL, &resources.inputs[index]);
  }
  const auto format = (compute ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R16G16B16A16_SNORM);
  texture(format, D3D11_BIND_RENDER_TARGET, &resources.inputs[3]);
  auto tracker = std::make_unique<discovery::Tracker>();
  probe = {};
  for (uint64_t n = 1; n <= 6; ++n) {
    auto pass = Temporal(n);
    pass.compute = compute;
    if (!compute) pass.groups = {};
    pass.shader.program = tag;
    pass.shader.textures = 0x3a95;
    pass.inputs[1].slot = 2;
    pass.inputs[2].slot = 4;
    pass.inputs[3] = Plane(3, 7, format, compute ? Kind::COLOR : Kind::MOTION);
    pass.inputs[4] = Plane(4, 9, DXGI_FORMAT_R16G16_FLOAT, Kind::MOTION);
    pass.inputs[5].slot = 11;
    pass.inputs[6] = pass.inputs[2];
    pass.inputs[6].slot = 12;
    pass.inputs[6].id = 6;
    pass.inputs[7] = Plane(8, 13, DXGI_FORMAT_R11G11B10_FLOAT, Kind::COLOR);
    pass.input_count = 8;
    if (depth_only) {
      pass.inputs[3] = pass.inputs[5];
      pass.inputs[4] = pass.inputs[6];
      pass.input_count = 5;
    }
    pass.outputs[1] = pass.outputs[0];
    pass.outputs[1].slot = 3;
    pass.outputs[0] = Plane(9, 0, DXGI_FORMAT_R8_UNORM, Kind::OTHER);
    pass.output_count = 2;
    pass.viewport = {.Width = float(WIDTH), .Height = float(HEIGHT), .MaxDepth = 1};

    tracker->Begin(pass.frame, true, false, !depth_only);
    discovery::Geometry draw{.depth = pass.inputs[6], .viewport = pass.viewport, .depth_reversed = false,
                             .depth_writable = true};
    draw.depth.format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    tracker->BindDepth(draw.depth, resources.inputs[6]);
    tracker->Draw(draw, 33);
    draw.depth.id = 2;
    draw.depth_reversed = true;
    draw.colors[0] = pass.inputs[1];
    if (!depth_only) {
      draw.colors[1] = pass.inputs[3];
      draw.colors[2] = pass.inputs[4];
      draw.colors[3] = pass.inputs[7];
    }
    tracker->BindDepth(draw.depth, resources.inputs[2]);
    tracker->Draw(draw, 1);
    tracker->Record(&pass, false, nullptr, nullptr, &resources);
    const auto proof = tracker->Finish(pass.outputs[n == 6 ? 0 : 1].id, context);
    const auto& last = tracker->scene.last;
    if (n == 6) {
      Check(!last.directedDepth && !last.directedMotion && !proof.confirmed, "non-displayed result kept a directed role");
#if defined(NR_NEXUS_DEV_CONTROL)
      Check(!proof.motion_rule.layout && !proof.depth_rule.layout, "offscreen lookups do not reach readers");
#endif
      continue;
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    Check(proof.depth_rule.layout == 504 && proof.depth_rule.direct && proof.depth_rule.source == db::Source::SHARED,
          "actual directed depth");
    if (!depth_only) {
      namespace feed = renodx::addons::dlss5::scene_feed;
      ue4::Fields fields{.frame = proof.frame, .depth_id = 2, .motion = resources.inputs[3], .depth = resources.inputs[2]};
      fields.motion_id = 4;
      proof.Attach(fields);
      Check(fields.rules.depth.layout == 504 && !fields.rules.motion.layout, "alternate image does not inherit a rule");
      fields.motion_id = 3;
      proof.Attach(fields);
      Check(fields.rules.motion.layout == 507 && fields.rules.motion.direct
                && fields.rules.motion.method == db::RuleUse::Method::SRV, "selected shader image");
      const feed::ObservedBase base{.rules = fields.rules};
      using enum feed::Source;
      const auto mixed = base.Consumed(feed::Consumer::FG, DISCOVERED, PLANE);
      Check(mixed.motion.layout == 507 && !mixed.depth.layout
                && !base.Consumed(feed::Consumer::NR, NVOF, GAME).motion.layout
                && !base.Consumed(feed::Consumer::GAME_TAA, DISCOVERED, DISCOVERED).depth.layout,
            "filter each final reader and reject game/estimator fallbacks");
      auto composite = base;
      composite.rules.decode.start_qpc = 35;
      const auto learned = composite.Consumed(feed::Consumer::SR, DISCOVERED, DISCOVERED);
      Check(learned.decode.start_qpc == 35 && !learned.decode.layout && !learned.decode.direct
                && !composite.Consumed(feed::Consumer::NR, NVOF, DISCOVERED).decode.start_qpc,
            "an image-learned decode has a start time without a catalog hit");
      composite.rules.object_input = true;
      composite.rules.decode = fields.rules.motion;
      const auto input = composite.Consumed(feed::Consumer::SR, RECONSTRUCTED, DISCOVERED);
      Check(!base.Consumed(feed::Consumer::SR, RECONSTRUCTED, DISCOVERED).motion.layout
                && input.motion.layout == 507 && input.object_input && !input.decode.layout
                && input.depth.layout == 504 && !composite.Consumed(feed::Consumer::FG, NVOF, GAME).object_input,
            "object input to a reconstruction is distinct from a delivered game motion field");
    }
#endif
    Check(last.directedDepth == 2 && proof.independent_depth == 2 && !proof.other_depth && !tracker->next_depth,
          "known Z with competing originals and a single draw");
    const auto& source = tracker->SelectedDepth();
    Check(source.image.plane && source.image.reversed.value_or(false), "actual directed depth view and direction");
    Check(pass.graph.color == 1 && pass.graph.depth == 2 && pass.graph.output == 1
          && pass.graph.history == (depth_only ? 3u : 5u), "noncontiguous register indices");
    if (n > 1) {
      Check(last.pipeline == pass.shader.generation && last.displayedSlot == 1 && last.outputs.Has(pass.outputs[1].id),
            "the real displayed pass and its secondary result");
    }
    if (depth_only) {
      Check(!proof.confirmed && !last.passMotion && !last.motion.Winner() && !proof.motion,
            "D-only output manufactured temporal motion");
    } else {
      Check(last.directedMotion == 3 && proof.motion == 3 && !proof.other_motion && pass.graph.motion == 3,
            "directed velocity despite a competing high-ranked attachment");
      const auto field = tracker->velocity.Field(context, proof.motion);
      Check(field && field.image == resources.inputs[3] && field.surface.motion_encoding.yz
            && field.surface.motion_encoding.CurrentJitter(), "source field preserves exact channel and decoder");
      Check(proof.confirmed == (n >= 4), "MRT display proof and feedback continuity");
    }
  }
  for (const auto& count : probe.counts) {
    Check(!count.lookups && !count.proven && !count.conflicts, "confirmed roles re-queried generic rules");
  }
  auto mismatched = Temporal(1);
  mismatched.shader.program = tag;
  mismatched.inputs[1].slot = 2;
  mismatched.inputs[2].slot = 4;
  mismatched.inputs[2].format = DXGI_FORMAT_R16_UNORM;
  mismatched.inputs[3].slot = 7;
  mismatched.input_count = 4;
  const auto roles = discovery::ProgramRoles::Read(&mismatched);
  Check(roles.color == 1 && roles.depth == UINT32_MAX && roles.output == UINT32_MAX && roles.history == UINT32_MAX,
        "one changed format or missing register invalidated another slot");
  program::Publish(nullptr);
}

void ProducerOutputs(ID3D11DeviceContext* context, bool compute, db::State state) {
  using enum db::Field;
  auto catalog = std::make_shared<program::Index>();
  auto& writer = catalog->Add(db::Api::DX11, compute, program::Hash::FNV32, 0x1111);
  auto& temporal = catalog->Add(db::Api::DX11, true, program::Hash::FNV32, 0x2222);
  const auto output = compute ? "shader.uav" : "shader.rtv";
  const auto view = compute ? "uav" : "rtv";
  writer.GetWrite(MOTION) = {.state = state, .slot = compute ? 0u : 2u, .method = output, .value = view,
                             .source = db::Source::COMBINED, .layout = 0x1111};
  writer.GetWrite(DEPTH) = {.state = state, .slot = compute ? 3u : 0u, .method = output, .value = view};
  writer.Get(DEPTH) = {.state = db::State::CONFIRMED, .slot = 4, .method = "shader.srv", .value = "srv"};
  temporal.Get(PASS) = {.state = db::State::CONFIRMED, .slot = 2, .method = "shader.output", .value = "uav"};
  temporal.Get(COLOR) = {.state = db::State::CONFIRMED, .slot = 1, .method = "shader.srv", .value = "srv"};
  temporal.GetWrite(HISTORY) = {.state = state, .slot = 3, .method = "shader.uav", .value = "uav"};
  program::Publish(std::move(catalog));
  auto tracker = std::make_unique<discovery::Tracker>();
  ComPtr<ID3D11Device> device;
  context->GetDevice(&device);
  Resources resources;
  for (uint32_t i : {2u, 3u}) {
    const D3D11_TEXTURE2D_DESC desc{.Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = 1,
        .Format = i == 2 ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_R16G16_SNORM, .SampleDesc = {1, 0},
        .BindFlags = UINT(D3D11_BIND_SHADER_RESOURCE | (compute ? D3D11_BIND_UNORDERED_ACCESS : D3D11_BIND_RENDER_TARGET))};
    Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, resources.inputs[i].GetAddressOf())), "producer image");
  }
  for (uint64_t n = 1; n <= 6; ++n) {
    auto read = Temporal(n);
    read.shader.program = program::Identify(db::Api::DX11, true, nullptr, 0, 0, 0x2222);
    read.inputs[2] = Plane(2, 2, DXGI_FORMAT_R32_FLOAT, Kind::DEPTH);
    read.inputs[3] = Plane(3, 3, DXGI_FORMAT_R16G16_SNORM, Kind::MOTION);
    read.inputs[4] = Plane(4, 4, DXGI_FORMAT_R16G16_FLOAT, Kind::MOTION);
    read.outputs[1] = read.outputs[0];
    read.outputs[1].slot = 3;
    read.outputs[0].slot = 2;
    read.outputs[0].id += 10;
    read.output_count = 2;
    // Both previous images are read. The real history is the second,
    // not the first picture encountered or the current u3 destination.
    read.inputs[0] = read.inputs[5];
    read.inputs[0].slot = 0;
    read.inputs[0].id += 10;
    Pass write{.frame = read.frame, .compute = compute, .shader = {.reflected = true, .generation = 77},
               .groups = {WIDTH / 8, HEIGHT / 8, 1}, .output_count = 2};
    write.shader.program = program::Identify(db::Api::DX11, compute, nullptr, 0, 0, 0x1111);
    write.outputs[0] = read.inputs[compute ? 3 : 2];
    write.outputs[1] = read.inputs[compute ? 2 : 3];
    write.outputs[0].slot = 0;
    write.outputs[1].slot = compute ? 3 : 2;
    tracker->Begin(read.frame, true, false, true);
    discovery::Geometry draw;
    draw.colors[0] = read.inputs[1];
    draw.colors[1] = read.inputs[4];
    tracker->Draw(draw, 48);
    tracker->Record(&write);
    Check(!tracker->depth_source.Selected() && tracker->velocity.Field(context, 3).image == nullptr,
          "an output was read before its producer executed");
    if (n == 5) {
      tracker->Transfer(8, 3, discovery::graph::Kind::Copy);
      read.inputs[3].id = 8;
    }
    if (n == 6) {
      write.shader.program = {};
      tracker->Record(&write);
    }
    tracker->Record(&read, false, nullptr, nullptr, &resources);
    const auto proof = tracker->Finish(read.outputs[0].id, context);
    const auto& last = tracker->scene.last;
    if (n == 6 || state == db::State::LEARNING) {
      Check(!last.directedDepth && !last.directedMotion, "learning or overwritten producer became a direct slot");
      if (n == 1) {
        Check(proof.motion == 3 && proof.other_motion == 4, "learning lost the comparison or ignored the hint");
      }
      continue;
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    Check(proof.motion_rule.layout == 0x1111 && proof.motion_rule.source == db::Source::COMBINED
              && proof.motion_rule.method == (compute ? db::RuleUse::Method::UAV : db::RuleUse::Method::RTV),
          "actual producer lookup");
#endif
    Check(last.directedMotion == read.inputs[3].id && proof.motion == read.inputs[3].id && !proof.other_motion,
          "actual producer output did not win over the other motion view");
    Check(last.directedDepth == 2 && proof.independent_depth == 2, "producer depth not captured at its reader");
    Check(tracker->velocity.Field(context, proof.motion).image == resources.inputs[3], "motion producer owner");
    if (n >= 3) Check(read.graph.history == 5 && read.graph.traced_history, "wrong previous UAV history");
  }
}

void MaskedHdrResolve(MotionFamily family, DXGI_FORMAT format, bool swap_history) {
  auto tracker = std::make_unique<discovery::Tracker>();
  for (uint32_t n = 1; n <= 5; ++n) {
    auto pass = Temporal(n);
    pass.frame.family = family;
    pass.compute = false;
    pass.shader.textures = 0x7b;
    pass.inputs[0] = pass.inputs[2];
    pass.inputs[0].slot = 0;
    pass.inputs[1] = Plane(3, 1, DXGI_FORMAT_R16G16_FLOAT, Kind::MOTION);
    pass.inputs[2] = Plane(1, 3, format, Kind::COLOR);
    pass.inputs[3] = Plane(10 + (n + 1) % 2, swap_history ? 2 : 4, format, Kind::COLOR);
    if (swap_history) std::swap(pass.inputs[2], pass.inputs[3]);
    pass.inputs[4] = Plane(5, 5, DXGI_FORMAT_R8_UNORM, Kind::OTHER);
    pass.inputs[5] = Plane(40 + (n + 1) % 2, 6, DXGI_FORMAT_R8_UNORM, Kind::OTHER);
    pass.outputs[0] = Plane(30, 0, DXGI_FORMAT_R8_UNORM, Kind::OTHER);
    pass.outputs[1] = Plane(20, 1, format, Kind::COLOR);
    pass.outputs[2] = Plane(10 + n % 2, 2, format, Kind::COLOR);
    pass.outputs[3] = Plane(31, 3, DXGI_FORMAT_R8_UNORM, Kind::OTHER);
    pass.outputs[4] = Plane(40 + n % 2, 4, DXGI_FORMAT_R8_UNORM, Kind::OTHER);
    pass.output_count = 5;
    tracker->Begin(pass.frame);
    discovery::Geometry draw{.colors = {pass.inputs[1], pass.inputs[swap_history ? 3 : 2], pass.inputs[4]},
                             .depth = pass.inputs[0], .viewport = {.Width = float(WIDTH), .Height = float(HEIGHT)}};
    draw.depth.format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    tracker->Draw(draw, 64);
    tracker->Record(&pass);
    const auto proof = tracker->Finish(20);
    Check(!tracker->scene.last.directedMotion && !tracker->scene.last.directedDepth,
          "unsigned layout reported as a confirmed binding");
    if (family != MotionFamily::eFrostbite || swap_history || format == DXGI_FORMAT_R8_UNORM) {
      Check(!proof.confirmed && !pass.graph.accepted, "wrong family, history, or secondary mask resolve accepted");
    } else if (n == 5) {
      Check(proof.confirmed && pass.graph.accepted && pass.graph.output == 1 && pass.graph.motion == 1
            && pass.graph.color == 2 && pass.graph.history == 3 && pass.graph.depth == 0,
            "two HDR pictures with adjacent mask history were not recognized");
    }
  }
}

void RotatingProducer(ID3D11DeviceContext* context) {
  auto catalog = std::make_shared<program::Index>();
  auto& writer = catalog->Add(db::Api::DX11, true, program::Hash::FNV32, 0x3333);
  writer.Get(db::Field::MOTION) = {.state = db::State::CONFIRMED, .slot = 0, .method = "shader.uav", .value = "uav"};
  program::Publish(std::move(catalog));
  auto tracker = std::make_unique<discovery::Tracker>();
  Resources inputs;
  ComPtr<ID3D11Device> device;
  context->GetDevice(&device);
  const D3D11_TEXTURE2D_DESC desc{.Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = 1,
      .Format = DXGI_FORMAT_R16G16_UNORM, .SampleDesc = {1, 0},
      .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS};
  for (uint32_t i : {0u, 1u}) {
    Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, inputs.inputs[i].GetAddressOf())), "rotating image");
  }
  for (uint32_t n = 1; n <= 4; ++n) {
    auto pass = Temporal(n);
    pass.frame.family = MotionFamily::eDunia;
    pass.compute = false;
    pass.inputs[0] = Plane(6 + n % 2, 0, desc.Format, Kind::MOTION);
    pass.inputs[1] = Plane(6 + (n + 1) % 2, 1, desc.Format, Kind::MOTION);
    pass.inputs[2] = Plane(4, 2, DXGI_FORMAT_R11G11B10_FLOAT, Kind::COLOR);
    pass.inputs[3] = pass.inputs[5];
    pass.inputs[3].slot = 3;
    pass.input_count = 4;
    Pass producer{.frame = pass.frame, .compute = true, .shader = {.reflected = true, .generation = 77},
                  .groups = {WIDTH / 8, HEIGHT / 8, 1}, .output_count = 1};
    producer.shader.program = program::Identify(db::Api::DX11, true, nullptr, 0, 0, 0x3333);
    producer.outputs[0] = pass.inputs[0];
    tracker->Begin(pass.frame, false, false, true);
    tracker->Draw({.colors = {pass.inputs[2]}}, 30);
    tracker->Record(&producer);
    tracker->Record(&pass, false, nullptr, nullptr, &inputs);
    const auto proof = tracker->Finish(pass.outputs[0].id, context);
    const auto live = tracker->velocity.Field(context, proof.motion);
    Check(proof.motion == (n == 1 ? 7 : 6) && live && live.key == proof.motion
          && live.image == inputs.inputs[0] && live.surface.id == pass.inputs[0].id,
          "Dunia pair key addressed the previous texture");
    std::swap(inputs.inputs[0], inputs.inputs[1]);
  }
}

void PreviousCamera(ID3D11DeviceContext* context) {
  ComPtr<ID3D11Device> device;
  context->GetDevice(&device);
  ComPtr<ID3D11DeviceContext1> ranged;
  ComPtr<ID3D11Buffer> ring;
  D3D11_BUFFER_DESC cb{.ByteWidth = 1024, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
  Resources resources;
  D3D11_TEXTURE2D_DESC desc{.Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = 1,
                           .Format = DXGI_FORMAT_R32_TYPELESS, .SampleDesc = {1, 0}, .BindFlags = D3D11_BIND_SHADER_RESOURCE};
  Check(SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&ranged))) && SUCCEEDED(device->CreateBuffer(&cb, nullptr, &ring))
            && SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &resources.inputs[0])), "sampled camera resources");
  const auto depth = Plane(21, 0, DXGI_FORMAT_R32_FLOAT, Kind::DEPTH);
  for (unsigned mode = 0; mode < 3; ++mode) {
    const bool relative = mode == 0;
    const UINT slot = relative ? 0 : 2;
    auto program = std::make_shared<db::program::Bindings>();
    auto& z = program->Get(db::Field::DEPTH);
    z = {.state = db::State::CONFIRMED, .slot = 0, .method = "shader.srv", .value = "srv", .count = 1};
    auto& camera = program->Get(db::Field::CAMERA);
    camera = {.state = db::State::LEARNING, .slot = slot, .method = "shader.cbv", .value = "inverse-vp-prev",
              .words = {slot, 192, 256}, .count = 3};
    if (relative) {
      camera.value = "inverse-vp-origin-xyw";
      camera.words = {slot, 16, 80, 96};
      camera.count = 4;
    }
    Pass pass{.frame = {2, 13, WIDTH, HEIGHT}, .shader = {.buffers = 5, .reflected = true, .globals_registers = 10},
              .inputs = {depth}, .outputs = {Plane(22, 0, DXGI_FORMAT_R16G16_FLOAT, Kind::MOTION)},
              .input_count = 1, .output_count = 1};
    discovery::ProgramRoles::ShaderBindings projection;
    Check(discovery::ProgramRoles::Resolve(&pass, program, &projection).depth == 0 && !projection,
          "a learning camera cannot authorize a constant read or block independent depth");
    camera.state = db::State::CONFIRMED;
    z.slot = 1;
    Check(discovery::ProgramRoles::Resolve(&pass, program, &projection).depth == UINT32_MAX && !projection,
          "a camera without its matched depth leaves ordinary discovery open");
    z.slot = 0;
    const auto roles = discovery::ProgramRoles::Resolve(&pass, program, &projection);
    Check(projection && roles.depth == 0, "pair belongs to the sampled device depth");
    const auto tracker = std::make_unique<discovery::Tracker>();
    tracker->Begin(pass.frame, true, true);
    tracker->Draw({.colors = {depth}, .viewport = {.Width = float(WIDTH), .Height = float(HEIGHT)}}, 32);
    internal::Constants constants;
    constants.Begin(context, false);
    const UINT first = 16, count = 32;
    ranged->PSSetConstantBuffers1(slot, 1, ring.GetAddressOf(), &first, &count);
    constants.Read(context, &resources, false, &pass, projection);
    std::array<std::byte, 1024> upload{};
    const auto put = [&](size_t offset, const auto& values) {
      std::memcpy(upload.data() + 16 * first + offset, values.data(), sizeof(values));
    };
    using Matrix = std::array<float, 16>;
    const Matrix inverse{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 8, 0};
    if (relative) {
      put(16, inverse);
      put(80, std::array{10.f, 12.f, 18.f});
      put(96, std::array<float, 12>{1, 0, 0, -9.9375f, 0, 1, 0, -12, 0, 0, 1, -18});
    } else if (mode == 1) {
      put(192, inverse);
      put(256, Matrix{1, 0, 0, .0625f, 0, 1, 0, 0, 0, 0, 0, .125f, 0, 0, 1, 0});
    } else {
      put(192, Matrix{1, 0, .5f, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1});
      put(256, Matrix{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1});
    }
    context->UpdateSubresource(ring.Get(), 0, nullptr, upload.data(), 0, 0);
    constants.Write(reinterpret_cast<uintptr_t>(device.Get()), reinterpret_cast<uintptr_t>(ring.Get()),
                    cb.ByteWidth, 0, cb.ByteWidth, upload.data());
    constants.Read(context, &resources, false, &pass, projection);
    if (relative) {
      discovery::DepthImage::Transform pair;
      pass.shader.globals_registers = 6;
      const auto pose = internal::PassConstants(pass, resources).RelativeProjection(camera, &pair);
      Check(!pair && pose.world_to_clip[3] == -10, "missing previous rows preserve the independently valid pose");
      pass.shader.globals_registers = 10;
    }
    tracker->Record(&pass, false, nullptr, &roles, &resources);
    auto& source = tracker->SelectedDepth();
    auto& image = source.image;
    Check(source.AtTemporalPass(context, depth.id) == depth.id && image.clip_to_previous, "sampled camera pair");
    Check(relative ? image.camera.world_to_clip[3] == -10 : !image.camera, "only the absolute pose may leave the segment");
    renodx::addons::dlss5::bridge::CameraHistory raw, normalized;
    float out[11];
    Check(!image.AdvanceCamera(raw, {}, true, 1, out) && image.AdvanceCamera(raw, image.camera, true, 2, out)
              && out[0] == 1 && out[2] == .5f && out[3] == 0, "adjacent raw depth uses the actual previous rows");
    normalized.sequence = 1;
    Check(image.AdvanceCamera(normalized, image.camera, false, 2, out) && out[2] == -.5f && out[3] == .5f
              && !image.AdvanceCamera(raw, image.camera, true, 4, out), "independent depth direction and skipped reference");
    if (relative) {
      (*image.clip_to_previous)[10] = -1.f;
      Check(image.AdvanceCamera(normalized, image.camera, false, 3, out) && out[2] == 0,
            "an unprojectable previous row leaves the absolute history available");
    }
    source.Draw(depth, 1, true, true, {WIDTH, HEIGHT});
    Check(source.AtTemporalPass(context, depth.id) == depth.id && !image.clip_to_previous, "new draws invalidate prior rows");
    ID3D11Buffer* empty = nullptr;
    context->PSSetConstantBuffers(slot, 1, &empty);
  }
}

void PackedDepth(ID3D11DeviceContext* context) {
  namespace api = reshade::api;
  const float fx = float(HEIGHT) / WIDTH;
  std::array<float, 16> rows{fx, 0, 0, -fx, 0, 1, 0, 0, 0, 0, 0, .125f, 0, 0, 1, -.5f};
  const api::resource buffer{77};
  const api::resource_desc desc(sizeof(rows), api::memory_heap::gpu_only, api::resource_usage::constant_buffer);
  const api::subresource_data data{rows.data()};
  const api::buffer_range range{buffer, 0, UINT64_MAX};
  const auto color = Plane(25, 0, DXGI_FORMAT_R16G16B16A16_FLOAT, Kind::COLOR);
  auto dsv = Plane(2, 0, DXGI_FORMAT_D32_FLOAT, Kind::DEPTH);
  dsv.depth_stencil = true;
  ComPtr<ID3D11Device> device;
  context->GetDevice(&device);
  Resources resources;
  ComPtr<ID3D11Texture2D> depth;
  D3D11_TEXTURE2D_DESC image{.Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = 1,
                            .Format = color.format, .SampleDesc = {1, 0}, .BindFlags = D3D11_BIND_SHADER_RESOURCE};
  Check(SUCCEEDED(device->CreateTexture2D(&image, nullptr, &resources.inputs[0])), "packed scene input");
  image.Format = DXGI_FORMAT_R32_FLOAT;
  const auto scalar = Plane(27, 1, image.Format, Kind::DEPTH);
  Check(SUCCEEDED(device->CreateTexture2D(&image, nullptr, &resources.inputs[1])), "positive view distances");
  image.Format = dsv.format;
  image.BindFlags = D3D11_BIND_DEPTH_STENCIL;
  Check(SUCCEEDED(device->CreateTexture2D(&image, nullptr, &depth)), "associated geometry depth");
  for (const auto encoding : {DepthEncoding::LINEAR_W, DepthEncoding::SIGNED_SQUARE_W,
                              DepthEncoding::LINEAR_X, DepthEncoding::DEVICE}) {
    const bool separate = encoding == DepthEncoding::LINEAR_X;
    const auto input = (separate ? scalar.id : color.id);
    auto catalog = std::make_shared<program::Index>();
    auto& program = catalog->Add(db::Api::DX11, false, program::Hash::CRC32, 0x5668);
    auto& source = program.Get(db::Field::COLOR);
    source = {.state = db::State::CONFIRMED, .slot = 0, .method = "shader.srv", .value = "srv", .count = 1};
    auto& z = program.Get(db::Field::DEPTH);
    z = source;
    z.slot = (separate ? 1u : 0u);
    z.value = (separate ? "srv.x.linear" : encoding == DepthEncoding::LINEAR_W ? "srv.w.linear"
               : encoding == DepthEncoding::SIGNED_SQUARE_W ? "srv.w.signed-square" : "srv.w");
    db::program::Publish(std::move(catalog));
    auto tracker = std::make_unique<discovery::Tracker>();
    for (unsigned n = 1; n <= 4; ++n) {
      Pass pass{.frame = {n, 12, WIDTH, HEIGHT}, .shader = {.reflected = true, .generation = 11},
                .input_count = 1, .output_count = 1};
      pass.shader.program = program::Identify(db::Api::DX11, false, nullptr, 0, 0x5668);
      pass.inputs[0] = color;
      if (separate) {
        pass.inputs[pass.input_count++] = scalar;
      }
      pass.outputs[0] = Plane(26, 0, color.format, Kind::COLOR);
      tracker->Begin(pass.frame, true, true);
      tracker->BindDepth(dsv, depth);
      discovery::Geometry geometry{.depth = dsv, .viewport = {.Width = float(WIDTH), .Height = float(HEIGHT)},
                                   .depth_reversed = true, .depth_writable = true};
      auto& vertex = *tracker->depth_source.vertex;
      auto& buffers = vertex.Bindings();
      if (n != 1) {
        buffers.Init(buffer, desc, &data);
        buffers.Bind({{}, 1, 0, 1, api::descriptor_type::constant_buffer, &range});
        for (unsigned i = 0; i < 32; ++i) buffers.Draw(vertex.draws, WIDTH, HEIGHT);
      }
      if (n == 4) {
        tracker->Draw(geometry, 32);
        geometry.depth.id = 3;
      }
      geometry.colors[0] = color;
      if (separate) {
        geometry.colors[1] = scalar;
      }
      tracker->Draw(geometry, 32);
      tracker->Record(&pass, false, nullptr, nullptr, &resources);
      const auto proof = tracker->Finish(26, context);
      const bool packed = n != 1 && n != 4 && encoding != DepthEncoding::DEVICE;
      Check(pass.graph.color == 0 && tracker->scene.last.directedDepth == (packed ? input : 0),
            "packed color needs a supported recipe and its own current camera");
      if (packed) {
        const auto& saved = tracker->SelectedDepth().image;
        Check(proof.independent_depth == input && saved.encoding == encoding && saved.camera
              && saved.depth_from_w[1] == .125f && saved.reversed.value_or(false),
              "the packed depth channel lost the geometry camera");
      }
    }
  }
  // A standalone linearization pass has no paired DSV. The consumer
  // supplies the current and previous row-vector VP at different offsets.
  auto catalog = std::make_shared<program::Index>();
  auto& lookup = catalog->Add(db::Api::DX11, false, program::Hash::CRC32, 0x5669);
  lookup.Get(db::Field::DEPTH) = {.state = db::State::CONFIRMED, .slot = 1, .format = 41,
                                 .method = "shader.srv", .value = "srv.x.linear", .count = 1};
  lookup.Get(db::Field::CAMERA) = {.state = db::State::CONFIRMED, .slot = 0, .method = "shader.cbv",
                                  .value = "vp-prev", .words = {0, 304, 240}, .count = 3};
  program::Publish(std::move(catalog));
  auto tracker = std::make_unique<discovery::Tracker>();
  ComPtr<ID3D11DeviceContext1> ranged;
  ComPtr<ID3D11Buffer> ring;
  D3D11_BUFFER_DESC cb{.ByteWidth = 8192, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
  Check(SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&ranged))) && SUCCEEDED(device->CreateBuffer(&cb, nullptr, &ring)),
        "projection constant ring");
  internal::Constants constants;
  constexpr UINT FIRST = 64;
  std::array<std::byte, 8192> upload{};
  std::array<float, 16> vp;
  for (uint32_t i = 0; i < vp.size(); ++i) vp[i] = rows[i % 4 * 4 + i / 4];
  std::memcpy(upload.data() + FIRST * 16 + 240, vp.data(), sizeof(vp));
  vp[14] = .25f;
  std::memcpy(upload.data() + FIRST * 16 + 304, vp.data(), sizeof(vp));
  for (unsigned n = 1; n <= 3; ++n) {
    Pass pass{.frame = {n, 13, WIDTH, HEIGHT}, .shader = {.buffers = 1, .reflected = true, .generation = 12,
                                                         .globals_registers = 32},
              .inputs = {color, scalar}, .outputs = {Plane(28, 0, color.format, Kind::COLOR)},
              .input_count = 2, .output_count = 1};
    pass.shader.program = program::Identify(db::Api::DX11, false, nullptr, 0, 0x5669);
    tracker->Begin(pass.frame, true);
    tracker->Draw({.colors = {color, scalar}, .viewport = {.Width = float(WIDTH), .Height = float(HEIGHT)}}, 1);
    constants.Begin(context, n > 1);
    context->UpdateSubresource(ring.Get(), 0, nullptr, upload.data(), 0, 0);
    constants.Write(reinterpret_cast<uintptr_t>(device.Get()), reinterpret_cast<uintptr_t>(ring.Get()),
                    cb.ByteWidth, 0, cb.ByteWidth, upload.data());
    const UINT registers = (n == 3 ? 16 : 32);
    ranged->PSSetConstantBuffers1(0, 1, ring.GetAddressOf(), &FIRST, &registers);
    std::shared_ptr<const program::Bindings> projection;
    const auto roles = discovery::ProgramRoles::Read(&pass, &projection);
    Check(projection && roles.depth == 1, "request constants for the exact shader range");
    constants.Read(context, &resources, false, &pass, std::move(projection));
    tracker->Record(&pass, false, nullptr, &roles, &resources);
    const auto proof = tracker->Finish(28, context);
    Check(tracker->scene.last.directedDepth == (n == 2 ? scalar.id : 0),
          "previous VP, short and stale ranges cannot establish linear depth");
    if (n == 2) {
      Check(proof.independent_depth == scalar.id && tracker->SelectedDepth().image.depth_from_w[1] == .25f,
            "the current VP supplies the scalar view depth projection");
    }
  }
  ID3D11Buffer* empty = nullptr;
  context->PSSetConstantBuffers(0, 1, &empty);
  program::Publish(nullptr);
}

}  // namespace

int main() {
  try {
    using enum db::State;
    db::exchange = Exchange;
    auto pass = Temporal(1);
    unsigned visits = 0;
    auto layout = discovery::BindingLayout::Visit(pass, true, [&](const Surface&, uint64_t) { ++visits; });
    Check(visits == pass.input_count + pass.output_count, "CRC, FNV and feedback must share a binding walk");
    Check(layout.primary == STRAY_CRC && layout.upstream == STRAY_FNV && ue4::Matches(pass), "Stray TAA identity");
    pass.shader.crc32 = ue4::TAAU_SHADER_CRC32;
    pass.shader.taa_fnv32 = 0xed0bf55b;
    layout = discovery::BindingLayout::Of(pass);
    Check(layout.primary == 0x0bea5a0a935f9f80 && layout.upstream == 0x2b902f0f1a3bbe64, "Stray TAAU identity");
    pass.shader.taa_fnv32 = 0xc01cd60e;
    pass.inputs[1].format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    pass.inputs[3].format = DXGI_FORMAT_R16G16_UNORM;
    pass.inputs[4] = pass.inputs[5];
    pass.inputs[4].slot = 4;
    pass.input_count = 5;
    Check(discovery::BindingLayout::Of(pass).upstream == 0xda28274ef6127970, "Visage TAA identity");
    pass.shader.taa_fnv32 = 0x878314a0;
    Check(discovery::BindingLayout::Of(pass).upstream == 0xda83b8d609b2a06a, "Visage TAAU identity");
    pass.inputs[3].slot = 7;
    Check(discovery::BindingLayout::Of(pass).upstream != 0xda83b8d609b2a06a, "slot mismatch");
    Replay({});
    Replay({.state = LEARNING});
    Replay({.state = CONFIRMED});
    Replay({.state = CONFIRMED, .upstream = true});
    Replay({.state = CONFIRMED, .motion = 7, .history = 2, .picture = 5});
    Replay({.state = CONFIRMED, .motion = UINT32_MAX});
    Replay({.state = CONFIRMED}, false);
    BridgeLayouts();
    probe = {.state = CONFIRMED};
    discovery::Tracker tracker;
    for (uint64_t n = 1; n <= 15; ++n) {
      auto bridge = Temporal(n);
      bridge.shader.crc32 = 0x8e2dc705;
      bridge.shader.taa_fnv32 = 0;
      bridge.shader.size = 10932;
      bridge.shader.globals_registers = 26;
      bridge.inputs[1].format = DXGI_FORMAT_R16G16B16A16_FLOAT;
      Check(discovery::BindingLayout::Of(bridge).primary == BRIDGE_CRC, "Bridge Curse identity");
      tracker.Begin(bridge.frame, true, false, true);
      discovery::Geometry draw;
      draw.colors[0] = bridge.inputs[1];
      draw.colors[1] = bridge.inputs[3];
      draw.depth = bridge.inputs[2];
      draw.depth.format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
      draw.viewport = {.Width = float(WIDTH), .Height = float(HEIGHT), .MaxDepth = 1};
      tracker.Draw(draw, 18);
      auto borrower = bridge;
      borrower.shader.crc32 = 0;
      borrower.shader.generation = 102;
      borrower.index = 1;
      borrower.inputs[5].id = 30 + (n + 1) % 2;
      borrower.outputs[0].id = 20 + n % 2;
      if (n == 15) {
        tracker.Transfer(borrower.inputs[5].id, 0, discovery::graph::Kind::Clear);
        tracker.Transfer(bridge.inputs[5].id, 0, discovery::graph::Kind::Clear);
      }
      if (n == 8) {
        tracker.Record(&bridge);
        tracker.Record(&borrower);
      } else {
        tracker.Record(&borrower);
        tracker.Record(&bridge);
      }
      tracker.Transfer(30 + n % 2, bridge.outputs[0].id, discovery::graph::Kind::Copy);
      Pass post{.frame = bridge.frame, .index = 3, .shader = {.reflected = true, .generation = 103},
                .input_count = 2, .output_count = 1};
      post.inputs[0] = borrower.outputs[0];
      post.inputs[1] = bridge.outputs[0];
      post.outputs[0] = Plane(40, 0, DXGI_FORMAT_R8G8B8A8_UNORM, Kind::COLOR);
      tracker.Record(&post);
      // A decoder can report a standing convention without sampling
      // this image. That does not supply a measurement of this SRV.
      tracker.scene.feedback.Observe(3, true, n);
      const auto proof = tracker.Finish(40);
      // Swapping stage order breaks ownership until the producer and its
      // borrower recover. Clearing both aliases kills that proof again.
      const bool expected = n == 6 || n == 7 || n == 13 || n == 14;
      Check(!borrower.graph.accepted && proof.confirmed == expected, "shared history owner and recovery");
      if (n < 8 || expected) {
        Check(ue4::Matches(bridge) == expected, "packed UE4 producer");
      }
    }
    for (const auto field : {db::Field::PASS, db::Field::HISTORY, db::Field::DEPTH, db::Field::MOTION}) {
      Check(probe[field].lookups == 1, "resource changes queried an unchanged typed layout");
    }
    Check(probe[db::Field::MOTION].located == 1 && !probe[db::Field::MOTION].proven,
          "a velocity binding without image evidence became proven");
    db::exchange = nullptr;
    std::cout << "PASS MOCK DX11 temporal binding rules, per-field fallback and query counts\n";
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    Check(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                      &device, nullptr, &context)), "WARP");
    db::exchange = Exchange;
    Replay({.state = LEARNING}, true, context.Get());
    Replay({.state = CONFIRMED, .motion = 7}, true, context.Get());
    for (bool compute : {false, true}) {
      Directed(context.Get(), compute, false);
      Directed(context.Get(), compute, true);
    }
    std::cout << "PASS MOCK/WARP DX11 directed PS/CS, MRT, sparse slots, depth-only, source ownership and encoding\n";
    db::exchange = nullptr;
    ProducerOutputs(context.Get(), false, CONFIRMED);
    ProducerOutputs(context.Get(), true, CONFIRMED);
    ProducerOutputs(context.Get(), true, LEARNING);
    RotatingProducer(context.Get());
    program::Publish(nullptr);
    MaskedHdrResolve(MotionFamily::eFrostbite, DXGI_FORMAT_R16G16B16A16_FLOAT, false);
    MaskedHdrResolve(MotionFamily::eFrostbite, DXGI_FORMAT_R11G11B10_FLOAT, false);
    MaskedHdrResolve(MotionFamily::eFrostbite, DXGI_FORMAT_R8_UNORM, false);
    MaskedHdrResolve(MotionFamily::eFrostbite, DXGI_FORMAT_R11G11B10_FLOAT, true);
    MaskedHdrResolve(MotionFamily::eNone, DXGI_FORMAT_R11G11B10_FLOAT, false);
    std::cout << "PASS MOCK Frostbite HDR MRTs and mask history without a shader signature\n";
    std::cout << "PASS MOCK/WARP producer RTV/UAV readback, history, copy, overwrite, candidate priority and rotation\n";
    PreviousCamera(context.Get());
    std::cout << "PASS WARP sampled camera origin, previous XYW, composed and precomposed camera motion\n";
    PackedDepth(context.Get());
    std::cout << "PASS WARP packed-W and linear-X depth, geometry and ranged VP, fallback\n";
    constexpr char source[] = R"(
      Texture2D<float4> t0, t1, t2, t3, t4;
      RWTexture2D<float4> output : register(u0);
      cbuffer A : register(b0) { float a; }
      cbuffer B : register(b1) { float b; }
      [numthreads(8,8,1)] void main(uint3 p : SV_DispatchThreadID) {
        output[p.xy] = (t0[p.xy] + t1[p.xy] + t2[p.xy]) * a + (t3[p.xy] + t4[p.xy]) * b;
      })";
    ComPtr<ID3DBlob> blob;
    Check(SUCCEEDED(D3DCompile(source, sizeof(source), nullptr, nullptr, nullptr, "main", "cs_5_0", 0, 0, &blob, nullptr)),
          "compile CS");
    ComPtr<ID3D11ComputeShader> shader;
    const auto* data = static_cast<const uint8_t*>(blob->GetBufferPointer());
    const auto size = blob->GetBufferSize();
    Check(SUCCEEDED(device->CreateComputeShader(data, size, nullptr, &shader)), "create CS");
    internal::TagShader(shader.Get(), data, size, true);
    Shader identity;
    UINT bytes = sizeof(identity);
    uint32_t fnv = 0x811c9dc5;
    for (size_t i = 0; i < size; ++i) {
      fnv ^= data[i];
      fnv *= 0x01000193;
    }
    Check(SUCCEEDED(shader->GetPrivateData(internal::SHADER_KEY, &bytes, &identity)) && identity.taa_srvs == 5
          && identity.taa_fnv32 == fnv && identity.crc32 == renodx::utils::hash::ComputeCRC32(data, size),
          "identity over complete DXBC");
    db::exchange = Exchange;
    const auto texture = [&](DXGI_FORMAT format) {
      ComPtr<ID3D11Texture2D> image;
      D3D11_TEXTURE2D_DESC desc{.Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = 1,
                                .Format = format, .SampleDesc = {1, 0}, .BindFlags = D3D11_BIND_RENDER_TARGET};
      Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &image)), "camera image");
      return image;
    };
    const auto color = Plane(1, 0, DXGI_FORMAT_R8G8B8A8_UNORM, Kind::COLOR);
    const auto two = Plane(3, 3, DXGI_FORMAT_R16G16_FLOAT, Kind::MOTION);
    const auto color_image = texture(color.format);
    const auto second = texture(two.format);
    discovery::graph::Trace trace;
    for (const auto state : {UNKNOWN, LEARNING, CONFIRMED}) {
      const auto one = Plane(2, 1, state == CONFIRMED ? DXGI_FORMAT_R16G16_UNORM : two.format, Kind::MOTION);
      const auto first = texture(one.format);
      probe = {.state = state, .promote = true};
      discovery::UnitySceneSource camera;
      const auto& counts = probe[db::Field::MOTION];
      for (unsigned n = 1; n <= 6; ++n) {
        camera.Begin({.owner = 10, .motion = true});
        camera.Target(one, first);
        camera.Target(two, second);
        camera.Target(color, color_image);
        discovery::Writes writes;
        *writes.Find(one.id) = {.id = one.id, .draws = 32, .rank = 6};
        if (n != 5) {
          *writes.Find(two.id) = {.id = two.id, .draws = 12, .rank = 6};
        }
        camera.Capture(context.Get(), {n, 1, WIDTH, HEIGHT}, writes, 0);
        const bool fallback = state == UNKNOWN || n == 5;
        Check(camera.motion_layout && camera.paired && camera.velocity.source.id == (fallback ? one.id : two.id),
              "targeted Unity camera and same-frame fallback");
        camera.Finish(trace, n == 1 ? 4 : color.id);
        if (n == 1) {
          Check(!counts.located && !counts.proven, "unrelated camera published a location");
        }
        if (n == 3 || n == 4) {
          camera.ProveMotion();
        }
      }
      Check(counts.lookups == 1 + unsigned(one.format != two.format) + counts.proven && !counts.conflicts
            && counts.proven == unsigned(state != CONFIRMED),
            "Unity query and proof boundaries");
    }
    db::exchange = nullptr;
    std::cout << "PASS WARP DXBC identity, Unity camera slot, live-write fallback and proof edges\n";
#if defined(NR_NEXUS_DEV_CONTROL)
    std::cout << "PASS scene-rule-dx11 dev=1\n";
#else
    std::cout << "PASS scene-rule-dx11 dev=0\n";
#endif
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL " << error.what() << '\n';
    return 1;
  }
}
