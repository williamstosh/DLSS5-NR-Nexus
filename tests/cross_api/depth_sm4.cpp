/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "../../bridge/scene_legacy_motion.hpp"
#include "../../bridge/depth_sm4.hpp"
#include "../../bridge/dx10.hpp"

#include <d3d11sdklayers.h>
#include <d3d12sdklayers.h>
#include <DirectXPackedVector.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "../d3d12_test_gpu.hpp"

namespace {
using d3d12_test::Check;
using DirectX::PackedVector::XMConvertFloatToHalf;
using DirectX::PackedVector::XMConvertHalfToFloat;
using Microsoft::WRL::ComPtr;
using renodx::addons::dlss5::bridge::DepthSm4;
using renodx::addons::dlss5::bridge::Dx10Source;
using renodx::addons::dlss5::bridge::SLOT_COUNT;
namespace sm4 = renodx::addons::dlss5::bridge::sm4;

constexpr UINT WIDTH = 13, HEIGHT = 9;
constexpr float TINY = 1.f / 16384;
constexpr std::array PATTERN{0.f, 1.f, TINY, 1.f - TINY, .125f, .25f, .5f, .75f, .875f, .98f};

struct Range {
  float low = 0.f, high = 1.f;
  float Expected(float z, bool reversed) const {
    const float relative = z - (reversed ? low : high);
    return std::clamp(relative * ((reversed ? 1.f : -1.f) / (high - low)), 0.f, 1.f);
  }
};

// Specialize every sample with a different D24 value. Rotate the nearest
// sample so neither the first/last sample nor a box average can pass.
float SampleDepth(UINT index, UINT count, UINT phase, bool reversed) {
  const auto rank = (index + count - phase) % count;
  const float depth = .25f + static_cast<float>(rank) / 16.f;
  return reversed ? 1.f - depth : depth;
}

void Require(HRESULT hr, const char* name) {
  if (SUCCEEDED(hr)) return;
  std::cerr << name << " hr=0x" << std::hex << static_cast<UINT>(hr) << std::dec << '\n';
  throw std::runtime_error(name);
}

void ShaderModel(const auto& bytes, UINT stage, UINT minor = 0) {
  const auto word = [&](size_t offset) {
    Check(offset + sizeof(UINT) <= bytes.size(), "invalid DXBC offset");
    UINT value;
    std::memcpy(&value, bytes.data() + offset, sizeof(value));
    return value;
  };
  Check(word(0) == 0x43425844 && word(24) == bytes.size(), "DXBC container");
  for (UINT i = 0; i < word(28); ++i) {
    const size_t offset = word(32 + i * 4);
    if (word(offset) != 0x52444853) continue;  // SHDR
    Check(word(offset + 8) == (stage << 16 | 0x40 | minor), "wrong shader model or stage");
    return;
  }
  throw std::runtime_error("missing shader code");
}

void Capabilities() {
  struct Device {
    D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_0;
    UINT calls = 0, formats = 0, qualities = 0;
    UINT support = 0, levels = 0;
    HRESULT result = S_OK;
    D3D_FEATURE_LEVEL GetFeatureLevel() { ++calls; return level; }
    HRESULT CheckFormatSupport(DXGI_FORMAT format, UINT* value) {
      ++formats;
      *value = support;
      return format == DXGI_FORMAT_R24_UNORM_X8_TYPELESS ? S_OK : E_INVALIDARG;
    }
    HRESULT CheckMultisampleQualityLevels(DXGI_FORMAT format, UINT samples, UINT* value) {
      ++qualities;
      *value = levels;
      return format == DXGI_FORMAT_D24_UNORM_S8_UINT && samples > 1 ? result : E_INVALIDARG;
    }
  } device;
  sm4::SampleSupport cache;
  const auto probe = [&](UINT count) { return cache.Check(&device, count); };
  Check(probe(4) == DXGI_ERROR_UNSUPPORTED && probe(4) == DXGI_ERROR_UNSUPPORTED
            && device.calls == 1 && !device.formats && !device.qualities && probe(1) == S_OK,
        "FL10_0 rejects MSAA before export, preserves single sample");
  cache = {};
  device = {.level = D3D_FEATURE_LEVEL_10_1};
  Check(probe(4) == DXGI_ERROR_UNSUPPORTED && probe(4) == DXGI_ERROR_UNSUPPORTED
            && device.formats == 1 && !device.qualities && probe(1) == S_OK, "missing multisample loads");
  cache = {};
  device = {.level = D3D_FEATURE_LEVEL_10_1, .support = D3D11_FORMAT_SUPPORT_MULTISAMPLE_LOAD};
  Check(probe(8) == DXGI_ERROR_UNSUPPORTED && probe(8) == DXGI_ERROR_UNSUPPORTED
            && device.qualities == 1, "zero quality levels");
  device.levels = 1;
  device.result = E_OUTOFMEMORY;
  Check(probe(4) == E_OUTOFMEMORY, "transient failure propagated");
  device.result = S_OK;
  Check(probe(4) == S_OK && probe(4) == S_OK && probe(2) == S_OK && probe(8) == DXGI_ERROR_UNSUPPORTED
            && device.qualities == 4, "per-count capability cache and transient retry");
  Check(probe(0) == DXGI_ERROR_UNSUPPORTED && probe(3) == DXGI_ERROR_UNSUPPORTED
            && probe(16) == DXGI_ERROR_UNSUPPORTED && device.qualities == 4, "invalid counts cannot alias cache bits");

  sm4::PrivateIdle idle;
  Check(!idle.Expired(0) && !idle.Expired(999), "brief direct input keeps private storage");
  idle = {};  // Intervening private copy.
  Check(!idle.Expired(999) && !idle.Expired(1998) && idle.Expired(1999), "sustained direct input retires storage");
}

void Cpu() {
  Capabilities();
  ShaderModel(__bridge_depth_sm4_vs, 1);
  ShaderModel(__bridge_depth_sm4_ps, 0);
  ShaderModel(__bridge_motion_sm4_ps, 0);
  ShaderModel(__bridge_depth_sm4_ms, 0, 1);
  HANDLE handle = nullptr;
  ComPtr<ID3D11Texture2D> texture;
  DepthSm4 converter;
  Check(DepthSm4::CreateOutput(nullptr, WIDTH, HEIGHT, DXGI_FORMAT_R16_FLOAT, &texture, &handle) == E_POINTER
            && !texture && !handle && converter.CheckSamples(nullptr, 4) == E_POINTER
            && converter.Record(nullptr, nullptr, false, nullptr) == E_POINTER, "null inputs");
  converter.Reset();
  const Range partial{.125f, .875f};
  Check(partial.Expected(0, false) == 1 && partial.Expected(1, false) == 0
            && partial.Expected(0, true) == 0 && partial.Expected(1, true) == 1
            && partial.Expected(.5f, true) == .5f && Range{}.Expected(1 - TINY, false) == TINY,
        "depth reference and far-plane sentinel");
  for (UINT count : {2u, 4u, 8u}) {
    for (UINT phase = 0; phase < count; ++phase) {
      for (bool reversed : {false, true}) {
        float best = 0, average = 0;
        for (UINT i = 0; i < count; ++i) {
          const float z = Range{}.Expected(SampleDepth(i, count, phase, reversed), reversed);
          best = std::max(best, z);
          average += z / static_cast<float>(count);
          Check((z == .75f) == (i == phase), "nearest sample must rotate");
        }
        Check(best == .75f && average < best, "multisample reference");
      }
    }
  }
  std::cout << "CPU arch=" << sizeof(void*) * 8
            << " VS/PS 4.0, MS PS 4.1, null inputs, reset, range, capability cache, private idle passed\n";
}

struct Source {
  DXGI_FORMAT storage, dsv;
  UINT stride;
  bool direct = false, snapshot = false;
};
constexpr Source SOURCES[]{
    {DXGI_FORMAT_D24_UNORM_S8_UINT, DXGI_FORMAT_D24_UNORM_S8_UINT, 4},
    {DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_D24_UNORM_S8_UINT, 4},
    {DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_D24_UNORM_S8_UINT, 4, true},
    {DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_D24_UNORM_S8_UINT, 4, false, true},
    {DXGI_FORMAT_D16_UNORM, DXGI_FORMAT_D16_UNORM, 2},
    {DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_D32_FLOAT, 4},
    {DXGI_FORMAT_D32_FLOAT_S8X24_UINT, DXGI_FORMAT_D32_FLOAT_S8X24_UINT, 8}};

struct Image {
  ComPtr<ID3D10Texture2D> texture;
  ComPtr<ID3D10DepthStencilView> dsv;
  std::array<float, WIDTH * HEIGHT> values{};

