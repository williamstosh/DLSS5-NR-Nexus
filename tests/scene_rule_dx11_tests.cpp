/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <d3dcompiler.h>

#include <array>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string_view>

#include "../temporal/scene_graph_dx11.hpp"
#include "../temporal/scene_ue4_dx11.hpp"

namespace {
using namespace renodx::addons::dlss5::scene_feed::dx11;
namespace db = renodx::addons::dlss5::scene_feed::database;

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
  std::array<Counts, 12> counts{};
  bool bad = false;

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
  if (context) {
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    D3D11_TEXTURE2D_DESC desc{.Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = 1,
                              .Format = DXGI_FORMAT_R32G8X24_TYPELESS, .SampleDesc = {1, 0},
                              .BindFlags = D3D11_BIND_DEPTH_STENCIL};
    for (auto& image : depth) {
      Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &image)), "depth candidate");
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
      ++post.input_count;
    }
    post.outputs[0] = Plane(30, 0, DXGI_FORMAT_R8G8B8A8_UNORM, Kind::COLOR);
    tracker.Record(&post);
    if (n == 6) {
      tracker.scene.feedback.Observe(3, true, n);
      tracker.measured_motion_key = 3;
    }
    const auto result = tracker.Finish(30, context);
    Check(result.confirmed == (n >= 4 && n < 7), "history, write and display proof");
    if (!result.confirmed) continue;
    Check(pass.graph.color == 1 && pass.graph.motion == 3 && pass.graph.depth == 2 && pass.graph.history == 5,
          "actual compact input roles");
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
    db::exchange = nullptr;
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
