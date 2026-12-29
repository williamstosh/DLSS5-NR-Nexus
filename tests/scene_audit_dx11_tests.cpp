/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <d3d11sdklayers.h>
#include <DirectXPackedVector.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

#include "../temporal/scene_audit_dx11.hpp"
#include "../temporal/scene_graph_dx11.hpp"
#include "dx11_scene_test_gpu.hpp"
#include "scene_ue4_fixture.hpp"

namespace {
using namespace renodx::addons::dlss5::scene_feed::dx11;

void Check(bool valid, const char* message) {
  if (!valid) throw std::runtime_error(message);
}

template <class T>
T Sample(ID3D11DeviceContext* context, ID3D11Texture2D* texture, UINT x, UINT y) {
  ComPtr<ID3D11Device> device;
  context->GetDevice(&device);
  D3D11_TEXTURE2D_DESC desc{};
  texture->GetDesc(&desc);
  desc.Width = desc.Height = 1;
  desc.Usage = D3D11_USAGE_STAGING;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  desc.BindFlags = 0;
  ComPtr<ID3D11Texture2D> staging;
  Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging)), "sample staging");
  const D3D11_BOX box{x, y, 0, x + 1, y + 1, 1};
  context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, texture, 0, &box);
  D3D11_MAPPED_SUBRESOURCE mapped{};
  Check(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "sample completion");
  T value{};
  std::memcpy(&value, mapped.pData, sizeof(value));
  context->Unmap(staging.Get(), 0);
  return value;
}

void CheckPackedDepth(ID3D11DeviceContext* context) {
  using DirectX::PackedVector::XMConvertFloatToHalf;
  namespace policy = ::scene_feed::live_policy;
  using renodx::addons::dlss5::bridge::SceneProjection;
  constexpr UINT WIDTH = 6, HEIGHT = 3;
  constexpr policy::SceneRegion ACTIVE{4, 1, true, 1, 1};
  ComPtr<ID3D11Device> device;
  context->GetDevice(&device);
  D3D11_TEXTURE2D_DESC desc{.Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = 1,
                            .Format = DXGI_FORMAT_R16G16B16A16_FLOAT, .SampleDesc = {1, 0},
                            .BindFlags = D3D11_BIND_SHADER_RESOURCE};
  ComPtr<ID3D11Texture2D> texture;
  Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &texture)), "scene color with W");
  Surface color{.id = 49, .width = WIDTH, .height = HEIGHT, .format = desc.Format, .kind = Kind::COLOR,
                .depth_encoding = DepthEncoding::LINEAR_W};
  discovery::DepthSource source;
  source.Begin(true);
  source.Sampled(color, texture, 16, {}, ACTIVE);
  Check(!source.Selected(), "missing projection cannot turn color into device Z");
  const SceneProjection orthographic{.world_to_clip = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}};
  Check(!discovery::DepthFromW(orthographic)[1], "reject non-perspective W");

  // View origin and orientation both matter. Forward Z = 1 - 16/W,
  // reverse Z = 16/W. Neither uses the red channel or the DSV's default.
  const SceneProjection forward{.world_to_clip = {.8, 0, -.6, 4, 0, 1, 0, -7, .6, 0, .8, 24, .6, 0, .8, 40}};
  const SceneProjection reverse{.world_to_clip = {.8, 0, -.6, 4, 0, 1, 0, -7, 0, 0, 0, 16, .6, 0, .8, 40}};
  const auto resolve = [&](DepthEncoding encoding, const SceneProjection& pose, std::array<float, 4> alpha,
                           bool inverted, std::array<float, 4> expected) {
    std::array<uint16_t, WIDTH * HEIGHT * 4> pixels{};
    for (size_t i = 0; i < alpha.size(); ++i) {
      const auto at = (WIDTH + 1 + i) * 4;
      pixels[at] = XMConvertFloatToHalf(.125f);
      pixels[at + 3] = XMConvertFloatToHalf(alpha[i]);
    }
    context->UpdateSubresource(texture.Get(), 0, nullptr, pixels.data(), WIDTH * 8, 0);
    source.Begin(true);
    color.depth_encoding = encoding;
    source.Sampled(color, texture, 16, {}, ACTIVE, pose);
    Check(source.AtTemporalPass(context, color.id) == color.id, "copy packed alpha");
    // If Finish repeats the copy, the original alpha is lost.
    pixels.fill(0);
    context->UpdateSubresource(texture.Get(), 0, nullptr, pixels.data(), WIDTH * 8, 0);
    Check(source.Finish(context, nullptr, 0, color.id, 0, {}, 0, false, true) == color.id,
          "retain the original temporal snapshot");
    auto& image = source.image;
    Check(image.encoding == encoding && image.camera.world_to_clip == pose.world_to_clip
              && image.reversed == inverted && MotionAudit::DecodeDepth(context, image, 8, 2),
          "packed alpha uses the geometry projection");
    for (UINT x = 0; x < 8; ++x) {
      Check(std::abs(Sample<float>(context, image.normalized.Get(), x, 1) - expected[x / 2]) < 1e-6f,
            "near-one Z from the active viewport");
    }
  };
  resolve(DepthEncoding::LINEAR_W, forward, {16, 32, 64, 0}, false, {1, .5f, .25f, 0});
  resolve(DepthEncoding::SIGNED_SQUARE_W, reverse, {-4, -1, 1, 0}, true, {.25f, .5f, 1.f / 512, 1});

  color.kind = Kind::DEPTH;
  color.depth_encoding = DepthEncoding::LINEAR_X;
  color.format = DXGI_FORMAT_R16_UNORM;
  source.Begin(true);
  source.Sampled(color, texture, 16, {}, ACTIVE, forward);
  Check(!source.Selected(), "normalized samples need an explicit view-distance scale");
  auto scaled = reverse;
  for (auto& value : scaled.world_to_clip) value *= 2;
  desc.Format = color.format = DXGI_FORMAT_R32_FLOAT;
  std::array<float, WIDTH * HEIGHT> distances{};
  distances[WIDTH + 1] = 32;
  distances[WIDTH + 2] = 131072;
  distances[WIDTH + 3] = -1;
  distances[WIDTH + 4] = std::numeric_limits<float>::infinity();
  D3D11_SUBRESOURCE_DATA linear{distances.data(), WIDTH * 4, 0};
  Check(SUCCEEDED(device->CreateTexture2D(&desc, &linear, texture.ReleaseAndGetAddressOf())), "scalar FP32 view depth");
  source.Sampled(color, texture, 16, {}, ACTIVE, scaled);
  Check(source.AtTemporalPass(context, color.id) == color.id && MotionAudit::DecodeDepth(context, source.image)
            && Sample<float>(context, source.image.normalized.Get(), 0, 0) == .5f
            && Sample<float>(context, source.image.normalized.Get(), 1, 0) == 1.f / 8192
            && Sample<float>(context, source.image.normalized.Get(), 2, 0) == 0.f
            && Sample<float>(context, source.image.normalized.Get(), 3, 0) == 0.f,
        "scalar view Z preserves FP32 range and does not inherit homogeneous projection scale");

  // The same scalar FP16 view can change semantics between two passes.
  desc.Format = color.format = DXGI_FORMAT_R16_FLOAT;
  std::array<uint16_t, WIDTH * HEIGHT> scalar{};
  scalar.fill(XMConvertFloatToHalf(.75f));
  D3D11_SUBRESOURCE_DATA init{scalar.data(), WIDTH * 2, 0};
  Check(SUCCEEDED(device->CreateTexture2D(&desc, &init, texture.ReleaseAndGetAddressOf())), "scalar FP16 depth");
  source.Begin(true);
  source.Sampled(color, texture, 16, {}, ACTIVE, forward);
  Check(source.AtTemporalPass(context, color.id) == color.id && MotionAudit::DecodeDepth(context, source.image)
            && Sample<float>(context, source.image.normalized.Get(), 0, 0) == 1.f, "typed FP16 view depth");
  source.Begin(true);
  color.depth_encoding = DepthEncoding::DEVICE;
  source.Sampled(color, texture, 16, false, ACTIVE);
  Check(source.AtTemporalPass(context, color.id) == color.id && MotionAudit::DecodeDepth(context, source.image)
            && Sample<float>(context, source.image.normalized.Get(), 0, 0) == .25f, "typed FP16 device depth");
}