  Image(ID3D10Device* game, UINT samples, bool direct) {
    const D3D10_TEXTURE2D_DESC desc{
        .Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = 1,
        .Format = direct ? DXGI_FORMAT_R24G8_TYPELESS : DXGI_FORMAT_D24_UNORM_S8_UINT,
        .SampleDesc = {samples, 0}, .Usage = D3D10_USAGE_DEFAULT,
        .BindFlags = D3D10_BIND_DEPTH_STENCIL | (direct ? D3D10_BIND_SHADER_RESOURCE : 0u)};
    Require(game->CreateTexture2D(&desc, nullptr, &texture), "multisample D24 texture");
    const D3D10_DEPTH_STENCIL_VIEW_DESC view{
        .Format = DXGI_FORMAT_D24_UNORM_S8_UINT, .ViewDimension = D3D10_DSV_DIMENSION_TEXTURE2DMS};
    Require(game->CreateDepthStencilView(texture.Get(), &view, &dsv), "multisample DSV");
  }

  Image(ID3D10Device* game, Source source, UINT phase) {
    std::array<uint8_t, WIDTH * HEIGHT * 8> data{};
    for (size_t i = 0; i < values.size(); ++i) {
      const float z = PATTERN[(i + phase) % PATTERN.size()];
      auto* pixel = data.data() + i * source.stride;
      if (source.dsv == DXGI_FORMAT_D24_UNORM_S8_UINT || source.dsv == DXGI_FORMAT_D16_UNORM) {
        const UINT maximum = source.stride == 2 ? 0xffff : 0xffffff;
        UINT code = static_cast<UINT>(std::lround(static_cast<double>(z) * maximum));
        values[i] = static_cast<float>(code) / static_cast<float>(maximum);
        code |= 0xa5000000u;
        std::memcpy(pixel, &code, source.stride);
      } else {
        values[i] = z;
        std::memcpy(pixel, &z, sizeof(z));
        if (source.stride == 8) pixel[4] = 0xa5;
      }
    }
    const D3D10_TEXTURE2D_DESC desc{
        .Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = 1, .Format = source.storage,
        .SampleDesc = {1, 0}, .Usage = D3D10_USAGE_DEFAULT,
        .BindFlags = D3D10_BIND_DEPTH_STENCIL | (source.direct ? D3D10_BIND_SHADER_RESOURCE : 0u)};
    const D3D10_SUBRESOURCE_DATA initial{data.data(), WIDTH * source.stride, 0};
    Require(game->CreateTexture2D(&desc, &initial, &texture), "D3D10 depth");
    const D3D10_DEPTH_STENCIL_VIEW_DESC view{.Format = source.dsv, .ViewDimension = D3D10_DSV_DIMENSION_TEXTURE2D};
    Require(game->CreateDepthStencilView(texture.Get(), &view, &dsv), "D3D10 DSV");
  }

