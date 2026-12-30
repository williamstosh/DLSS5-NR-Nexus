/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "../bridge/dx10.hpp"

#include <dxgi1_4.h>

#include <array>
#include <cstdio>
#include <stdexcept>

namespace {
using Microsoft::WRL::ComPtr;
using renodx::addons::dlss5::bridge::Dx10Source;
namespace legacy = renodx::addons::dlss5::bridge::legacy;

void Check(bool ok, const char* message) {
  if (!ok) throw std::runtime_error(message);
}

void Require(HRESULT result, const char* message) {
  if (FAILED(result)) std::fprintf(stderr, "HRESULT %08lx ", result);
  Check(SUCCEEDED(result), message);
}

ComPtr<ID3D10Device> Warp(bool version1, bool modern) {
  ComPtr<IDXGIFactory4> factory;
  ComPtr<IDXGIAdapter> software;
  if (modern) {
    Require(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "DXGI 1.1 factory");
    Require(factory->EnumWarpAdapter(IID_PPV_ARGS(&software)), "WARP adapter");
  }
  // D3D10 requires HARDWARE when an adapter is explicit. Only WARP is requested.
  const auto type = modern ? D3D10_DRIVER_TYPE_HARDWARE : D3D10_DRIVER_TYPE_WARP;
  ComPtr<ID3D10Device> device;
  if (version1) {
    ComPtr<ID3D10Device1> extended;
    Require(D3D10CreateDevice1(software.Get(), type, nullptr, 0, D3D10_FEATURE_LEVEL_10_1,
                               D3D10_1_SDK_VERSION, &extended), "create WARP 10.1");
    device = extended;
  } else {
    Require(D3D10CreateDevice(software.Get(), type, nullptr, 0, D3D10_SDK_VERSION, &device), "create WARP 10");
  }
  return device;
}

ComPtr<ID3D10Texture2D> Make(ID3D10Device* device, DXGI_FORMAT format, UINT bind, uint32_t bits, bool array = false) {
  const D3D10_TEXTURE2D_DESC desc{
      .Width = 8, .Height = 4, .MipLevels = 1, .ArraySize = array ? 2u : 1u, .Format = format,
      .SampleDesc = {1, 0}, .Usage = D3D10_USAGE_DEFAULT, .BindFlags = bind};
  const bool wide = format == DXGI_FORMAT_R32G32_FLOAT || format == DXGI_FORMAT_R32G32_TYPELESS;
  const UINT pitch = wide ? 64u : 32u;
  std::array<uint32_t, 64> zero{}, data{};
  data.fill(bits);
  if (wide) {
    for (size_t i = 1; i < data.size(); i += 2) data[i] = bits ^ 0x80423100u;
  }
  const D3D10_SUBRESOURCE_DATA init[]{{array ? zero.data() : data.data(), pitch, 0}, {data.data(), pitch, 0}};
  ComPtr<ID3D10Texture2D> texture;
  Require(device->CreateTexture2D(&desc, init, &texture), "create input");
  return texture;
}

void Pixel(ID3D11DeviceContext* context, ID3D11Texture2D* texture, uint32_t expected, UINT slice = 0) {
  Check(texture != nullptr, "missing field");
  D3D11_TEXTURE2D_DESC desc{};
  texture->GetDesc(&desc);
  Check(slice < desc.ArraySize && desc.MipLevels == 1 && desc.Width == 8 && desc.Height == 4, "whole selected slice");
  desc.ArraySize = 1;
  desc.Usage = D3D11_USAGE_STAGING;
  desc.MiscFlags = desc.BindFlags = 0;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  if (desc.Format == DXGI_FORMAT_D24_UNORM_S8_UINT) desc.Format = DXGI_FORMAT_R24G8_TYPELESS;
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11Texture2D> readback;
  context->GetDevice(&device);
  Require(device->CreateTexture2D(&desc, nullptr, &readback), "create readback");
  context->CopySubresourceRegion(readback.Get(), 0, 0, 0, 0, texture, slice, nullptr);
  D3D11_MAPPED_SUBRESOURCE mapped{};
  Require(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped), "read submitted plane");
  const auto* pixel = static_cast<const uint32_t*>(mapped.pData);
  const auto bits = *pixel;
  const bool wide = desc.Format == DXGI_FORMAT_R32G32_FLOAT || desc.Format == DXGI_FORMAT_R32G32_TYPELESS;
  const bool preserve_y = !wide || pixel[1] == (expected ^ 0x80423100u);
  context->Unmap(readback.Get(), 0);
  Check(bits == expected && preserve_y, "source frame or subresource changed");
}