void CheckConvention() {
  namespace policy = ::scene_feed::live_policy;
  internal::MotionConvention convention;
  // A tie with just one shifted axis cannot establish both axes, and
  // textureless pairs must not keep a high-frequency probe running.
  for (UINT i = 0; i < policy::kRejectAuditPairs; ++i) {
    convention.Add({3000, 0, 200000, 0, 200000}, 5);
  }
  Check(!convention.Learning() && !convention.IncludesJitter() && !convention.Votes(), "ambiguous axis");
  for (UINT i = 0; i < policy::kMinAuditPairs; ++i) {
    convention.Add({3000, 0, 200000, 200000, 200000}, 5);
  }
  Check(!convention.IncludesJitter(), "one-sided jitter cannot settle the convention");
  convention.Add({3000, 0, 200000, 200000, 200000}, 10);
  Check(convention.IncludesJitter() == true, "resolve on a subsequent watch");
  convention.Add({3000, 200000, 0, 200000, 200000}, 10);
  Check(!convention.IncludesJitter() && convention.Learning(), "an opposite result revokes the convention");
}

void CheckOrientation(ID3D11DeviceContext* context, bool flipped) {
  namespace policy = ::scene_feed::live_policy;
  constexpr UINT WIDTH = 640, HEIGHT = 360;
  std::vector<uint64_t> z(WIDTH * HEIGHT);
  std::vector<uint32_t> image(WIDTH * HEIGHT);
  // Horizontal bands only in the top half. Both orientations see the
  // depth edges, but only one agrees with the incoming scene luma.
  for (UINT y = 0; y < HEIGHT; ++y) {
    const UINT row = y / 2;
    const bool high = row >= 10 && row < 90 && ((row - 10) / 16) % 2 == 0;
    for (UINT x = 0; x < WIDTH; ++x) {
      image[y * WIDTH + x] = (high ? 0x781e03c0u : 0u);
      z[(flipped ? HEIGHT - 1 - y : y) * WIDTH + x] = std::bit_cast<UINT>(high ? .75f : .25f);
    }
  }
  ue4::test::Fixture fixture;
  Check(fixture.Setup(context, WIDTH, HEIGHT, z), "orientation pass");
  auto& pass = fixture.pass;
  pass.shader.generation = 1;
  pass.compute = !flipped;
  pass.graph = {.temporal = true, .accepted = true, .layout = 1, .color = 1, .depth = 2, .motion = 3,
                .history = 5, .output = 0, .width = WIDTH, .height = HEIGHT, .depth_draws = 2, .motion_draws = 1};
  if (!pass.compute) {
    for (UINT slot = 0; slot < fixture.srvs.size(); ++slot) {
      context->PSSetShaderResources(slot, 1, fixture.srvs[slot].GetAddressOf());
    }
  }
  context->UpdateSubresource(fixture.resources.inputs[1].Get(), 0, nullptr, image.data(), WIDTH * 4, 0);
  MotionAudit audit;
  AuditedMotion out;
  const bool reverse_z = !flipped;
  const bool want_motion = !flipped;
  const UINT settle = policy::kMinOrientVotes + (want_motion ? 1 : 0);
  for (UINT i = 0; i <= settle; ++i) {
    pass.frame.sequence = i + 1;
    Check(!audit.Observe(context, pass, fixture.resources, &out, reverse_z, true, nullptr, want_motion)
              && out.depth && !out.motion_valid && !out.receipt_queued, "orientation without velocity");
    const float depth = Sample<float>(context, out.depth.Get(), 64, 28);
    if (i < settle) {
      Check(!out.depth_orientation_known && !out.depth_flipped, "insufficient votes");
    } else {
      Check(out.depth_orientation_known && out.depth_flipped == flipped && !audit.FlipKnown()
                && audit.DepthVotes(flipped) == policy::kMinOrientVotes, "edge orientation threshold");
      Check(depth == (reverse_z ? .75f : .25f), "Z and row direction are independent");
    }
  }
  ++pass.frame.sequence;
  Check(!audit.Observe(context, pass, fixture.resources, &out, !reverse_z, true)
            && out.depth && !out.depth_orientation_known && !audit.DepthVotes(flipped), "discard old depth convention");
  if (!flipped) {
    audit.Reset();
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    const discovery::LiveField picture{1, pass.inputs[1], fixture.resources.inputs[1], fixture.srvs[1], {WIDTH, HEIGHT}};
    discovery::LivePairs live;
    live.other_depth = {102, pass.inputs[2], fixture.resources.inputs[2], fixture.srvs[2], {WIDTH, HEIGHT}, true};
    live.depth.key = 101;
    live.depth.active = {WIDTH, HEIGHT};
    live.depth.surface = {.id = 101, .width = WIDTH, .height = HEIGHT, .format = DXGI_FORMAT_R32_FLOAT};
    const std::vector<float> flat(WIDTH * HEIGHT, .5f);
    const D3D11_TEXTURE2D_DESC desc{.Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = 1,
        .Format = DXGI_FORMAT_R32_FLOAT, .SampleDesc = {1, 0}, .BindFlags = D3D11_BIND_SHADER_RESOURCE};
    const D3D11_SUBRESOURCE_DATA data{.pSysMem = flat.data(), .SysMemPitch = WIDTH * sizeof(float)};
    Check(SUCCEEDED(device->CreateTexture2D(&desc, &data, &live.depth.image))
              && SUCCEEDED(device->CreateShaderResourceView(live.depth.image.Get(), nullptr, &live.depth.view)),
          "flat depth comparison");
    for (UINT n = 0; n <= policy::kMinAuditPairs; ++n) {
      pass.frame.sequence = n + 1;
      if (n == policy::kMinAuditPairs) {
        Check(audit.CollectPending(context) && !audit.CollectPending(context), "poll the last comparison without a new draw");
      } else {
        Check(!audit.ObserveLive(context, pass.frame, picture, live, &out) && out.depth
                  && Sample<float>(context, out.depth.Get(), 64, 28) == .5f, "keep current depth without motion");
      }
      renodx::addons::dlss5::bridge::MotionFeedback result;
      audit.TakeFeedback(result);
      Check(result.accepted_depth == (n == policy::kMinAuditPairs ? 102u : 0u) && !result.accepted_motion,
            "compare depth independently of motion");
    }
  }
  context->ClearState();
}