  void CheckPixels(const std::vector<uint8_t>& bytes, bool half, bool reversed, Range range) const {
    const UINT stride = half ? 2 : 4;
    Check(bytes.size() == stride * values.size(), "output size");
    for (size_t i = 0; i < values.size(); ++i) {
      const float reference = range.Expected(values[i], reversed);
      float actual, tolerance = 2e-7f;
      if (half) {
        uint16_t code;
        std::memcpy(&code, bytes.data() + i * stride, sizeof(code));
        actual = XMConvertHalfToFloat(code);
        const auto nearest = XMConvertFloatToHalf(reference);
        tolerance += XMConvertHalfToFloat(static_cast<uint16_t>(nearest + 1)) - XMConvertHalfToFloat(nearest);
      } else {
        std::memcpy(&actual, bytes.data() + i * stride, sizeof(actual));
      }
      if (!(actual >= 0 && actual <= 1 && std::abs(actual - reference) <= tolerance)) {
        std::cerr << "pixel=" << i << " z=" << values[i] << " expected=" << reference << " got=" << actual << '\n';
        throw std::runtime_error("near-one pixel mismatch");
      }
    }
  }
};

struct Plane {
  ComPtr<ID3D11Texture2D> texture;
  ComPtr<ID3D12Resource> opened;
  d3d12_test::TextureTransfer transfer;
};

// Drive the same isolated context as the real sink. Read back only on the
// second device after it has waited on the producer's shared ready fence.
struct Sink {
  d3d12_test::Gpu& gpu;
  ComPtr<ID3D11Fence> ready;
  ComPtr<ID3D12Fence> fence;
  ComPtr<ID3D11Texture2D> source;
  std::array<Plane, SLOT_COUNT> planes{};
  DepthSm4 converter;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  bool reversed = false, snapshot = false;
  Range range;
  UINT serial = 0;