struct Sink {
  struct Ticket {
    uint64_t generation, sequence;
  };
  bool direct;
  uint64_t current = 0, received = 0;
  std::array<int64_t, 64> timestamps{};
  bool motion_only = false, all = false, depth_only = false;

  Ticket GetSceneTicket(int64_t qpc) const {
    Check(current && timestamps[static_cast<size_t>(current)] == qpc, "ticket must follow begin");
    return {44, current};
  }

  bool Submit11(ID3D11DeviceContext*, ID3D11Texture2D*, int64_t) {
    throw std::runtime_error("color submitted without a matching scene");
  }

  bool SubmitLegacy11(ID3D11DeviceContext* context, ID3D11Texture2D* color, int64_t qpc, const legacy::Relay11& planes) {
    const auto n = planes.sequence;
    const auto& fields = planes.fields;
    Check(planes.generation == 44 && n > received && n <= current && qpc == timestamps[static_cast<size_t>(n)], "stale metadata");
    Check(fields.reference == n - 1 && !planes.normalized_depth, "reference changed or raw D mislabeled");
    Check(fields.jitter_declared == (n % 3 == 2) && fields.jitter_mixed == (n % 3 == 0)
              && fields.reset == (n == 2), "phase or reset changed across the color slot");
    const auto index = static_cast<uint32_t>(n);
    Pixel(context, color, 0x01010100u + index);
    if (n % 3 == 1) {
      Check(!planes.alternate_motion && !planes.alternate_depth, "duplicate motion or stale alternate depth");
    } else {
      Check(fields.alternate_motion.key == n + 90 && fields.alternate_motion.y == 1
                && fields.alternate_motion.subresource == (direct ? 1u : 0u), "alternate M identity");
      Pixel(context, planes.alternate_motion, 0x38103d00u + index, fields.alternate_motion.subresource);
      Check(fields.alternate_depth.key == n + 91 && fields.alternate_depth.reversed_known
                && !fields.alternate_depth.reversed && !planes.alternate_normalized_depth, "alternate D convention");
      Pixel(context, planes.alternate_depth, 0x3e800000u + index);
    }
    if (n % 3 != 0) {
      Check(fields.motion.format == (n % 3 == 2 ? DXGI_FORMAT_R32G32_FLOAT : DXGI_FORMAT_R16G16_FLOAT)
                && fields.motion.key == n + 39
                && fields.motion.handle == reinterpret_cast<uintptr_t>(planes.motion)
                && !fields.motion.view && fields.motion.subresource == (direct && n % 3 == 2 ? 1u : 0u)
                && fields.motion.x == 2 && fields.motion.y == 1,
            "motion identity, typed interpretation or active rect changed");
      Pixel(context, planes.motion, 0x38003c00u + index, fields.motion.subresource);
    } else {
      Check(!planes.motion && !fields.motion, "foreign-device motion");
    }
    if (n % 3 == 1) {
      Check(!planes.depth && !fields.depth && !planes.before_ui && !fields.camera && !fields.jitter_known,
            "stale D, H or camera");
      motion_only = true;
    } else {
      Check(fields.depth.reversed_known && fields.depth.reversed && fields.camera.world_to_clip[15] == index
                && fields.jitter_known && fields.jitter[1] == -0.125f, "camera, depth direction or jitter");
      Pixel(context, planes.depth, 0x7f456700u + index);
      Pixel(context, planes.before_ui, 0x12345600u + index);
      if (n % 3 == 2) all = true;
      else depth_only = true;
    }
    received = n;
    return true;
  }
};