void CheckReading(ID3D11DeviceContext* context, bool encoded, bool with_camera = false) {
  namespace policy = ::scene_feed::live_policy;
  // The second fixture exercises both partially covered edges of a group.
  const UINT WIDTH = (encoded ? 640u : 642u), HEIGHT = (encoded ? 360u : 362u);
  const UINT threads = ((WIDTH + 7) / 8) * ((HEIGHT + 7) / 8) * 64;
  ComPtr<ID3D11Device> device;
  context->GetDevice(&device);
  ue4::test::Fixture fixture;
  Check(fixture.Setup(context, WIDTH, HEIGHT), "synthetic pass");
  auto& pass = fixture.pass;
  auto& resources = fixture.resources;
  pass.shader.generation = 1;
  pass.compute = encoded;
  pass.graph = {.temporal = true, .accepted = true, .layout = 1, .color = 1, .depth = 2, .motion = 3,
                .history = 5, .output = 0, .width = WIDTH, .height = HEIGHT, .depth_draws = 2, .motion_draws = 1};
  // Opposite horizontal directions and distinct magnitudes disambiguate
  // mirrored rows from an inverted sign. The left strip has no written data.
  std::vector<uint64_t> motion(WIDTH * HEIGHT);
  std::vector<uint32_t> color(WIDTH * HEIGHT);
  const auto frame = [&](UINT t, int shift = 0, bool uniform = false) {
    for (UINT y = 0; y < HEIGHT; ++y) {
      for (UINT x = 0; x < WIDTH; ++x) {
        const int dx = (uniform || y < HEIGHT / 2 ? 4 : -6);
        const int dy = (uniform || y < HEIGHT / 2 ? 2 : 4);
        const UINT a = (x + t * dx + shift) >> 1;
        const UINT b = (y + t * dy + shift) >> 1;
        UINT noise = a * 0x219C8975u ^ b * 0xF32119DBu;
        noise ^= noise >> 13;
        noise *= 0x85EBCA6Bu;
        color[y * WIDTH + x] = ((noise >> 31) ? 0x781e03c0u : 0u);
        if (t || x < 32) continue;
        if (encoded) {
          const auto u = static_cast<UINT>(std::lround(32767.f - dx * .499f * 65535.f / WIDTH));
          const auto v = static_cast<UINT>(std::lround(32767.f + dy * .499f * 65535.f / HEIGHT));
          motion[y * WIDTH + x] = (x == 64 ? 0x7FFF7FFFu : (v << 16) | u);
        } else {
          std::array uv{float(dx) / WIDTH, float(dy) / HEIGHT};
          if (x == 96) {
            uv[0] = std::numeric_limits<float>::quiet_NaN();
          }
          if (x == 97) {
            uv[1] = 1.f;
          }
          motion[(HEIGHT - 1 - y) * WIDTH + x] = std::bit_cast<uint64_t>(uv);
        }
      }
    }
    context->UpdateSubresource(resources.inputs[1].Get(), 0, nullptr, color.data(), WIDTH * 4, 0);
  };
  frame(0);
  if (!encoded) {
    D3D11_TEXTURE2D_DESC desc{};
    resources.inputs[3]->GetDesc(&desc);
    desc.Format = DXGI_FORMAT_R32G32_FLOAT;
    auto& view = fixture.srvs[3];
    Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, resources.inputs[3].ReleaseAndGetAddressOf()))
              && SUCCEEDED(device->CreateShaderResourceView(resources.inputs[3].Get(), nullptr, view.ReleaseAndGetAddressOf())),
          "float motion");
    ComPtr<ID3D11Texture2D> texture;
    Check(internal::ReadSurface(view.Get(), pass.frame, 3, 0, desc.Format, &pass.inputs[3], &texture), "typed view");
    for (UINT slot = 0; slot < fixture.srvs.size(); ++slot) {
      context->PSSetShaderResources(slot, 1, fixture.srvs[slot].GetAddressOf());
    }
  }
  context->UpdateSubresource(resources.inputs[3].Get(), 0, nullptr, motion.data(), WIDTH * 8, 0);
  fixture.Bind();
  ComPtr<ID3D11DeviceContext1> immediate;
  Check(SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&immediate))), "D3D11.1");
  const UINT start = 16, length = 16;
  immediate->CSSetConstantBuffers1(0, 1, fixture.view.GetAddressOf(), &start, &length);
  const auto check_state = [&]() {
    UINT offset = 0, count = 0;
    ComPtr<ID3D11Buffer> buffer;
    immediate->CSGetConstantBuffers1(0, 1, &buffer, &offset, &count);
    Check(offset == start && count == length && buffer == fixture.view, "game CB range");
    ComPtr<ID3D11ComputeShader> shader;
    context->CSGetShader(&shader, nullptr, nullptr);
    Check(shader == fixture.shader, "game CS");
    ComPtr<ID3D11UnorderedAccessView> original;
    context->CSGetUnorderedAccessViews(0, 1, &original);
    Check(original == fixture.output, "game UAV");
    for (UINT i = 0; i < fixture.srvs.size(); ++i) {
      ComPtr<ID3D11ShaderResourceView> view;
      context->CSGetShaderResources(i, 1, &view);
      Check(view == fixture.srvs[i], "game CS SRV");
      if (!pass.compute) {
        context->PSGetShaderResources(i, 1, &view);
        Check(view == fixture.srvs[i], "game PS SRV");
      }
    }
  };
  if (!encoded) {
    // The same vector on both halves proves the scale and signs before
    // either row order can win. Continue learning the flip independently.
    MotionAudit uniform;
    AuditedMotion early;
    for (UINT i = 0; i <= policy::kMinAuditPairs + 1; ++i) {
      pass.frame.sequence = i + 1;
      frame(i, 0, true);
      if (!i) context->UpdateSubresource(resources.inputs[3].Get(), 0, nullptr, motion.data(), WIDTH * 8, 0);
      uniform.Observe(context, pass, resources, &early);
      Sample<uint32_t>(context, resources.inputs[1].Get(), 0, 0);
    }
    Check(uniform.State() == policy::AuditState::eProven && !uniform.FlipKnown() && early.motion
          && early.coverage && !early.phase_orientation_known && Sample<uint8_t>(context, early.coverage.Get(), 128, 32) == 2,
          "a proven velocity scale and direction do not need a separate depth flip verdict");
    frame(0);
    context->UpdateSubresource(resources.inputs[3].Get(), 0, nullptr, motion.data(), WIDTH * 8, 0);
    // Same translating fields as below, encoded like Unity Built-in.
    // Compare the camera's color, then overwrite the original inputs as
    // a post effect could before Present. No temporal pass or CB is used.
    std::vector<uint64_t> speed(WIDTH * HEIGHT), empty(speed.size());
    for (UINT y = 0; y < HEIGHT; ++y) {
      const std::array uv{(y < HEIGHT / 2 ? -4.f : 6.f) / WIDTH, (y < HEIGHT / 2 ? 2.f : 4.f) / HEIGHT};
      std::fill_n(speed.begin() + (HEIGHT - y - 1) * WIDTH, WIDTH, std::bit_cast<uint64_t>(uv));
    }
    discovery::UnitySceneSource source;
    discovery::Writes writes;
    const auto& mv = pass.inputs[3];
    *writes.Find(mv.id) = {.id = mv.id, .draws = 1, .rank = policy::VelocityRank(mv.format)};
    discovery::graph::Trace trace;
    MotionAudit camera_audit;
    AuditedMotion sample;
    for (UINT n = 0; n <= policy::kMinAuditPairs + 1; ++n) {
      frame(n);
      context->UpdateSubresource(resources.inputs[3].Get(), 0, nullptr, speed.data(), WIDTH * 8, 0);
      source.Begin({1, true, false});
      source.Target(mv, resources.inputs[3]);
      auto picture = pass.inputs[1];
      picture.slot = 0;
      source.Target(picture, resources.inputs[1]);
      source.Capture(context, pass.frame, writes, 0);
      source.Finish(trace, picture.id);
      Check(source.visible && source.paired, "event captured written color and velocity");
      context->UpdateSubresource(resources.inputs[3].Get(), 0, nullptr, empty.data(), WIDTH * 8, 0);
      auto image = pass.frame;
      image.sequence = n + 1;
      const bool proven = camera_audit.ObserveScene(context, image, source, &sample);
      Check(proven == (n > policy::kMinAuditPairs), "no event delivery before the existing audit proves velocity");
      Sample<uint32_t>(context, resources.inputs[1].Get(), 0, 0);
    }
    Check(sample.motion && sample.coverage && !sample.receipt_queued && sample.convention_known && !sample.raw_includes_jitter
              && !sample.coverage_insufficient, "built-in vectors need no invented phase");
    const auto uv = Sample<std::array<uint16_t, 2>>(context, sample.motion.Get(), 128, 32);
    using DirectX::PackedVector::XMConvertHalfToFloat;
    Check(std::abs(XMConvertHalfToFloat(uv[0]) * WIDTH - 4.f) < .04f
              && std::abs(XMConvertHalfToFloat(uv[1]) * HEIGHT - 2.f) < .04f,
          "normalized camera motion uses the pre-overlay rows");
    context->UpdateSubresource(resources.inputs[3].Get(), 0, nullptr, motion.data(), WIDTH * 8, 0);
    check_state();
  }
  MotionAudit audit;
  AuditedMotion out;
  if (encoded && !with_camera) {
    // As in upstream's live_compose_warp_test, compare the object's own
    // vector against the camera. A vertical move over vertical stripes
    // and no move both fit. Only the camera's depth-dependent X move fails.
    const auto family = pass.frame.family;
    pass.frame.family = MotionFamily::eUnreal4;
    const auto game_camera = [WIDTH](bool, bool) noexcept {
      return SceneCameraEvidence{.camera_pair = true,
          .clip_to_previous = {1.f, 0.f, 32.f / WIDTH, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 0.f}};
    };
    std::vector<uint64_t> sparse(motion.size());
    const auto v = static_cast<UINT>(std::lround(32767.f + 4.f * .499f * 65535.f / HEIGHT));
    for (UINT i = 0; i < WIDTH * HEIGHT; ++i) {
      const auto x = i % WIDTH;
      color[i] = (x & 4) ? 0x781e03c0u : 0u;
      if (x >= 32 && x < 160) sparse[i] = (v << 16) | 0x7fffu;
    }
    context->UpdateSubresource(resources.inputs[1].Get(), 0, nullptr, color.data(), WIDTH * 4, 0);
    context->UpdateSubresource(resources.inputs[3].Get(), 0, nullptr, sparse.data(), WIDTH * 8, 0);
    discovery::DepthImage attachment;
    attachment.plane = fixture.srvs[2];
    attachment.active = policy::RegionOf(0, 0, float(WIDTH), float(HEIGHT), WIDTH, HEIGHT, true);
    attachment.reversed = true;
    pass.graph.depth = UINT32_MAX;
    for (UINT n = 0; n <= policy::kMinMoverPairs + 1; ++n) {
      pass.frame.sequence = n + 1;
      const bool proven = audit.Observe(context, pass, resources, &out, true, true, game_camera, true, nullptr, &attachment);
      Sample<uint32_t>(context, resources.inputs[1].Get(), 0, 0);
      Check(proven == (n > policy::kMinMoverPairs), "moving object proof requires the matching camera pairs");
      check_state();
    }
    Check(audit.ByMovers() && !audit.Pairs() && out.coverage_insufficient, "DX11 sparse proof over attached depth");
#if defined(NR_NEXUS_DEV_CONTROL)
    Check(out.object_input && out.motion_id == pass.inputs[3].id, "learned sparse motion keeps its input binding");
#endif
    Check(!out.convention_known && out.motion && out.coverage && out.camera_fill
              && Sample<uint8_t>(context, out.coverage.Get(), 19, 30) == 1
              && Sample<uint8_t>(context, out.coverage.Get(), 96, 30) == 2,
          "object proof must deliver the camera fill and native mask independently of phase receipts");
    const auto sparse_uv = Sample<std::array<uint16_t, 2>>(context, out.motion.Get(), 96, 30);
    const auto camera_uv = Sample<std::array<uint16_t, 2>>(context, out.motion.Get(), 19, 30);
    Check(std::abs(DirectX::PackedVector::XMConvertHalfToFloat(sparse_uv[1]) * HEIGHT - 4.f) < .02f
              && std::abs(DirectX::PackedVector::XMConvertHalfToFloat(camera_uv[0]) * WIDTH - 4.f) < .02f,
          "a proven mover keeps its game vector and the unwritten pixel follows camera Z");
    // Inverting these stripes is neutral for every vertical reading.
    // The previous submission is retired on the next Observe.
    audit.Reset();
    std::fill(sparse.begin(), sparse.end(), (v << 16) | 0x7fffu);
    context->UpdateSubresource(resources.inputs[3].Get(), 0, nullptr, sparse.data(), WIDTH * 8, 0);
    for (UINT n = 1; n <= 6; ++n) {
      for (auto& pixel : color) pixel ^= 0x781e03c0u;
      context->UpdateSubresource(resources.inputs[1].Get(), 0, nullptr, color.data(), WIDTH * 4, 0);
      pass.frame.sequence = n;
      const auto same_pair = [&](bool a, bool b) noexcept {
        auto view = game_camera(a, b);
        view.camera_pair = n == 3 || n == 4;
        if (n == 3) view.clip_to_previous[2] = 0.f;
        return view;
      };
      Check(!audit.Observe(context, pass, resources, &out, true, true, same_pair, true, nullptr, &attachment),
            "neutral picture cannot prove a reading");
      Sample<uint32_t>(context, resources.inputs[1].Get(), 0, 0);
      Check(audit.Pairs() == (n >= 5 ? 1u : 0u), "neutral comparison only counts a matching camera translation");
    }
    pass.graph.depth = 2;
    pass.frame.family = family;
    context->UpdateSubresource(resources.inputs[3].Get(), 0, nullptr, motion.data(), WIDTH * 8, 0);
    audit.Reset();
  }
  if (!encoded && !with_camera) {
    D3D11_TEXTURE2D_DESC desc{};
    resources.inputs[3]->GetDesc(&desc);
    ComPtr<ID3D11Texture2D> alternate;
    ComPtr<ID3D11ShaderResourceView> alternate_view;
    Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &alternate))
              && SUCCEEDED(device->CreateShaderResourceView(alternate.Get(), nullptr, &alternate_view)),
          "alternating motion allocation");
    context->CopyResource(alternate.Get(), resources.inputs[3].Get());
    for (UINT n = 0; n <= 2 * policy::kMinAuditPairs + 2; ++n) {
      if (n) {
        std::swap(resources.inputs[3], alternate);
        std::swap(fixture.srvs[3], alternate_view);
        pass.inputs[3].id = internal::SurfaceId(resources.inputs[3].Get());
        context->PSSetShaderResources(3, 1, fixture.srvs[3].GetAddressOf());
        context->CSSetShaderResources(3, 1, fixture.srvs[3].GetAddressOf());
      }
      pass.frame.sequence = n + 1;
      frame(n);
      const bool proven = audit.Observe(context, pass, resources, &out);
      Sample<uint32_t>(context, resources.inputs[1].Get(), 0, 0);
      Check(proven == (n >= 2 * policy::kMinAuditPairs + 1), "alternating fields need their own evidence");
      if (proven) Check(audit.Pairs() == policy::kMinAuditPairs && audit.BestRatio() < .1, "alternating motion proof");
      check_state();
    }
    audit.Reset();
    const discovery::LiveField picture{1, pass.inputs[1], resources.inputs[1], fixture.srvs[1], {WIDTH, HEIGHT}};
    discovery::LivePairs live;
    live.motion = {201, pass.inputs[3], resources.inputs[3], fixture.srvs[3], {WIDTH, HEIGHT}};
    live.other_motion = {202, pass.inputs[3], alternate, alternate_view, {WIDTH, HEIGHT}};
    const std::vector<float> wrong(WIDTH * HEIGHT * 2, 30.f);
    context->UpdateSubresource(resources.inputs[3].Get(), 0, nullptr, wrong.data(), WIDTH * 8, 0);
    for (UINT n = 0; n <= policy::kMinAuditPairs + 1; ++n) {
      pass.frame.sequence = n + 1;
      frame(n);
      Check(!audit.ObserveLive(context, pass.frame, picture, live, &out), "do not replace a submitted input");
      Sample<uint32_t>(context, resources.inputs[1].Get(), 0, 0);
      renodx::addons::dlss5::bridge::MotionFeedback result;
      audit.TakeFeedback(result);
      Check(result.accepted_motion == (n == policy::kMinAuditPairs + 1 ? 202u : 0u), "choose the better motion");
    }
    std::swap(live.motion, live.other_motion);
    frame(static_cast<UINT>(pass.frame.sequence++));
    Check(audit.ObserveLive(context, pass.frame, picture, live, &out) && out.motion && out.coverage && !out.receipt_queued
              && audit.Pairs() == policy::kMinAuditPairs, "reuse the binding's proven reading");
    using DirectX::PackedVector::XMConvertHalfToFloat;
    const auto uv = Sample<std::array<uint16_t, 2>>(context, out.motion.Get(), 128, 32);
    Check(std::abs(XMConvertHalfToFloat(uv[0]) * WIDTH - 4.f) < .04f
              && std::abs(XMConvertHalfToFloat(uv[1]) * HEIGHT - 2.f) < .04f, "promoted DX11 normalized motion");
    context->UpdateSubresource(resources.inputs[3].Get(), 0, nullptr, motion.data(), WIDTH * 8, 0);
    audit.Reset();
  }
  for (UINT n = 0; n <= policy::kMinAuditPairs + 1; ++n) {
    pass.frame.sequence = n + 1;
    frame(n);
    const bool independent = n <= policy::kMinAuditPairs;
    const bool reversed = (n % 2) != 0;
    if (n == 3) {
      ++pass.inputs[2].id;
    } else if (n == 4) {
      --pass.inputs[2].height;
    }
    const bool delivered = audit.Observe(context, pass, resources, &out,
                                         (independent ? std::optional<bool>(reversed) : std::nullopt), independent);
    if (n == 3) {
      --pass.inputs[2].id;
    } else if (n == 4) {
      ++pass.inputs[2].height;
    }
    check_state();
    // Test-only completion forces the previous submission to be available
    // for the next non-blocking poll. The production observer never waits.
    Sample<uint32_t>(context, resources.inputs[1].Get(), 0, 0);
    if (n <= policy::kMinAuditPairs) {
      Check(!delivered && !out.motion && !out.motion_valid && !out.coverage, "premature proof");
      if (n == 3 || n == 4) {
        Check(!out.sample_observed && !out.depth && !out.width, "no stale depth after a binding or extent mismatch");
      } else {
        Check(out.sample_observed && out.depth && !out.depth_orientation_known
                  && out.frame.sequence == pass.frame.sequence && out.frame.epoch == pass.frame.epoch
                  && out.width == WIDTH && out.height == HEIGHT, "independent depth identity");
        Check(Sample<float>(context, out.depth.Get(), 100, 32) == (reversed ? .25f : .75f),
              "independent depth follows current Z convention");
      }
    } else {
      Check(delivered && out.motion_valid && out.motion && out.coverage && out.depth
                && !out.convention_known && out.receipt_queued && audit.FlipKnown(),
            "a proven reading delivers its GPU mask without a raster receipt");
    }
  }
  Check(audit.Pairs() == policy::kMinAuditPairs && audit.BestRatio() < 0.1, "upstream proof threshold");
  Check(out.coverage_insufficient && out.no_data_share > 0, "empty strip detected");

  // One case stores the raster step in the vectors themselves. In the
  // other the images move by the step in addition to the stored vector.
  // No Z convention is needed to independently attest the motion field.
  const auto camera = [&](bool known, bool flipped) noexcept {
    const float j = (pass.frame.sequence % 2 ? 1.f : -1.f);
    const float y = (flipped ? -j : j);
    return SceneCameraEvidence{.continuous = true, .phase_known = known && flipped == !encoded,
                               .jitter_x = j, .jitter_y = y, .previous_jitter_x = -j, .previous_jitter_y = -y,
                               .camera_pair = false};
  };
  const auto active_frame = [&]() {
    ++pass.frame.sequence;
    const int shift = (encoded || (pass.frame.sequence % 2) ? 0 : 2);
    frame(static_cast<UINT>(pass.frame.sequence), shift);
  };
  for (UINT i = 0; i <= policy::kMinAuditPairs + 1; ++i) {
    active_frame();
    Check(audit.Observe(context, pass, resources, &out, std::nullopt, true, camera, true)
              && out.phase_orientation_known && out.phase_flipped == !encoded
              && out.depth && out.depth_orientation_known && out.width == WIDTH
              && out.height == HEIGHT && out.frame.sequence == pass.frame.sequence, "motion independent of Z");
    Sample<uint32_t>(context, resources.inputs[1].Get(), 0, 0);
    if (i <= policy::kMinAuditPairs) {
      Check(!out.convention_known && out.motion && out.coverage && out.receipt_queued
                && audit.Poll(context, pass.frame.sequence, pass.frame.epoch), "phase learning does not suspend current velocity");
    }
  }
  Check(out.convention_known && out.raw_includes_jitter == encoded && out.motion && out.coverage
            && out.receipt_queued && audit.ConventionVotes() == policy::kMinAuditPairs, "raster convention");
  const auto sparse = audit.Poll(context, pass.frame.sequence, pass.frame.epoch);
  const UINT missing = HEIGHT * (encoded ? 32u : 34u);
  Check(sparse && sparse->motion == out.motion && sparse->coverage == out.coverage && sparse->discovered_motion
            && sparse->unknown_pixels == missing && sparse->native_pixels == WIDTH * HEIGHT - missing
            && !sparse->reconstructed_pixels, "phase alone cannot fill holes");
  Check(Sample<uint8_t>(context, out.coverage.Get(), 8, 32) == 0, "unwritten marker");
  if (encoded) {
    Check(Sample<uint8_t>(context, out.coverage.Get(), 64, 32) == 2, "explicit encoded zero is valid");
  } else {
    Check(!Sample<uint8_t>(context, out.coverage.Get(), 96, 32)
              && !Sample<uint8_t>(context, out.coverage.Get(), 97, 32), "invalid and implausible vectors");
  }
  for (UINT y : {32u, 280u}) {
    Check(Sample<uint8_t>(context, out.coverage.Get(), 128, y) == 2, "native coverage");
    const auto uv = Sample<std::array<uint16_t, 2>>(context, out.motion.Get(), 128, y);
    using DirectX::PackedVector::XMConvertHalfToFloat;
    const float phase_step = (encoded ? -2.f : 0.f);
    Check(std::abs(XMConvertHalfToFloat(uv[0]) * WIDTH - (y < HEIGHT / 2 ? 4.f : -6.f) - phase_step) < .04f
              && std::abs(XMConvertHalfToFloat(uv[1]) * HEIGHT - (y < HEIGHT / 2 ? 2.f : 4.f) - phase_step) < .04f,
          "current to previous UV");
  }
  for (UINT y = 0; y < HEIGHT; ++y) {
    auto* row = motion.data() + y * WIDTH;
    std::fill_n(row, 32, row[128]);
    row[96] = row[97] = row[128];
  }
  ComPtr<ID3D11DeviceContext> wrong_context;
  ComPtr<ID3D11Device> other_device;
  if (device->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED) {
    // Such a device cannot create deferred contexts. A different immediate
    // device still proves the actual receipt identity is not interchangeable.
    Check(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                      D3D11_SDK_VERSION, &other_device, nullptr, &wrong_context)), "independent context");
  } else {
    Check(SUCCEEDED(device->CreateDeferredContext(0, &wrong_context)), "independent deferred context");
  }
  D3D11_QUERY_DESC stats_desc{D3D11_QUERY_PIPELINE_STATISTICS, 0};
  ComPtr<ID3D11Query> stats;
  Check(SUCCEEDED(device->CreateQuery(&stats_desc, &stats)), "compute statistics");
  std::array<uint32_t, 2> native{}, packed_zero{};
  for (const bool reversed : {true, false}) {
    active_frame();
    if (!reversed) {
      // One hole on this frame must veto the previous full-coverage result.
      motion[WIDTH * 23 + 19] = 0;
    }
    context->UpdateSubresource(resources.inputs[3].Get(), 0, nullptr, motion.data(), WIDTH * 8, 0);
    context->Begin(stats.Get());
    Check(audit.Observe(context, pass, resources, &out, reversed, true, camera, true) && out.depth
              && out.depth_orientation_known && out.depth_flipped == !encoded && out.receipt_queued, "known depth via motion");
    context->End(stats.Get());
    const auto early = audit.Poll(context, pass.frame.sequence, pass.frame.epoch);
    Check(!early || (early->frame.sequence == pass.frame.sequence && early->discovered_motion),
          "an immediate poll is incomplete or belongs to this frame");
    Check(Sample<float>(context, out.depth.Get(), 100, 32) == (reversed ? .25f : .75f), "reverse Z conversion");
    D3D11_QUERY_DATA_PIPELINE_STATISTICS result{};
    Check(context->GetData(stats.Get(), &result, sizeof(result), 0) == S_OK && result.CSInvocations == threads,
          "one combined pass for proven motion and depth");
    Check(audit.Pairs() == policy::kMinAuditPairs, "locked reading");
    if (with_camera) {
      const auto row = encoded ? 23u : HEIGHT - 24u;
      native[reversed] = Sample<uint32_t>(context, out.motion.Get(), 128, row);
      if (encoded) packed_zero[reversed] = Sample<uint32_t>(context, out.motion.Get(), 64, row);
    }
    const auto sequence = pass.frame.sequence;
    const auto epoch = pass.frame.epoch;
    Check(!audit.Poll(wrong_context.Get(), sequence, epoch) && !audit.Poll(context, sequence, epoch + 1)
              && !audit.Poll(context, sequence - 1, epoch), "receipt identity");
    const auto receipt = audit.Poll(context, sequence, epoch);
    Check(receipt && receipt->frame.sequence == sequence && receipt->frame.epoch == epoch
              && receipt->width == WIDTH && receipt->height == HEIGHT && !receipt->reconstructed_pixels,
          "receipt extent and timing");
    if (reversed) {
      Check(receipt->native_pixels == WIDTH * HEIGHT && !receipt->unknown_pixels && receipt->discovered_motion
                && receipt->motion == out.motion && receipt->coverage == out.coverage, "only native complete field");
      const auto again = audit.Poll(context, sequence, epoch);
      Check(again && again->motion == receipt->motion, "another consumer of the same frame");
    } else {
      Check(receipt->motion == out.motion && receipt->coverage == out.coverage && receipt->discovered_motion
                && receipt->unknown_pixels == 1 && receipt->native_pixels == WIDTH * HEIGHT - 1,
            "a single new hole preserves the other vectors and their mask");
    }
    check_state();
  }
  if (with_camera) {
    // A supplied ClipToPrevClip is expressed in stored rows and raw Z.
    // A one-pixel motion hole is filled on the GPU while all other UVs
    // retain their decoded value. The normal probe below loses the pair.
    const auto game_camera = [&](bool known, bool flipped) noexcept {
      auto result = camera(known, flipped);
      result.camera_pair = true;
      result.clip_to_previous = {1, 0, .25f, 0, 0, 1, 0, .25f, 0, 0, 0};
      return result;
    };
    for (const bool reversed : {true, false}) {
      active_frame();
      context->Begin(stats.Get());
      discovery::DepthImage attachment;
      if (!encoded && !reversed) {
        // Same saved plane, but this pass has no depth binding. Exercise
        // the picker path with a known hole and real camera coefficients.
        attachment.plane = fixture.srvs[2];
        attachment.active = policy::RegionOf(0, 0, float(WIDTH), float(HEIGHT), WIDTH, HEIGHT, true);
        attachment.reversed = reversed;
        pass.graph.depth = UINT32_MAX;
      }
      Check(audit.Observe(context, pass, resources, &out, reversed, true, game_camera, true, nullptr, &attachment)
                && out.camera_fill && out.motion && out.coverage && out.depth,
            "real game camera completes sparse velocities before polling");
      context->End(stats.Get());
      const auto y = encoded ? 23u : HEIGHT - 24u;
      Check(Sample<uint32_t>(context, out.motion.Get(), 128, y) == native[reversed]
                && (!encoded || (Sample<uint8_t>(context, out.coverage.Get(), 64, y) == 2
                    && Sample<uint32_t>(context, out.motion.Get(), 64, y) == packed_zero[reversed])),
            "camera fill preserves decoded motion and explicit packed zero bit for bit");
      const auto uv = Sample<std::array<uint16_t, 2>>(context, out.motion.Get(), 19, y);
      using DirectX::PackedVector::XMConvertHalfToFloat;
      Check(Sample<uint8_t>(context, out.coverage.Get(), 19, y) == 1
                && Sample<uint8_t>(context, out.coverage.Get(), 128, y) == 2
                && std::abs(XMConvertHalfToFloat(uv[0]) - .03125f) < 1.e-4f
                && std::abs(XMConvertHalfToFloat(uv[1]) - (encoded ? -.125f : .125f)) < 1.e-4f,
            "camera UV applies depth direction and mirrored rows exactly once");
      const auto receipt = audit.Poll(context, pass.frame.sequence, pass.frame.epoch);
      Check(receipt && !receipt->discovered_motion && receipt->reconstructed_pixels == 1
                && receipt->native_pixels == WIDTH * HEIGHT - 1 && !receipt->unknown_pixels
                && receipt->motion == out.motion && receipt->coverage == out.coverage, "mixed motion accounting");
      D3D11_QUERY_DATA_PIPELINE_STATISTICS result{};
      const auto watch = pass.frame.sequence % policy::kWatchEveryFrames == 0;
      const UINT luma = ((WIDTH / 2 + 7) / 8) * ((HEIGHT / 2 + 7) / 8) * 64;
      Check(context->GetData(stats.Get(), &result, sizeof(result), 0) == S_OK
                && result.CSInvocations == threads + (watch ? luma : 0),
            "camera fill uses the decode dispatch and retains the scheduled luma watch");
      check_state();
    }
    if (encoded) {
      pass.inputs[3].motion_encoding = renodx::addons::dlss5::scene_feed::ParseMotionEncoding("srv.xy.ue4", true);
      active_frame();
      Check(audit.Observe(context, pass, resources, &out, true, true, game_camera) && out.motion && out.coverage
                && out.camera_fill && !out.receipt_queued && !audit.Pairs(), "direct mixed motion without CPU counts");
#if defined(NR_NEXUS_DEV_CONTROL)
      Check(out.object_input && out.motion_id == pass.inputs[3].id, "direct sparse motion keeps its input binding");
#endif
      Check(Sample<uint8_t>(context, out.coverage.Get(), 19, 23) == 1
                && Sample<uint8_t>(context, out.coverage.Get(), 64, 23) == 2, "direct camera and game mask");
      const auto still = Sample<std::array<uint16_t, 2>>(context, out.motion.Get(), 64, 23);
      using DirectX::PackedVector::XMConvertHalfToFloat;
      Check(XMConvertHalfToFloat(still[0]) == 0.f && XMConvertHalfToFloat(still[1]) == 0.f,
            "direct camera fill preserves the game's explicit zero");
      Check(!audit.Poll(context, pass.frame.sequence, pass.frame.epoch), "no previous receipt after direct switch");
      check_state();
    }
    return;
  }
  const auto images = [](bool, bool) noexcept { return SceneCameraEvidence{.image_history = true}; };
  active_frame();
  motion[WIDTH * 23 + 19] = motion[WIDTH * 23 + 128];
  context->UpdateSubresource(resources.inputs[3].Get(), 0, nullptr, motion.data(), WIDTH * 8, 0);
  Check(audit.Observe(context, pass, resources, &out, false, true, images, true)
            && out.depth && out.convention_known && out.raw_includes_jitter == encoded && out.receipt_queued == !encoded,
        "only a proven unjittered field survives missing raster phases");
  if (!encoded) {
#if defined(NR_NEXUS_DEV_CONTROL)
    Check(!out.object_input, "dense motion is not a sparse object binding");
#endif
    const auto uv = Sample<std::array<uint16_t, 2>>(context, out.motion.Get(), 128, 32);
    const auto complete = audit.Poll(context, pass.frame.sequence, pass.frame.epoch);
    Check(complete && complete->motion && complete->discovered_motion
              && std::abs(DirectX::PackedVector::XMConvertHalfToFloat(uv[0]) * WIDTH - 4.f) < .04f,
          "an unjittered velocity retains its scale and sign without a camera");
    active_frame();
    ++pass.inputs[2].id;
    Check(audit.Observe(context, pass, resources, &out, false, true, nullptr, true)
              && out.sample_observed && !out.depth && out.motion && out.coverage && out.receipt_queued
              && out.convention_known && !out.raw_includes_jitter,
          "an unrelated Z binding and no camera history cannot suppress proven velocity");
    --pass.inputs[2].id;
  } else {
    Check(out.depth && out.depth_orientation_known && out.convention_known && out.raw_includes_jitter
              && !out.motion && !out.coverage && !audit.Poll(context, pass.frame.sequence - 1, pass.frame.epoch),
          "an actually jittered reading needs a current delta, not an old receipt");
  }
  if (encoded) {
    // Keep the allocation, layout and shader unchanged. The accepted
    // reading now predicts the inverse of the new image at every watch.
    constexpr UINT PERIOD = policy::kWatchEveryFrames;
    constexpr UINT LOSS_FRAME = PERIOD * policy::kLostWindows * policy::kWatchWindowPairs + 2;
    for (++pass.frame.sequence; pass.frame.sequence <= LOSS_FRAME; ++pass.frame.sequence) {
      const UINT phase = pass.frame.sequence % PERIOD;
      if (phase < 2) {
        frame(phase);
        if (phase == 1) {
          for (auto& pixel : color) {
            pixel ^= 0x781e03c0u;
          }
          context->UpdateSubresource(resources.inputs[1].Get(), 0, nullptr, color.data(), WIDTH * 4, 0);
        }
      }
      if (pass.frame.sequence == PERIOD) {
        context->Begin(stats.Get());
      }
      const bool want_motion = pass.frame.sequence >= PERIOD * 2;
      const bool valid = audit.Observe(context, pass, resources, &out, false, true, nullptr, want_motion);
      Check(valid == (pass.frame.sequence < LOSS_FRAME) && out.depth && !out.motion && !out.receipt_queued,
            "only the row-order watch remains while depth depends on it");
      if (phase == 1) {
        Sample<float>(context, out.depth.Get(), 100, 32);
      }
      if (pass.frame.sequence == PERIOD * 2 - 1) {
        context->End(stats.Get());
        Sample<float>(context, out.depth.Get(), 100, 32);
        D3D11_QUERY_DATA_PIPELINE_STATISTICS result{};
        constexpr auto rounded = [](UINT extent) { return (extent + 7u) / 8u * 8u; };
        const UINT luma_threads = rounded(WIDTH / 2) * rounded(HEIGHT / 2);
        const UINT audit_threads = rounded(WIDTH / 2 / policy::kAuditStride)
                                   * rounded(HEIGHT / 2 / policy::kAuditStride);
        Check(context->GetData(stats.Get(), &result, sizeof(result), 0) == S_OK
                  && result.CSInvocations == PERIOD * WIDTH * HEIGHT + 2 * luma_threads + audit_threads,
              "one two-frame watch per period");
      }
    }
    Check(!out.motion_valid && !out.depth_orientation_known && audit.Losses() == 1
              && audit.WatchWindows() == policy::kLostWindows, "lost proof is not reused");
  } else {
    ++pass.frame.sequence;
    Check(!audit.Observe(context, pass, resources, &out, std::nullopt, true, camera, false)
              && out.sample_observed && out.depth && !out.receipt_queued && !audit.FlipKnown(),
          "unknown direction still delivers the depth-only observation");
  }
  pass.frame.sequence += 2;
  Check(!audit.Observe(context, pass, resources, &out, true) && !out.depth && !out.motion
            && !audit.FlipKnown() && !audit.Pairs(), "frame gap discards proof");
  ++pass.frame.sequence;
  Check(!audit.Observe(context, pass, resources, &out), "new comparison pending");
  Sample<uint32_t>(context, resources.inputs[1].Get(), 0, 0);
  ++pass.frame.sequence;
  ++pass.frame.epoch;
  Check(!audit.Observe(context, pass, resources, &out, std::nullopt, true)
            && out.sample_observed && out.depth && !audit.Skipped() && !audit.Pairs()
            && Sample<float>(context, out.depth.Get(), 100, 32) == .75f,
        "new generation discards old votes and decodes unknown Z with the upstream default");
  if (encoded) {
    for (UINT i = 0; i <= policy::kRejectAuditPairs; ++i) {
      ++pass.frame.sequence;
      Check(!audit.Observe(context, pass, resources, &out, true, true) && out.depth
                && out.sample_observed && out.frame.sequence == pass.frame.sequence,
            "depth continues during a static audit pause");
      Sample<uint32_t>(context, resources.inputs[1].Get(), 0, 0);
    }
    Check(!audit.Pairs() && audit.Skipped() == policy::kRejectAuditPairs, "pause a static scene");
    // Move for one frame per watch period, one frame after the fixed
    // comparison. A fixed-phase probe misses every one of these changes.
    constexpr UINT PERIOD = policy::kWatchEveryFrames;
    frame(0);
    for (UINT i = 1; i <= 4 * PERIOD; ++i) {
      ++pass.frame.sequence;
      if (i % PERIOD == 0) frame(i / PERIOD);
      Check(!audit.Observe(context, pass, resources, &out, true, true) && out.depth,
            "isolated changes must not bypass the motion proof or interrupt depth");
      Sample<uint32_t>(context, resources.inputs[1].Get(), 0, 0);
      if (i == PERIOD) {
        Check(!audit.Pairs() && audit.Skipped() == policy::kRejectAuditPairs + 1, "one quiet probe per period");
      }
    }
    Check(audit.Pairs() != 0, "resume learning on periodic motion after a static scene");
    ++pass.graph.layout;
  } else {
    // Deliberately unrelated displacements. A rejected motion candidate
    // must not suppress this frame's independently identified depth.
    // The reference strip translates by (4, 2) on each of 37 steps.
    const auto moving = [WIDTH, HEIGHT](bool, bool) noexcept {
      return SceneCameraEvidence{.camera_pair = true,
          .clip_to_previous = {1.f, 0.f, 0.f, 296.f / WIDTH, 0.f, 1.f, 0.f, -148.f / HEIGHT}};
    };
    for (UINT i = 0; i < policy::kRejectAuditPairs + 3; ++i) {
      frame((i + 1) * 37);
      ++pass.frame.sequence;
      Check(!audit.Observe(context, pass, resources, &out, false, true, moving)
                && out.depth && !out.motion && out.frame.sequence == pass.frame.sequence, "D without trusted M");
      Check(Sample<float>(context, out.depth.Get(), 100, 32) == .75f, "forward Z during rejection");
    }
    Check(audit.State() == policy::AuditState::eRejected, "reject mismatched velocity");
  }
  ++pass.frame.sequence;
  ++pass.inputs[3].id;
  Check(!audit.Observe(context, pass, resources, &out, true, true) && !out.motion_valid && !out.depth, "stale allocation");
  --pass.inputs[3].id;
  ++pass.frame.sequence;
  --pass.graph.width;
  Check(!audit.Observe(context, pass, resources, &out, true, true) && !out.sample_observed && !out.motion && !out.depth,
        "do not assume padded coordinates");
  ++pass.graph.width;
  ++pass.frame.sequence;
  ComPtr<ID3D11Predicate> predicate;
  D3D11_QUERY_DESC query{D3D11_QUERY_OCCLUSION_PREDICATE, 0};
  Check(SUCCEEDED(device->CreatePredicate(&query, &predicate)), "predicate");
  context->Begin(predicate.Get());
  context->End(predicate.Get());
  context->SetPredication(predicate.Get(), TRUE);
  Check(!audit.Observe(context, pass, resources, &out, true, true) && !out.sample_observed && !out.motion && !out.depth,
        "predicated pass is not evidence");
  ComPtr<ID3D11Predicate> bound;
  BOOL expected = FALSE;
  context->GetPredication(&bound, &expected);
  Check(bound == predicate && expected, "predicate preserved");
  context->SetPredication(nullptr, FALSE);
  ++pass.frame.sequence;
  Check(!audit.Observe(context, pass, resources, &out) && out.sample_observed, "fresh input can seed history");
  Check(!audit.Observe(context, pass, resources, &out) && !out.sample_observed, "repeated sample");
  check_state();
  context->ClearState();
}

}  // namespace