  bool Submit11(ID3D11DeviceContext* context, ID3D11Texture2D*, int64_t) {
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    ComPtr<ID3D11DeviceContext4> commands;
    Require(context->QueryInterface(IID_PPV_ARGS(&commands)), "D3D11 context4");
    if (!serial) {
      const auto expected = device->GetFeatureLevel() < D3D_FEATURE_LEVEL_10_1 ? DXGI_ERROR_UNSUPPORTED : S_OK;
      Check(converter.CheckSamples(device.Get(), 4) == expected, "D24 capability before first export");
    }
    D3D11_TEXTURE2D_DESC source_desc{};
    source->GetDesc(&source_desc);
    Require(converter.CheckSamples(device.Get(), source_desc.SampleDesc.Count), "source capability before export");
    HANDLE handle = nullptr;
    if (!ready) {
      ComPtr<ID3D11Device5> device5;
      Require(device.As(&device5), "D3D11 device5");
      Require(device5->CreateFence(0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(&ready)), "producer fence");
      Require(ready->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &handle), "share fence");
      const auto hr = gpu.device->OpenSharedHandle(handle, IID_PPV_ARGS(&fence));
      CloseHandle(handle);
      Require(hr, "open shared fence");
    }
    auto& plane = planes[serial % SLOT_COUNT];
    if (!plane.texture) {
      Require(DepthSm4::CreateOutput(device.Get(), WIDTH, HEIGHT, format, &plane.texture, &handle), "SM4 output");
      const auto hr = gpu.device->OpenSharedHandle(handle, IID_PPV_ARGS(&plane.opened));
      CloseHandle(handle);
      Require(hr, "D3D12 depth import");
      const auto desc = plane.opened->GetDesc();
      Check(desc.Format == format && desc.Width == WIDTH && desc.Height == HEIGHT
                && !(desc.Flags & (D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE | D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)),
            "D3D12 format or SRV flags");
      plane.transfer = gpu.CreateTextureTransfer(plane.opened.Get());
    }
    const auto record = [&](bool captured, Range interval) {
      return converter.Record(context, source.Get(), reversed, plane.texture.Get(), captured, interval.low, interval.high);
    };
    if (!serial) {
      Check(record(true, {}) == E_INVALIDARG && record(false, {.3f, .3f}) == E_INVALIDARG
                && record(false, {0, std::numeric_limits<float>::quiet_NaN()}) == E_INVALIDARG
                && record(false, {0, std::numeric_limits<float>::denorm_min()}) == E_INVALIDARG,
            "reject non-SRV snapshot and invalid viewport");
    }
    Require(record(snapshot, range), "SM4 depth draw");
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11Buffer> cb;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11VertexShader> vs;
    context->PSGetShaderResources(0, 1, &srv);
    context->OMGetRenderTargets(1, &rtv, nullptr);
    context->PSGetConstantBuffers(0, 1, &cb);
    context->PSGetShader(&ps, nullptr, nullptr);
    context->VSGetShader(&vs, nullptr, nullptr);
    Check(!rtv && !srv && !cb && !ps && !vs, "isolated context still holds bindings");
    Require(commands->Signal(ready.Get(), ++serial), "signal producer fence");
    context->Flush();
    return true;
  }