void Run(bool version1, Dx10Source::Policy policy, bool modern = false) {
  auto device = Warp(version1, modern);
  auto other = Warp(version1, modern);
  Dx10Source source(policy);
  constexpr D3D10_QUERY_DESC predicate_desc{.Query = D3D10_QUERY_OCCLUSION_PREDICATE};
  ComPtr<ID3D10Predicate> predicate;
  Require(device->CreatePredicate(&predicate_desc, &predicate), "predicate");
  predicate->Begin();
  predicate->End();
  const bool direct = policy == Dx10Source::Policy::AUTOMATIC;
  Sink sink{.direct = direct};
  for (uint32_t n = 1; n < sink.timestamps.size() && !(sink.motion_only && sink.all && sink.depth_only); ++n) {
    auto color = Make(device.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, D3D10_BIND_RENDER_TARGET, 0x01010100u + n);
    const auto storage = n % 3 == 2 ? DXGI_FORMAT_R32G32_TYPELESS : DXGI_FORMAT_R16G16_TYPELESS;
    auto motion = Make(n % 3 ? device.Get() : other.Get(), storage, D3D10_BIND_SHADER_RESOURCE,
                       0x38003c00u + n, n % 3 == 2);
    auto depth = Make(device.Get(), DXGI_FORMAT_D24_UNORM_S8_UINT, D3D10_BIND_DEPTH_STENCIL, 0x7f456700u + n, n % 3 == 2);
    auto layer = Make(device.Get(), DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, D3D10_BIND_SHADER_RESOURCE, 0x12345600u + n);
    legacy::Frame fields;
    fields.motion = {.handle = reinterpret_cast<uintptr_t>(motion.Get()), .key = n + 39, .width = 5, .height = 3,
                     .format = n % 3 == 2 ? DXGI_FORMAT_R32G32_FLOAT : DXGI_FORMAT_R16G16_FLOAT,
                     .subresource = n % 3 == 2 ? 1u : 0u, .view = 77, .x = 2, .y = 1};
    fields.reference = n - 1;
    fields.jitter_declared = n % 3 == 2;
    fields.jitter_mixed = n % 3 == 0;
    fields.reset = n == 2;
    ComPtr<ID3D10Texture2D> alternate_motion, alternate_depth;
    if (n % 3 == 1) {
      fields.alternate_motion = fields.motion;
    } else {
      alternate_motion = Make(device.Get(), DXGI_FORMAT_R16G16_FLOAT, D3D10_BIND_SHADER_RESOURCE,
                              0x38103d00u + n, true);
      alternate_depth = Make(device.Get(), DXGI_FORMAT_R32_FLOAT, D3D10_BIND_SHADER_RESOURCE, 0x3e800000u + n);
      fields.alternate_motion = {.handle = reinterpret_cast<uintptr_t>(alternate_motion.Get()), .key = n + 90,
                                 .width = 8, .height = 3, .format = DXGI_FORMAT_R16G16_FLOAT, .subresource = 1, .y = 1};
      fields.alternate_depth = {.handle = reinterpret_cast<uintptr_t>(alternate_depth.Get()), .key = n + 91,
                                .width = 8, .height = 4, .format = DXGI_FORMAT_R32_FLOAT, .reversed_known = true};
      fields.depth = {.handle = reinterpret_cast<uintptr_t>(depth.Get()), .key = 83, .width = 8, .height = 4,
                      .format = DXGI_FORMAT_D24_UNORM_S8_UINT, .subresource = n % 3 == 2 ? 1u : 0u,
                      .reversed = true, .reversed_known = true};
      fields.before_ui = {.handle = reinterpret_cast<uintptr_t>(layer.Get()), .key = 85, .width = 8, .height = 4,
                          .format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB};
      fields.camera.world_to_clip[15] = n;
      fields.jitter_known = true;
      fields.jitter = {0.25f, -0.125f};
    }
    device->SetPredication(predicate.Get(), TRUE);
    const bool sent = source.Present(
        color.Get(), &sink,
        [&](Dx10Source::Route, int64_t qpc) {
          sink.current = n;
          sink.timestamps[n] = qpc;
        },
        [&](ID3D11DeviceContext* context, ID3D11Texture2D* image, const legacy::Relay11& ready) {
          Check(direct && n == ready.sequence, "direct frame identity");
          return sink.SubmitLegacy11(context, image, sink.timestamps[n], ready);
        }, fields);
    ComPtr<ID3D10Predicate> actual;
    BOOL expected = FALSE;
    device->GetPredication(&actual, &expected);
    Check(actual.Get() == predicate.Get() && expected, "D3D10 predicate not restored");
    device->SetPredication(nullptr, FALSE);
    const auto stats = source.Stats();
    if (stats.route == Dx10Source::Route::NONE) Require(stats.last_result, "no supported color route");
    const auto route = direct ? Dx10Source::Route::CONTEXT
                       : modern ? Dx10Source::Route::KEYED_MUTEX : Dx10Source::Route::EVENT_QUERY;
    Check(stats.route == route, "wrong D3D10 route");
    if (direct) Check(sent, "direct source must submit immediately");
    if (!sent) Sleep(1);
  }
  Check(sink.motion_only && sink.all && sink.depth_only, "no completed scene for one or more input combinations");
  std::printf("PASS D3D10%s WARP route=%u independent M/D, raw bits, HUD-less and source-frame camera\n",
              version1 ? ".1" : "", static_cast<unsigned>(source.Stats().route));
  source.Reset();
}
}  // namespace

int main() {
  try {
    for (bool version1 : {false, true}) Run(version1, Dx10Source::Policy::AUTOMATIC);
    for (bool version1 : {false, true}) Run(version1, Dx10Source::Policy::RELAY);
    for (bool version1 : {false, true}) Run(version1, Dx10Source::Policy::RELAY, true);
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "FAIL %s\n", error.what());
    return 1;
  }
}