int main(int argc, char** argv) try {
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  const bool hardware = dx11_scene_test::CreateDevice(argc, argv, D3D11_CREATE_DEVICE_DEBUG, &device, &context);
  const bool single = (device->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED) != 0;
  ComPtr<ID3D11InfoQueue> queue;
  Check(SUCCEEDED(device.As(&queue)), "debug queue");
  CheckPackedDepth(context.Get());
  CheckConvention();
  CheckOrientation(context.Get(), false);
  CheckOrientation(context.Get(), true);
  CheckReading(context.Get(), true);
  CheckReading(context.Get(), false);
  CheckReading(context.Get(), true, true);
  CheckReading(context.Get(), false, true);
  for (uint64_t i = 0; i < queue->GetNumStoredMessages(); ++i) {
    SIZE_T size = 0;
    Check(SUCCEEDED(queue->GetMessage(i, nullptr, &size)), "debug size");
    std::vector<std::byte> bytes(size);
    auto* message = reinterpret_cast<D3D11_MESSAGE*>(bytes.data());
    Check(SUCCEEDED(queue->GetMessage(i, message, &size)), "debug message");
    Check(message->Severity > D3D11_MESSAGE_SEVERITY_WARNING, message->pDescription);
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  constexpr int DEV = 1;
#else
  constexpr int DEV = 0;
#endif
  std::cout << "PASS scene-audit-dx11 dev=" << DEV << " warp=" << (!hardware) << " single=" << single
            << " proven=1 sparse=1 uv=1 depth=1 gap=1 state=1\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
