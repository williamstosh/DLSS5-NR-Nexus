/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <d3d11sdklayers.h>
#include <DirectXPackedVector.h>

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
  for (UINT i = 0; i <= policy::kMinOrientVotes + 1; ++i) {
    pass.frame.sequence = i + 1;
    Check(!audit.Observe(context, pass, fixture.resources, &out, reverse_z, true)
              && out.depth && !out.motion_valid, "orientation without velocity");
    const float depth = Sample<float>(context, out.depth.Get(), 64, 28);
    if (i <= policy::kMinOrientVotes) {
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
  context->ClearState();
}

void CheckReading(ID3D11DeviceContext* context, bool encoded) {
  namespace policy = ::scene_feed::live_policy;
  constexpr UINT WIDTH = 640, HEIGHT = 360;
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
  const auto frame = [&](UINT t) {
    for (UINT y = 0; y < HEIGHT; ++y) {
      for (UINT x = 0; x < WIDTH; ++x) {
        const int dx = (y < HEIGHT / 2 ? 4 : -6);
        const int dy = (y < HEIGHT / 2 ? 2 : 4);
        const UINT a = (x + t * dx) >> 1;
        const UINT b = (y + t * dy) >> 1;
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
  MotionAudit audit;
  AuditedMotion out;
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
      Check(delivered && out.motion_valid && out.coverage && !out.depth && audit.FlipKnown(), "learned encoding");
    }
  }
  Check(audit.Pairs() == policy::kMinAuditPairs && audit.BestRatio() < 0.1, "upstream proof threshold");
  Check(out.coverage_insufficient && out.no_data_share > 0, "empty strip detected");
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
    Check(std::abs(XMConvertHalfToFloat(uv[0]) * WIDTH - (y < HEIGHT / 2 ? 4.f : -6.f)) < .04f
              && std::abs(XMConvertHalfToFloat(uv[1]) * HEIGHT - (y < HEIGHT / 2 ? 2.f : 4.f)) < .04f,
          "current to previous UV");
  }
  D3D11_QUERY_DESC stats_desc{D3D11_QUERY_PIPELINE_STATISTICS, 0};
  ComPtr<ID3D11Query> stats;
  Check(SUCCEEDED(device->CreateQuery(&stats_desc, &stats)), "compute statistics");
  for (const bool reversed : {true, false}) {
    ++pass.frame.sequence;
    context->Begin(stats.Get());
    Check(audit.Observe(context, pass, resources, &out, reversed, true) && out.depth
              && out.depth_orientation_known && out.depth_flipped == !encoded, "known depth via motion");
    context->End(stats.Get());
    Check(Sample<float>(context, out.depth.Get(), 100, 32) == (reversed ? .25f : .75f), "reverse Z conversion");
    D3D11_QUERY_DATA_PIPELINE_STATISTICS result{};
    Check(context->GetData(stats.Get(), &result, sizeof(result), 0) == S_OK && result.CSInvocations == WIDTH * HEIGHT,
          "one combined pass for proven motion and depth");
    Check(audit.Pairs() == policy::kMinAuditPairs, "locked reading");
    check_state();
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
      const bool valid = audit.Observe(context, pass, resources, &out, true, true);
      Check(valid == (pass.frame.sequence < LOSS_FRAME) && out.depth, "watch lifetime");
      if (phase == 1) {
        Sample<float>(context, out.depth.Get(), 100, 32);
      }
      if (pass.frame.sequence == PERIOD * 2 - 1) {
        context->End(stats.Get());
        Sample<float>(context, out.depth.Get(), 100, 32);
        D3D11_QUERY_DATA_PIPELINE_STATISTICS result{};
        constexpr UINT LUMA_THREADS = 320 * 184;
        constexpr UINT AUDIT_THREADS = 2 * 64;
        Check(context->GetData(stats.Get(), &result, sizeof(result), 0) == S_OK
                  && result.CSInvocations == PERIOD * WIDTH * HEIGHT + 2 * LUMA_THREADS + AUDIT_THREADS,
              "one two-frame watch per period");
      }
    }
    Check(!out.motion_valid && !out.depth_orientation_known && audit.Losses() == 1
              && audit.WatchWindows() == policy::kLostWindows, "lost proof is not reused");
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
            && out.sample_observed && !out.depth && !audit.Skipped() && !audit.Pairs(),
        "drop old readback without assuming depth direction");
  if (encoded) {
    for (UINT i = 0; i < policy::kRejectAuditPairs + 5; ++i) {
      ++pass.frame.sequence;
      Check(!audit.Observe(context, pass, resources, &out, true, true) && out.depth
                && out.sample_observed && out.frame.sequence == pass.frame.sequence,
            "depth continues during a static audit pause");
      Sample<uint32_t>(context, resources.inputs[1].Get(), 0, 0);
    }
    Check(!audit.Pairs() && audit.Skipped() == policy::kRejectAuditPairs, "pause a static scene");
    ++pass.graph.layout;
  } else {
    // Deliberately unrelated displacements. A rejected motion candidate
    // must not suppress this frame's independently identified depth.
    for (UINT i = 0; i < policy::kRejectAuditPairs + 3; ++i) {
      frame((i + 1) * 37);
      ++pass.frame.sequence;
      Check(!audit.Observe(context, pass, resources, &out, false, true)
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

int main() try {
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  Check(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_DEBUG,
                                    nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context)), "debug WARP");
  ComPtr<ID3D11InfoQueue> queue;
  Check(SUCCEEDED(device.As(&queue)), "debug queue");
  CheckOrientation(context.Get(), false);
  CheckOrientation(context.Get(), true);
  CheckReading(context.Get(), true);
  CheckReading(context.Get(), false);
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
  std::cout << "PASS scene-audit-dx11 dev=" << DEV << " warp=1 proven=1 sparse=1 uv=1 depth=1 gap=1 state=1\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