  std::vector<uint8_t> Read(Plane& plane) {
    Require(gpu.queue->Wait(fence.Get(), serial), "D3D12 fence wait");
    gpu.Transition(plane.opened.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu.RecordTextureReadback(plane.opened.Get(), plane.transfer);
    gpu.Transition(plane.opened.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    gpu.Submit();
    Check(fence->GetCompletedValue() == serial, "fence completion");
    return gpu.ReadTexture(plane.transfer);
  }

  void Verify(const Image& image) {
    image.CheckPixels(Read(planes[(serial - 1) % SLOT_COUNT]), format == DXGI_FORMAT_R16_FLOAT, reversed, range);
  }
};

template <typename Queue, typename Message>
void CheckDebug(Queue* info, Message) {
  for (UINT64 i = 0; i < info->GetNumStoredMessages(); ++i) {
    SIZE_T size = 0;
    Require(info->GetMessage(i, nullptr, &size), "debug message size");
    std::vector<uint8_t> bytes(size);
    auto* entry = reinterpret_cast<Message*>(bytes.data());
    Require(info->GetMessage(i, entry, &size), "debug message");
    if (entry->Severity <= 1) throw std::runtime_error(entry->pDescription);
  }
}

void Multisample(ID3D10Device* game, ID3D10Texture2D* color, Dx10Source& bridge, Sink& sink) {
  ComPtr<ID3D10VertexShader> vertex;
  Require(game->CreateVertexShader(__bridge_depth_sm4_vs.data(), __bridge_depth_sm4_vs.size(), &vertex), "MSAA VS");
  ComPtr<ID3D10RasterizerState> raster;
  const D3D10_RASTERIZER_DESC raster_desc{
      .FillMode = D3D10_FILL_SOLID, .CullMode = D3D10_CULL_NONE, .DepthClipEnable = TRUE, .MultisampleEnable = TRUE};
  Require(game->CreateRasterizerState(&raster_desc, &raster), "MSAA rasterizer");
  D3D10_DEPTH_STENCIL_DESC desc{};
  desc.DepthEnable = TRUE;
  desc.DepthWriteMask = D3D10_DEPTH_WRITE_MASK_ALL;
  desc.DepthFunc = D3D10_COMPARISON_ALWAYS;
  desc.FrontFace = desc.BackFace = {D3D10_STENCIL_OP_KEEP, D3D10_STENCIL_OP_KEEP, D3D10_STENCIL_OP_KEEP,
                                    D3D10_COMPARISON_ALWAYS};
  ComPtr<ID3D10DepthStencilState> state;
  Require(game->CreateDepthStencilState(&desc, &state), "MSAA depth state");
  game->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  game->VSSetShader(vertex.Get());
  game->RSSetState(raster.Get());
  game->OMSetDepthStencilState(state.Get(), 0);
  for (UINT count : {4u, 2u, 8u}) {
    UINT levels = 0;
    Require(game->CheckMultisampleQualityLevels(DXGI_FORMAT_D24_UNORM_S8_UINT, count, &levels), "D24 quality levels");
    if (!levels) {
      Check(count != 4, "required D24 4x not supported");
      std::cout << "MSAA=" << count << " unavailable on adapter\n";
      continue;
    }
    for (UINT mode = 0; mode < 3; ++mode) {
      const bool direct = mode == 0;
      Image image(game, count, direct);
      ComPtr<ID3D10Texture2D> snapshot;
      if (mode == 2) {
        D3D10_TEXTURE2D_DESC copy{};
        image.texture->GetDesc(&copy);
        copy.Format = DXGI_FORMAT_R24G8_TYPELESS;
        copy.BindFlags |= D3D10_BIND_SHADER_RESOURCE;
        Require(game->CreateTexture2D(&copy, nullptr, &snapshot), "MSAA snapshot");
      }
      sink.snapshot = snapshot != nullptr;
      sink.source.Reset();
      Require((snapshot ? snapshot : image.texture).As(&sink.source), "MSAA D3D11 interface");
      game->OMSetRenderTargets(0, nullptr, image.dsv.Get());
      const UINT start = sink.serial;
      for (const bool reversed : {false, true}) {
        sink.reversed = reversed;
        for (UINT phase = 0; phase < count; ++phase) {
          sink.range = phase % 2 ? Range{.125f, .875f} : Range{};
          game->ClearDepthStencilView(image.dsv.Get(), D3D10_CLEAR_DEPTH, reversed ? 0.f : 1.f, 0);
          for (UINT i = 0; i < count; ++i) {
            // Leave the other samples at the far clear value for one edge case.
            if (phase == count - 1 && i != phase) continue;
            const auto z = SampleDepth(i, count, phase, reversed);
            const D3D10_VIEWPORT viewport{0, 0, WIDTH, HEIGHT, z, 1};
            game->RSSetViewports(1, &viewport);
            game->OMSetBlendState(nullptr, nullptr, 1u << i);
            game->Draw(3, 0);
          }
          if (snapshot) {
            game->CopyResource(snapshot.Get(), image.texture.Get());
            game->ClearDepthStencilView(image.dsv.Get(), D3D10_CLEAR_DEPTH, .5f, 0);
          }
          Check(bridge.Present(color, &sink), "MSAA submit");
          ComPtr<ID3D10DepthStencilView> restored;
          ComPtr<ID3D10VertexShader> vs;
          ComPtr<ID3D10RasterizerState> rs;
          ComPtr<ID3D10BlendState> blend;
          UINT mask = 0;
          float factors[4]{};
          game->OMGetRenderTargets(0, nullptr, &restored);
          game->VSGetShader(&vs);
          game->RSGetState(&rs);
          game->OMGetBlendState(&blend, factors, &mask);
          Check(restored.Get() == image.dsv.Get() && vs.Get() == vertex.Get() && rs.Get() == raster.Get()
                    && !blend && mask == (1u << (count - 1)), "MSAA game state changed");
          image.values.fill(SampleDepth(phase, count, phase, reversed));
          sink.Verify(image);
        }
      }
      std::cout << "MSAA=" << count << " output=" << sink.format
                << " source=" << (snapshot ? "before_clear" : direct ? "direct" : "private")
                << " frames=" << sink.serial - start << " nearest, reversed, sample mask, state passed\n";
    }
  }
  game->ClearState();
}

// Use the game's emulated FL10.x device and the normal isolated state.
// Read on the carrier only after the existing cross-API completion point.
void Motion(ID3D10Device* game, ID3D10Texture2D* color, Dx10Source& bridge, Sink& sink) {
  namespace legacy = renodx::addons::dlss5::bridge::legacy;
  legacy::MotionCopy11 convert;
  Plane output;
  constexpr UINT W = WIDTH + 4, H = HEIGHT + 3;
  std::array<std::array<float, 2>, W * H> vectors;
  for (UINT i = 0; i < vectors.size(); ++i) {
    vectors[i] = {static_cast<float>(i) / 16.f - 3.f, -static_cast<float>(i + 1) / 128.f};
  }
  for (UINT mode = 0; mode < 3; ++mode) {
    const bool array = mode == 1;
    const UINT levels = array ? 2u : 1u;
    const D3D10_TEXTURE2D_DESC desc{.Width = W * levels, .Height = H * levels, .MipLevels = levels, .ArraySize = levels,
        .Format = array ? DXGI_FORMAT_R32G32_TYPELESS : DXGI_FORMAT_R32G32_FLOAT, .SampleDesc = {1, 0},
        .BindFlags = static_cast<UINT>(mode == 2 ? D3D10_BIND_RENDER_TARGET : D3D10_BIND_SHADER_RESOURCE)};
    ComPtr<ID3D10Texture2D> input;
    ComPtr<ID3D11Texture2D> texture;
    Require(game->CreateTexture2D(&desc, nullptr, &input), "motion source");
    Require(input.As(&texture), "motion texture");
    const legacy::Image image{.width = WIDTH - 1, .height = HEIGHT - 2, .format = DXGI_FORMAT_R32G32_FLOAT,
                              .subresource = array ? 3u : 0u, .x = 3u - mode, .y = mode + 1u};
    game->UpdateSubresource(input.Get(), image.subresource, nullptr, vectors.data(), W * sizeof(vectors[0]), 0);
    const auto draw = [&](ID3D11DeviceContext* context, ID3D11Texture2D*) {
      ComPtr<ID3D11Device> device;
      context->GetDevice(&device);
      if (!output.texture) {
        const D3D11_TEXTURE2D_DESC target{.Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = 1,
            .Format = DXGI_FORMAT_R16G16_FLOAT, .SampleDesc = {1, 0},
            .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET,
            .MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED};
        Require(device->CreateTexture2D(&target, nullptr, &output.texture), "shared motion target");
        ComPtr<IDXGIResource1> resource;
        HANDLE handle = nullptr;
        Require(output.texture.As(&resource), "motion handle interface");
        Require(resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
                                             nullptr, &handle), "share motion");
        const auto hr = sink.gpu.device->OpenSharedHandle(handle, IID_PPV_ARGS(&output.opened));
        CloseHandle(handle);
        Require(hr, "D3D12 motion import");
        output.transfer = sink.gpu.CreateTextureTransfer(output.opened.Get());
      }
      ComPtr<ID3D11RenderTargetView> rtv;
      Require(device->CreateRenderTargetView(output.texture.Get(), nullptr, &rtv), "motion RTV");
      const float sentinel[]{-32.f, 2.f, 0.f, 0.f};
      context->ClearRenderTargetView(rtv.Get(), sentinel);
      Check(convert.Record(context, texture.Get(), image, output.texture.Get()), "motion draw");
      ComPtr<ID3D11DeviceContext4> commands;
      Require(context->QueryInterface(IID_PPV_ARGS(&commands)), "motion context");
      Require(commands->Signal(sink.ready.Get(), ++sink.serial), "signal motion");
      context->Flush();
      return true;
    };
    Check(bridge.Present(color, &sink, nullptr, draw), "motion submit");
    const auto bytes = sink.Read(output);
    for (UINT y = 0; y < HEIGHT; ++y) {
      for (UINT x = 0; x < WIDTH; ++x) {
        const auto expected = x < image.width && y < image.height
            ? vectors[(y + image.y) * W + image.x + x] : std::array{-32.f, 2.f};
        std::array<uint16_t, 2> value;
        std::memcpy(value.data(), bytes.data() + (y * WIDTH + x) * sizeof(value), sizeof(value));
        Check(XMConvertHalfToFloat(value[0]) == expected[0] && XMConvertHalfToFloat(value[1]) == expected[1],
              "raw motion sign, scale, subresource or active bounds changed");
      }
    }
  }
  std::cout << "RG32F to shared RG16F typed, array mip, render-only, offsets and signed values passed\n";
}


void Exercise(d3d12_test::Gpu& gpu, bool hardware, bool ten_one, bool debug) {
  ComPtr<IDXGIAdapter> adapter;
  const auto luid = gpu.device->GetAdapterLuid();
  if (hardware) Require(gpu.factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter)), "DXGI adapter");
  ComPtr<ID3D10Device> game;
  const auto driver = hardware ? D3D10_DRIVER_TYPE_HARDWARE : D3D10_DRIVER_TYPE_WARP;
  const UINT flags = debug ? D3D10_CREATE_DEVICE_DEBUG : 0;
  if (ten_one) {
    ComPtr<ID3D10Device1> device;
    Require(D3D10CreateDevice1(adapter.Get(), driver, nullptr, flags, D3D10_FEATURE_LEVEL_10_1,
                               D3D10_1_SDK_VERSION, &device), "D3D10.1 device");
    game = device;
  } else {
    Require(D3D10CreateDevice(adapter.Get(), driver, nullptr, flags, D3D10_SDK_VERSION, &game), "D3D10 device");
  }
  ComPtr<ID3D11Device> native;
  Require(game.As(&native), "native D3D11 interface");
  Check(native->GetFeatureLevel() == (ten_one ? D3D_FEATURE_LEVEL_10_1 : D3D_FEATURE_LEVEL_10_0),
        "incorrect source feature level");
  const D3D10_TEXTURE2D_DESC desc{
      .Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = 1, .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
      .SampleDesc = {1, 0}, .Usage = D3D10_USAGE_DEFAULT, .BindFlags = D3D10_BIND_RENDER_TARGET};
  ComPtr<ID3D10Texture2D> color, previous;
  ComPtr<ID3D10RenderTargetView> target;
  Require(game->CreateTexture2D(&desc, nullptr, &color), "game color");
  Require(game->CreateRenderTargetView(color.Get(), nullptr, &target), "game RTV");
  const D3D10_VIEWPORT viewport{1, 2, WIDTH - 2, HEIGHT - 3, .2f, .8f};
  game->RSSetViewports(1, &viewport);
  Dx10Source bridge;
  Sink sink{gpu};
  for (auto format : {DXGI_FORMAT_R16_FLOAT, DXGI_FORMAT_R32_FLOAT}) {
    game->RSSetViewports(1, &viewport);
    sink.format = format;
    sink.planes = {};
    for (const auto source : SOURCES) {
      for (UINT phase = 0; phase < 4; ++phase) {
        Image image(game.Get(), source, sink.serial);
        game->OMSetRenderTargets(1, target.GetAddressOf(), image.dsv.Get());
        if (source.snapshot) {
          if (!previous) {
            auto copy = desc;
            copy.Format = DXGI_FORMAT_R24G8_TYPELESS;
            copy.BindFlags = D3D10_BIND_SHADER_RESOURCE;
            Require(game->CreateTexture2D(&copy, nullptr, &previous), "pre-clear image");
          }
          game->CopyResource(previous.Get(), image.texture.Get());
          game->ClearDepthStencilView(image.dsv.Get(), D3D10_CLEAR_DEPTH, .5f, 0);
        }
        sink.source.Reset();
        Require((source.snapshot ? previous : image.texture).As(&sink.source), "native depth interface");
        sink.snapshot = source.snapshot;
        sink.reversed = (phase & 1) != 0;
        sink.range = phase < 2 ? Range{} : Range{.125f, .875f};
        Check(bridge.Present(color.Get(), &sink), "submit");
        const auto route = bridge.Stats();
        Check(route.route == Dx10Source::Route::CONTEXT && route.adapter_luid.LowPart == luid.LowPart
                  && route.adapter_luid.HighPart == luid.HighPart, "same adapter isolated context");
        ComPtr<ID3D10DepthStencilView> dsv;
        ComPtr<ID3D10RenderTargetView> rtv;
        game->OMGetRenderTargets(1, &rtv, &dsv);
        D3D10_VIEWPORT restored{};
        UINT count = 1;
        game->RSGetViewports(&count, &restored);
        Check(dsv.Get() == image.dsv.Get() && rtv.Get() == target.Get() && count == 1
                  && !std::memcmp(&restored, &viewport, sizeof(restored)), "game state changed");
        sink.Verify(image);
      }
    }
    std::cout << "FL=" << (ten_one ? "10_1" : "10_0") << " output=" << format
              << " frames=" << sink.serial << " typed, direct, pre-clear, ranges, state passed\n";
    if (ten_one) Multisample(game.Get(), color.Get(), bridge, sink);
  }
  Motion(game.Get(), color.Get(), bridge, sink);
  game->ClearState();
  if (debug) {
    ComPtr<ID3D11InfoQueue> info11;
    ComPtr<ID3D12InfoQueue> info12;
    Require(native.As(&info11), "D3D11 debug queue");
    Require(gpu.device.As(&info12), "D3D12 debug queue");
    CheckDebug(info11.Get(), D3D11_MESSAGE{});
    CheckDebug(info12.Get(), D3D12_MESSAGE{});
  }
}
}  // namespace

int main(int argc, char** argv) try {
  Check(argc == 4, "expected mode, vendor ID and debug flag");
  Cpu();
  const std::string_view mode(argv[1]);
  if (mode == "CPU") return 0;
  Check(mode == "NATIVE_GPU" || mode == "WARP", "invalid test mode");
  const bool debug = std::string_view(argv[3]) == "1";
  if (debug) {
    ComPtr<ID3D12Debug> layer;
    Require(D3D12GetDebugInterface(IID_PPV_ARGS(&layer)), "D3D12 debug layer");
    layer->EnableDebugLayer();
  }
  d3d12_test::Gpu gpu(mode == "NATIVE_GPU", WIDTH, HEIGHT, &D3D12CreateDevice,
                      D3D12_COMMAND_LIST_TYPE_DIRECT, static_cast<UINT>(std::stoul(argv[2])));
  for (const bool ten_one : {false, true}) Exercise(gpu, mode == "NATIVE_GPU", ten_one, debug);
  std::cout << mode << " arch=" << sizeof(void*) * 8 << " debug=" << debug << " passed\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << "SM4 depth test failed: " << error.what() << '\n';
  return 1;
}
