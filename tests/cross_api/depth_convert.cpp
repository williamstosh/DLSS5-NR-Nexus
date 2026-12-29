/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "../../bridge/depth_send_dx11.hpp"
#include "../../bridge/depth_send_dx12.hpp"

#include <d3d11sdklayers.h>
#include <d3d12sdklayers.h>
#include <DirectXPackedVector.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <limits>
#include <span>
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
using renodx::addons::dlss5::bridge::DepthConvert11;
using renodx::addons::dlss5::bridge::SLOT_COUNT;

constexpr UINT WIDTH = 13, HEIGHT = 9;
constexpr float FAR_DELTA = 1.0f / 16384.0f;
constexpr std::array<float, 6> VALUES{0.0f, 1.0f, 0.25f, 0.75f, 1.0f - FAR_DELTA, FAR_DELTA};
constexpr std::array RANGE_VALUES{0.0f, 1.0f, 0.25f, 0.75f, 0.98f - FAR_DELTA, 0.98f + FAR_DELTA,
                                  0.125f - FAR_DELTA, 0.125f + FAR_DELTA, 0.875f - FAR_DELTA, 0.875f + FAR_DELTA,
                                  0.5f, FAR_DELTA};

struct Range {
  float low = 0.0f, high = 1.0f;

  float Reference(float z, bool reversed) const {
    if (low == 0 && high == 1) return reversed ? z : 1.0f - z;
    const float relative = z - (reversed ? low : high);
    const float scale = (reversed ? 1.0f : -1.0f) / (high - low);
    return std::clamp(relative * scale, 0.0f, 1.0f);
  }
};

// D3D11.3 functional spec 3.2.2 requires round-to-zero for FP32 -> FP16
// format stores. For nonnegative normalized depth, step down if the CPU's
// nearest-even conversion selected the upper binary16 neighbor.
uint16_t StoreHalf(float value) {
  uint16_t code = XMConvertFloatToHalf(value);
  if (XMConvertHalfToFloat(code) > value) --code;
  return code;
}

void Cpu() {
  DepthConvert11 convert;
  ID3D11Texture2D* texture = reinterpret_cast<ID3D11Texture2D*>(&convert);
  HANDLE handle = INVALID_HANDLE_VALUE;
  Check(DepthConvert11::CreateOutput(nullptr, WIDTH, HEIGHT, DXGI_FORMAT_R16_FLOAT, &texture, &handle) == E_POINTER
            && !texture && !handle, "failed creation leaves no stale output");
  Check(convert.Record(nullptr, nullptr, false, nullptr) == E_POINTER, "null input rejected");
  Check(!DepthConvert11::SnapshotBeforeClear(nullptr, nullptr, nullptr), "null capture rejected");
  convert.Reset();
  convert.Reset();
  const auto half = [](float value) { return XMConvertHalfToFloat(StoreHalf(value)); };
  Check(1.0f - half(1.0f - FAR_DELTA) == 1.0f / 2048 && half(1.0f - (1.0f - FAR_DELTA)) == FAR_DELTA,
        "far-plane sentinel must detect conversion after half truncation");
  Check(StoreHalf(1.0f - FAR_DELTA) == 0x3bff && StoreHalf(FAR_DELTA) == 0x0400
            && StoreHalf(0.0f) == 0 && StoreHalf(1.0f) == 0x3c00, "typed half store boundary codes");
  const Range partial{0.125f, 0.875f};
  Check(partial.Reference(0.0f, false) == 1 && partial.Reference(0.0f, true) == 0
            && partial.Reference(1.0f, false) == 0 && partial.Reference(1.0f, true) == 1
            && partial.Reference(0.5f, true) == 0.5f && partial.Reference(0.5f, false) == 0.5f,
        "clamped viewport reference");
  for (const auto shader : {__bridge_depth, __bridge_sr_depth, __bridge_sr_range}) {
    Check(shader.size() > 4 && !std::memcmp(shader.data(), "DXBC", 4), "embedded compute shader");
  }
  Check(!std::ranges::equal(__bridge_depth, __bridge_sr_depth) && !std::ranges::equal(__bridge_depth, __bridge_sr_range)
            && !std::ranges::equal(__bridge_sr_depth, __bridge_sr_range), "three distinct conversion shaders");
  std::cout << "CPU arch=" << sizeof(void*) * 8 << " invalid arguments, reset, DXBC and precision sentinel passed\n";
}

void Require(HRESULT hr, const char* operation) {
  if (FAILED(hr)) {
    std::cerr << operation << " hr=0x" << std::hex << static_cast<unsigned long>(hr) << std::dec << '\n';
    throw std::runtime_error(operation);
  }
}

struct DepthFormat {
  DXGI_FORMAT source, dsv;
  UINT bytes;
};
constexpr DepthFormat FORMATS[]{
    {DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_D24_UNORM_S8_UINT, 4},
    {DXGI_FORMAT_D24_UNORM_S8_UINT, DXGI_FORMAT_D24_UNORM_S8_UINT, 4},
    {DXGI_FORMAT_R16_TYPELESS, DXGI_FORMAT_D16_UNORM, 2},
    {DXGI_FORMAT_D16_UNORM, DXGI_FORMAT_D16_UNORM, 2},
    {DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_D32_FLOAT, 4},
    {DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_D32_FLOAT, 4},
    {DXGI_FORMAT_R32G8X24_TYPELESS, DXGI_FORMAT_D32_FLOAT_S8X24_UINT, 8},
    {DXGI_FORMAT_D32_FLOAT_S8X24_UINT, DXGI_FORMAT_D32_FLOAT_S8X24_UINT, 8},
};

struct Quantization {
  float max_error = 0;
  float max_ulp = 0;
};

struct Source {
  ComPtr<ID3D11Texture2D> texture;
  ComPtr<ID3D11DepthStencilView> dsv;
  std::array<float, WIDTH * HEIGHT> values{};

  Source(ID3D11Device* device, DepthFormat format, UINT phase, std::span<const float> pattern = VALUES) {
    std::array<uint8_t, WIDTH * HEIGHT * 8> pixels{};
    for (size_t i = 0; i < values.size(); ++i) {
      const float value = pattern[(i + phase) % pattern.size()];
      uint8_t* pixel = pixels.data() + i * format.bytes;
      if (format.dsv == DXGI_FORMAT_D16_UNORM || format.dsv == DXGI_FORMAT_D24_UNORM_S8_UINT) {
        const UINT max_code = format.bytes == 2 ? 0xffff : 0xffffff;
        UINT code = static_cast<UINT>(std::lround(value * static_cast<double>(max_code)));
        values[i] = static_cast<float>(code) / static_cast<float>(max_code);
        if (format.bytes == 4) code |= 0xa5000000;
        std::memcpy(pixel, &code, format.bytes);
      } else {
        values[i] = value;
        std::memcpy(pixel, &value, sizeof(value));
        if (format.bytes == 8) pixel[4] = 0xa5;
      }
    }
    const D3D11_TEXTURE2D_DESC desc{
        .Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = 1, .Format = format.source,
        .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_DEPTH_STENCIL};
    const D3D11_SUBRESOURCE_DATA data{pixels.data(), WIDTH * format.bytes, 0};
    Require(device->CreateTexture2D(&desc, &data, &texture), "create depth image");
    const D3D11_DEPTH_STENCIL_VIEW_DESC view{.Format = format.dsv, .ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D};
    Require(device->CreateDepthStencilView(texture.Get(), &view, &dsv), "create DSV");
  }

  void Verify(const std::vector<uint8_t>& pixels, bool reversed, bool half, Quantization* stats, Range range = {}) const {
    const size_t stride = half ? 2 : 4;
    Check(pixels.size() == stride * values.size(), "shared output byte size");
    for (size_t i = 0; i < values.size(); ++i) {
      const float reference = range.Reference(values[i], reversed);
      const uint32_t expected = half ? StoreHalf(reference) : std::bit_cast<uint32_t>(reference);
      uint32_t actual = 0;
      std::memcpy(&actual, pixels.data() + i * stride, stride);
      if (actual != expected) {
        std::cerr << std::setprecision(10) << "index=" << i << " source=" << values[i]
                  << " reversed=" << reversed << " min=" << range.low << " max=" << range.high
                  << " fp32=" << reference << " expected=0x"
                  << std::hex << expected << " actual=0x" << actual << std::dec << '\n';
        throw std::runtime_error("near=1 depth bit mismatch");
      }
      if (half) {
        const float stored = XMConvertHalfToFloat(static_cast<uint16_t>(actual));
        const float step = XMConvertHalfToFloat(static_cast<uint16_t>(actual + 1)) - stored;
        const float error = reference - stored;
        Check(error >= 0 && error < step, "FP16 store must be the lower neighbor or exact");
        stats->max_error = std::max(stats->max_error, error);
        stats->max_ulp = std::max(stats->max_ulp, error / step);
      }
    }
  }
};

struct Slot {
  ComPtr<ID3D11Texture2D> texture;
  ComPtr<ID3D12Resource> opened;
  d3d12_test::TextureTransfer transfer;

  void Create(ID3D11Device* device, d3d12_test::Gpu& gpu, DXGI_FORMAT format) {
    HANDLE handle = nullptr;
    Require(DepthConvert11::CreateOutput(device, WIDTH, HEIGHT, format, &texture, &handle), "create shared slot");
    const HRESULT hr = gpu.device->OpenSharedHandle(handle, IID_PPV_ARGS(&opened));
    CloseHandle(handle);
    Require(hr, "open shared texture on D3D12");
    const auto desc = opened->GetDesc();
    Check(desc.Width == WIDTH && desc.Height == HEIGHT && desc.Format == format
              && !(desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE), "D3D12 SRV input");
    transfer = gpu.CreateTextureTransfer(opened.Get());
  }
};

// A real DSV stays bound. Independent private views must leave the application's
// RTV, pixel UAV, CS bindings and occlusion predicate in place.
struct GameState {
  ComPtr<ID3D11Predicate> predicate;
  ComPtr<ID3D11ComputeShader> shader;
  ComPtr<ID3D11ShaderResourceView> srv;
  ComPtr<ID3D11UnorderedAccessView> uav, pixel;
  ComPtr<ID3D11RenderTargetView> rtv;

  GameState(ID3D11Device* device, ID3D11DeviceContext* context) {
    const D3D11_QUERY_DESC query{D3D11_QUERY_OCCLUSION_PREDICATE, 0};
    Require(device->CreatePredicate(&query, &predicate), "create predicate");
    context->Begin(predicate.Get());
    context->End(predicate.Get());
    Require(device->CreateComputeShader(__bridge_depth.data(), __bridge_depth.size(), nullptr, &shader), "game CS");
    const auto texture = [&](UINT bind) {
      const D3D11_TEXTURE2D_DESC desc{
          .Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = 1, .Format = DXGI_FORMAT_R32_FLOAT,
          .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = bind};
      ComPtr<ID3D11Texture2D> result;
      Require(device->CreateTexture2D(&desc, nullptr, &result), "create game texture");
      return result;
    };
    Require(device->CreateRenderTargetView(texture(D3D11_BIND_RENDER_TARGET).Get(), nullptr, &rtv), "game RTV");
    Require(device->CreateShaderResourceView(texture(D3D11_BIND_SHADER_RESOURCE).Get(), nullptr, &srv), "game SRV");
    Require(device->CreateUnorderedAccessView(texture(D3D11_BIND_UNORDERED_ACCESS).Get(), nullptr, &uav), "game UAV");
    Require(device->CreateUnorderedAccessView(texture(D3D11_BIND_UNORDERED_ACCESS).Get(), nullptr, &pixel), "pixel UAV");
  }

  void Bind(ID3D11DeviceContext* context, ID3D11DepthStencilView* dsv, BOOL expected) const {
    context->OMSetRenderTargetsAndUnorderedAccessViews(1, rtv.GetAddressOf(), dsv, 1, 1, pixel.GetAddressOf(), nullptr);
    context->CSSetShader(shader.Get(), nullptr, 0);
    context->CSSetShaderResources(0, 1, srv.GetAddressOf());
    context->CSSetUnorderedAccessViews(0, 1, uav.GetAddressOf(), nullptr);
    context->SetPredication(predicate.Get(), expected);
  }

  void Verify(ID3D11DeviceContext* context, ID3D11DepthStencilView* dsv, BOOL expected) const {
    ComPtr<ID3D11Predicate> active;
    BOOL value = FALSE;
    context->GetPredication(&active, &value);
    Check(active.Get() == predicate.Get() && value == expected, "predicate restored");
    ComPtr<ID3D11ComputeShader> cs;
    ComPtr<ID3D11ShaderResourceView> input;
    ComPtr<ID3D11UnorderedAccessView> output, om;
    ComPtr<ID3D11RenderTargetView> target;
    ComPtr<ID3D11DepthStencilView> depth;
    context->CSGetShader(&cs, nullptr, nullptr);
    context->CSGetShaderResources(0, 1, &input);
    context->CSGetUnorderedAccessViews(0, 1, &output);
    context->OMGetRenderTargetsAndUnorderedAccessViews(1, &target, &depth, 1, 1, &om);
    Check(cs.Get() == shader.Get() && input.Get() == srv.Get() && output.Get() == uav.Get(), "CS restored");
    Check(target.Get() == rtv.Get() && depth.Get() == dsv && om.Get() == pixel.Get(), "OM preserved");
    context->SetPredication(nullptr, FALSE);
    context->ClearDepthStencilView(dsv, D3D11_CLEAR_DEPTH, 0.625f, 0);
  }
};

struct Constants {
  ComPtr<ID3D11Buffer> buffer;
  bool offsets = false;
  UINT sliced = 0;
  ID3D11Buffer* expected = nullptr;
  UINT first = 0, count = 0;

  explicit Constants(ID3D11Device* device) {
    const D3D11_BUFFER_DESC desc{.ByteWidth = 1024, .Usage = D3D11_USAGE_DEFAULT,
                                .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
    Require(device->CreateBuffer(&desc, nullptr, &buffer), "create game b0");
    D3D11_FEATURE_DATA_D3D11_OPTIONS options{};
    offsets = SUCCEEDED(device->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &options, sizeof(options)))
        && options.ConstantBufferOffsetting;
  }

  void Bind(ID3D11DeviceContext1* context, UINT frame) {
    const bool slice = offsets && frame % 3 == 2;
    expected = frame % 3 ? buffer.Get() : nullptr;
    if (slice) {
      // Units are 16-byte constants, with 256-byte offset/size alignment.
      constexpr UINT START = 16, LENGTH = 16;
      context->CSSetConstantBuffers1(0, 1, &expected, &START, &LENGTH);
      ++sliced;
    } else {
      context->CSSetConstantBuffers(0, 1, &expected);
    }
    if (offsets) {
      ComPtr<ID3D11Buffer> bound;
      context->CSGetConstantBuffers1(0, 1, &bound, &first, &count);
      Check(bound.Get() == expected && (!slice || (first == 16 && count == 16)), "bind b0 subrange");
    }
  }

  void Verify(ID3D11DeviceContext1* context) const {
    ComPtr<ID3D11Buffer> actual;
    if (offsets) {
      UINT base = 0, length = 0;
      context->CSGetConstantBuffers1(0, 1, &actual, &base, &length);
      Check(!expected || (base == first && length == count), "restore b0 first constant and count");
    } else {
      context->CSGetConstantBuffers(0, 1, &actual);
    }
    Check(actual.Get() == expected, "restore b0 buffer");
  }
};

template <typename Queue, typename Message>
void CheckDebug(Queue* info, Message) {
  for (UINT64 i = 0; i < info->GetNumStoredMessages(); ++i) {
    SIZE_T size = 0;
    Require(info->GetMessage(i, nullptr, &size), "message size");
    std::vector<uint8_t> buffer(size);
    auto* entry = reinterpret_cast<Message*>(buffer.data());
    Require(info->GetMessage(i, entry, &size), "debug message");
    if (entry->Severity <= 1) throw std::runtime_error(entry->pDescription);
  }
}

void RejectInvalid(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* shared) {
  ComPtr<ID3D11Texture2D> output;
  HANDLE handle = nullptr;
  Check(DepthConvert11::CreateOutput(device, 0, HEIGHT, DXGI_FORMAT_R16_FLOAT, &output, &handle) == E_INVALIDARG
            && DepthConvert11::CreateOutput(device, WIDTH, HEIGHT, DXGI_FORMAT_R16_UNORM, &output, &handle) == E_INVALIDARG
            && !output && !handle, "invalid output size and format rejected");
  Source source(device, FORMATS[0], 0);
  DepthConvert11 convert;
  ComPtr<ID3D11DeviceContext> deferred;
  Require(device->CreateDeferredContext(0, &deferred), "create deferred context");
  Check(convert.Record(deferred.Get(), source.texture.Get(), false, shared) == E_INVALIDARG,
        "deferred context rejected");
  Check(convert.Record(context, shared, false, shared) == E_INVALIDARG, "non-depth source rejected");
  D3D11_TEXTURE2D_DESC desc{};
  source.texture->GetDesc(&desc);
  ++desc.Width;
  ComPtr<ID3D11Texture2D> resized;
  Require(device->CreateTexture2D(&desc, nullptr, &resized), "create mismatched depth");
  Check(convert.Record(context, resized.Get(), false, shared) == E_INVALIDARG, "size mismatch rejected");
  Source typed(device, FORMATS[1], 0);
  Check(!DepthConvert11::SnapshotBeforeClear(deferred.Get(), source.texture.Get(), nullptr)
            && !DepthConvert11::SnapshotBeforeClear(context, typed.texture.Get(), nullptr)
            && !DepthConvert11::SnapshotBeforeClear(context, source.texture.Get(), source.texture.Get())
            && !DepthConvert11::SnapshotBeforeClear(context, source.texture.Get(), shared)
            && !DepthConvert11::SnapshotBeforeClear(context, source.texture.Get(), resized.Get()),
        "reject deferred, typed, aliased and incompatible pre-clear inputs");
  Check(convert.Record(context, source.texture.Get(), false, shared, true) == E_INVALIDARG,
        "DSV without SRV access is not a private snapshot");
  auto snapshot = DepthConvert11::SnapshotBeforeClear(context, source.texture.Get(), nullptr);
  Check(snapshot != nullptr, "capture valid snapshot for invalid viewport tests");
  constexpr float NAN_VALUE = std::numeric_limits<float>::quiet_NaN();
  constexpr float INFINITY_VALUE = std::numeric_limits<float>::infinity();
  constexpr Range INVALID[]{{-0.01f, 0.98f}, {0, 1.01f}, {0, 0}, {0.8f, 0.2f}, {NAN_VALUE, 1}, {0, NAN_VALUE},
                            {-INFINITY_VALUE, 1}, {0, INFINITY_VALUE}, {0, std::numeric_limits<float>::denorm_min()}};
  for (const auto range : INVALID) {
    Check(convert.Record(context, source.texture.Get(), false, shared, false, range.low, range.high) == E_INVALIDARG
              && convert.Record(context, snapshot.Get(), true, shared, true, range.low, range.high) == E_INVALIDARG,
          "invalid, non-finite or overflowing viewport rejected");
  }
}

// A local recipient exercises the actual duplicated NT handle. Only the
// producer and recipient processes are collapsed into this test executable.
void SharedDepth12(d3d12_test::Gpu& gpu) {
  namespace bridge = renodx::addons::dlss5::bridge;
  bridge::Channel channel;
  auto* address = MapViewOfFile(channel.mapping.get(), FILE_MAP_WRITE | FILE_MAP_READ, 0, 0, sizeof(bridge::Session));
  Check(address != nullptr, "map DX12 producer session");
  channel.session.reset(::new (address) bridge::Session{});
  auto& route = channel.session->route;
  route.api = bridge::Api::D3D12;
  route.depth_enabled = 1;
  route.width = WIDTH;
  route.height = HEIGHT;
  channel.depth_recipient.store(GetCurrentProcess());
  bridge::ScenePlaneExports planes;
  bridge::DepthSend12 writer;
  const D3D12_DESCRIPTOR_HEAP_DESC heap_desc{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV, .NumDescriptors = 1};
  ComPtr<ID3D12DescriptorHeap> views;
  Require(gpu.device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&views)), "DX12 depth views");
  const auto dsv = views->GetCPUDescriptorHandleForHeapStart();

  // Copy both planes explicitly. The D24 stencil subresource is a separate
  // byte plane, not the high byte of the depth readback's typeless footprint.
  const auto snapshot = [&](ID3D12Resource* image, bool stencil, D3D12_RESOURCE_STATES initial) {
    const auto desc = image->GetDesc();
    std::array<d3d12_test::TextureTransfer, 2> result;
    gpu.Transition(image, initial, D3D12_RESOURCE_STATE_COPY_SOURCE);
    for (UINT plane = 0; plane < (stencil ? 2u : 1u); ++plane) {
      auto& copy = result[plane];
      gpu.device->GetCopyableFootprints(&desc, plane, 1, 0, &copy.footprint, &copy.rows, &copy.row_bytes,
                                        &copy.allocation_bytes);
      Check(copy.rows == HEIGHT && copy.row_bytes == WIDTH * (plane ? 1u : 4u), "DX12 source plane footprint");
      copy.readback = gpu.Buffer(copy.allocation_bytes, D3D12_HEAP_TYPE_READBACK);
      const D3D12_TEXTURE_COPY_LOCATION src{.pResource = image,
          .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = plane};
      const D3D12_TEXTURE_COPY_LOCATION dst{.pResource = copy.readback.Get(),
          .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = copy.footprint};
      gpu.list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    }
    gpu.Transition(image, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    return result;
  };

  constexpr UINT SLOT = 1;
  uint64_t generation = 0;
  std::array<bridge::OwnedHandle, 2> recipients;
  std::array<bridge::ScenePlaneExports, bridge::MOTION_FORMATS.size()> velocities;
  bridge::OwnedHandle known_recipient;
  ComPtr<ID3D12Resource> known_image;
  for (const auto motion_format : bridge::MOTION_FORMATS) {
    const bool full = motion_format == DXGI_FORMAT_R32G32_FLOAT;
    const bool wide = motion_format == DXGI_FORMAT_R16G16B16A16_SNORM || motion_format == DXGI_FORMAT_R16G16B16A16_UNORM;
    const bool packed_motion = !full && motion_format != DXGI_FORMAT_R16G16_FLOAT;
    const bool depth_full = full || planes.FullPrecision();
    const auto format = depth_full ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_R16_FLOAT;
    const auto demand = full ? bridge::DepthDemand::FLOAT32 : bridge::DepthDemand::AUTO;
    auto& recipient = recipients[depth_full ? 1 : 0];
    ComPtr<ID3D12Resource> imported, imported_motion;
    auto& motion_planes = velocities.at(bridge::MotionFormatIndex(motion_format));
    bridge::OwnedHandle motion_recipient;
    const auto typeless = wide ? DXGI_FORMAT_R16G16B16A16_TYPELESS
                                 : full ? DXGI_FORMAT_R32G32_TYPELESS : DXGI_FORMAT_R16G16_TYPELESS;
    for (const bool reversed : {false, true}) {
      const auto depth = reversed ? FORMATS[4] : FORMATS[0];  // R32/D32 or R24G8/D24S8
      const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = WIDTH, .Height = HEIGHT,
          .DepthOrArraySize = 1, .MipLevels = 1, .Format = depth.source, .SampleDesc = {1, 0},
          .Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL};
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
      ComPtr<ID3D12Resource> image;
      Require(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_DEPTH_WRITE,
                                                   nullptr, IID_PPV_ARGS(&image)), "create borrowed depth");
      const D3D12_DEPTH_STENCIL_VIEW_DESC view{.Format = depth.dsv, .ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D};
      gpu.device->CreateDepthStencilView(image.Get(), &view, dsv);
      const auto flags = reversed ? D3D12_CLEAR_FLAG_DEPTH : D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL;
      const auto z = reversed ? std::array{1.f, 1.f - FAR_DELTA, FAR_DELTA, 0.f} : std::array{0.f, 0.2f, 0.8f, 1.f};
      for (UINT i = 0; i < 4; ++i) {
        const D3D12_RECT rect{static_cast<LONG>(i * 3), 0, static_cast<LONG>(i == 3 ? WIDTH : (i + 1) * 3), HEIGHT};
        const auto stencil = static_cast<uint8_t>(reversed ? 0u : 0x17u + i);
        gpu.list->ClearDepthStencilView(dsv, flags, z[i], stencil, 1, &rect);
      }
      const auto before = snapshot(image.Get(), !reversed, D3D12_RESOURCE_STATE_DEPTH_WRITE);
      const bool concurrent = full && reversed;
      const auto read_mask = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_COPY_SOURCE;
      if (concurrent) {
        gpu.Transition(image.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, read_mask);
        gpu.Submit();
      }
      const auto frame = writer.Record(channel, planes, gpu.device.Get(), gpu.list.Get(), SLOT, demand,
                                       image.Get(), ++generation, reversed);
      Check(bridge::ValidDepth(route, frame) && frame.format == format && frame.reversed == static_cast<uint8_t>(reversed)
                && frame.resource_generation == generation, "valid DX12 export for the actual source");
      if (!recipient) recipient.reset(bridge::Inherited(frame.texture));
      Check(planes.FullPrecision() == depth_full && (!depth_full || recipient != recipients[0]), "in-slot precision promotion");
      Check(recipient.get() == bridge::Inherited(frame.texture), "slot reuses the shared plane across source changes");
      d3d12_test::TextureTransfer parallel;
      if (concurrent) {
        // As in MFG Unlocker's readDepthTwice: order both readers after
        // the draw, but never put a wait between the two SRV dispatches.
        const D3D12_COMMAND_QUEUE_DESC queue_desc{.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE};
        ComPtr<ID3D12CommandQueue> queue;
        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12GraphicsCommandList> compute;
        ComPtr<ID3D12Fence> done;
        Require(gpu.device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)), "async queue");
        Require(gpu.device->CreateCommandAllocator(queue_desc.Type, IID_PPV_ARGS(&allocator)), "async allocator");
        Require(gpu.device->CreateCommandList(0, queue_desc.Type, allocator.Get(), nullptr, IID_PPV_ARGS(&compute)), "async list");
        Require(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&done)), "async fence");
        const D3D12_RESOURCE_BARRIER wildcard{.Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING};
        compute->ResourceBarrier(1, &wildcard);
        const auto second = writer.Record(channel, planes, gpu.device.Get(), compute.Get(), 0, demand,
                                          image.Get(), generation, reversed);
        const bridge::OwnedHandle handle(bridge::Inherited(second.texture));
        Check(bridge::ValidDepth(route, second) && second.texture != frame.texture, "independent async output");
        Require(compute->Close(), "close async read");
        Require(queue->Wait(gpu.fence.Get(), gpu.serial), "order async read after draw");
        ID3D12CommandList* lists[]{compute.Get()};
        queue->ExecuteCommandLists(1, lists);
        Require(queue->Signal(done.Get(), 1), "signal async read");
        gpu.Submit();
        Require(gpu.queue->Wait(done.Get(), 1), "join readers before changing source state");
        auto* plane = planes.Get12(channel, gpu.device.Get(), 0, full).image;
        parallel = gpu.CreateTextureTransfer(plane);
        gpu.Transition(plane, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
        gpu.RecordTextureReadback(plane, parallel);
        gpu.Transition(plane, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
        gpu.Transition(image.Get(), read_mask, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        gpu.Submit();
        writer.Release(0);
      }
      // The motion image uses the same color slot and can have a smaller row stride.
      const UINT width = reversed ? WIDTH - 3 : WIDTH, height = reversed ? HEIGHT - 2 : HEIGHT;
      const size_t pixel_bytes = (full || wide) ? 8 : 4;
      std::vector<uint8_t> vectors(width * height * pixel_bytes);
      for (UINT y = 0; y < height; ++y) {
        for (UINT x = 0; x < width; ++x) {
          const float u = x || y ? static_cast<float>(x + generation) / 256.f : 0.f;
          const float v = x || y ? -static_cast<float>(y + generation) / 128.f : 0.f;
          auto* pixel = vectors.data() + (y * width + x) * pixel_bytes;
          if (packed_motion) {
            const std::array<int16_t, 4> packed{static_cast<int16_t>(x),
                                                static_cast<int16_t>(x || y ? -1 - static_cast<int>(y) : 0), -32768, 32767};
            std::memcpy(pixel, packed.data(), pixel_bytes);
          } else if (full) {
            const std::array pair{u, v};
            std::memcpy(pixel, pair.data(), pixel_bytes);
          } else {
            const std::array pair{XMConvertFloatToHalf(u), XMConvertFloatToHalf(v)};
            std::memcpy(pixel, pair.data(), pixel_bytes);
          }
        }
      }
      auto motion = gpu.Texture(width, height, reversed ? motion_format : typeless, D3D12_RESOURCE_STATE_COPY_DEST);
      auto borrowed = gpu.CreateTextureTransfer(motion.Get());
      gpu.UploadTexture(motion.Get(), borrowed, vectors.data(), vectors.size(), width * pixel_bytes);
      constexpr auto STATE = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      gpu.Transition(motion.Get(), D3D12_RESOURCE_STATE_COPY_DEST, STATE);
      const auto field = writer.RecordMotion(channel, motion_planes, gpu.device.Get(), gpu.list.Get(), SLOT,
                                             motion.Get(), STATE, motion_format, width, height, generation + 10, generation + 20);
      Check(bridge::ValidCandidate(route, field) && field.key == generation + 10 && field.reference == generation + 20
                && field.width == width && field.height == height && field.format == motion_format
                && field.texture != frame.texture, "independent motion and depth in a single DX12 slot");
      if (!motion_recipient) motion_recipient.reset(bridge::Inherited(field.texture));
      Check(motion_recipient.get() == bridge::Inherited(field.texture), "reuse same-format motion plane");
      // Same production queue, slot and source as raw copy and depth.
      // No audit is needed for a declared FSR scale and UV cancellation.
      constexpr std::array<float, 2> scale{.5f, -.25f};
      const std::array<float, 2> cancellation = reversed ? std::array<float, 2>{} : std::array{.03125f, -.0625f};
      const bool yz = wide && !reversed;
      const auto known = writer.RecordKnownMotion(channel, gpu.device.Get(), gpu.list.Get(), SLOT,
          motion.Get(), STATE, motion_format, width, height, scale, cancellation, generation + 10, generation + 20, {}, yz);
      Check(known && known != field.texture && known != frame.texture, "separate decoded UV handle");
      if (!known_recipient) known_recipient.reset(bridge::Inherited(known));
      Check(known_recipient.get() == bridge::Inherited(known), "normalized plane reuses the fence-protected slot");
      // The debug layer verifies the writer restored the exact game state.
      gpu.Transition(motion.Get(), STATE, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu.RecordTextureReadback(motion.Get(), borrowed);
      gpu.Transition(motion.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, STATE);
      const auto after = snapshot(image.Get(), !reversed, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      gpu.Submit();
      // Submit retired the fixture's temporary references. The slot must
      // still retain both borrowed images until its explicit Release below.
      Check(image.Reset() != 0 && motion.Reset() != 0, "DX12 slot retains depth and motion independently");
      Check(gpu.ReadTexture(borrowed) == vectors, "borrowed game motion unchanged");

      if (!imported) Require(gpu.device->OpenSharedHandle(recipient.get(), IID_PPV_ARGS(&imported)), "open DX12 depth");
      const auto output = imported->GetDesc();
      Check(output.Width == WIDTH && output.Height == HEIGHT && output.Format == format
                && !(output.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE), "imported DX12 plane layout");
      if (!imported_motion) {
        Require(gpu.device->OpenSharedHandle(motion_recipient.get(), IID_PPV_ARGS(&imported_motion)), "open DX12 motion");
      }
      const auto motion_desc = imported_motion->GetDesc();
      Check(motion_desc.Width == WIDTH && motion_desc.Height == HEIGHT && motion_desc.Format == motion_format
                && !(motion_desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE), "imported DX12 motion layout");
      const auto motion_transfer = gpu.CreateTextureTransfer(imported_motion.Get());
      gpu.Transition(imported_motion.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu.RecordTextureReadback(imported_motion.Get(), motion_transfer);
      gpu.Transition(imported_motion.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
      if (!known_image) Require(gpu.device->OpenSharedHandle(known_recipient.get(), IID_PPV_ARGS(&known_image)), "open decoded FSR vectors");
      Check(known_image->GetDesc().Format == DXGI_FORMAT_R16G16_FLOAT, "normalized Bridge wire format");
      const auto known_transfer = gpu.CreateTextureTransfer(known_image.Get());
      gpu.Transition(known_image.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu.RecordTextureReadback(known_image.Get(), known_transfer);
      gpu.Transition(known_image.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
      const auto transfer = gpu.CreateTextureTransfer(imported.Get());
      gpu.Transition(imported.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu.RecordTextureReadback(imported.Get(), transfer);
      gpu.Transition(imported.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
      gpu.Submit();
      const auto shared = gpu.ReadTexture(transfer);
      if (concurrent) {
        Check(gpu.ReadTexture(parallel) == shared, "async and Direct reads of the same D32 produce identical FP32 pixels");
        std::cout << "DX12 depth async compute + Direct, nameless alias and combined read mask passed\n";
      }
      const auto delivered = gpu.ReadTexture(motion_transfer);
      Check(delivered.size() == WIDTH * HEIGHT * pixel_bytes, "shared DX12 motion plane size");
      for (UINT y = 0; y < height; ++y) {
        Check(!std::memcmp(vectors.data() + y * width * pixel_bytes, delivered.data() + y * WIDTH * pixel_bytes,
                           width * pixel_bytes), "exact raw motion pixels in the active top-left region");
      }
      const auto normalized = gpu.ReadTexture(known_transfer);
      Check(normalized.size() == WIDTH * HEIGHT * 4, "decoded UV output size");
      for (UINT y = 0; y < height; ++y) {
        for (UINT x = 0; x < width; ++x) {
          const auto* source = vectors.data() + (y * width + x) * pixel_bytes;
          std::array<float, 2> raw{};
          if (full) {
            std::memcpy(raw.data(), source, sizeof(raw));
          } else if (packed_motion) {
            const bool snorm = motion_format == DXGI_FORMAT_R16G16_SNORM || motion_format == DXGI_FORMAT_R16G16B16A16_SNORM;
            for (size_t axis = 0; axis < 2; ++axis) {
              uint16_t packed = 0;
              std::memcpy(&packed, source + (axis + yz) * 2, 2);
              raw[axis] = snorm ? (std::max)(-1.f, static_cast<float>(std::bit_cast<int16_t>(packed)) / 32767.f)
                                : static_cast<float>(packed) / 65535.f;
            }
          } else {
            for (size_t axis = 0; axis < 2; ++axis) {
              uint16_t packed = 0;
              std::memcpy(&packed, source + axis * 2, 2);
              raw[axis] = XMConvertHalfToFloat(packed);
            }
          }
          std::array<uint16_t, 2> actual{};
          std::memcpy(actual.data(), normalized.data() + (y * WIDTH + x) * 4, 4);
          for (size_t axis = 0; axis < 2; ++axis) {
            const float expected = raw[axis] * scale[axis] - cancellation[axis];
            Check(std::abs(XMConvertHalfToFloat(actual[axis]) - expected) < .0005f, "FSR UV scale and cancellation");
          }
        }
      }
      const auto original = gpu.ReadTexture(before[0]);
      const auto remaining = gpu.ReadTexture(after[0]);
      std::vector<uint8_t> stencil;
      if (!reversed) {
        stencil = gpu.ReadTexture(before[1]);
        Check(stencil == gpu.ReadTexture(after[1]), "borrowed D24 stencil unchanged");
      }
      const size_t stride = depth_full ? 4 : 2;
      Check(shared.size() == WIDTH * HEIGHT * stride, "DX12 readback size");
      for (size_t p = 0; p < WIDTH * HEIGHT; ++p) {
        const auto band = std::min<size_t>((p % WIDTH) / 3, 3);
        uint32_t a = 0, b = 0, pixel = 0;
        std::memcpy(&a, original.data() + 4 * p, 4);
        std::memcpy(&b, remaining.data() + 4 * p, 4);
        std::memcpy(&pixel, shared.data() + stride * p, stride);
        if (reversed) {
          Check(a == std::bit_cast<uint32_t>(z[band]) && b == a, "borrowed D32 unchanged");
        } else {
          constexpr uint32_t MASK = 0xffffff;
          const auto code = static_cast<uint32_t>(std::lround(static_cast<double>(z[band]) * MASK));
          Check((a & MASK) == code && (b & MASK) == code && stencil[p] == 0x17 + band, "borrowed D24S8 unchanged");
        }
        const float reference = Range{}.Reference(z[band], reversed);
        if (depth_full) {
          const auto tolerance = reversed ? 0.f : 1.f / 16777215.f;
          Check(std::abs(std::bit_cast<float>(pixel) - reference) <= tolerance, "shared DX12 near=1 FP32 depth");
        } else {
          Check(pixel == StoreHalf(reference), "shared DX12 near=1 FP16 depth");
        }
      }
      writer.Release(SLOT);
      std::cout << "DX12 motion format=" << motion_format << " active=" << width << 'x' << height
                << " shared slot, raw and normalized " << (yz ? "YZ" : "XY") << " UV pixels passed\n";
      std::cout << "DX12 depth source=" << depth.source << " reversed=" << reversed << " format=" << format
                << " generation=" << generation << " borrowed planes unchanged, shared near=1 pixels passed\n";
    }
  }
  // The decoder can consume a known packed colour-compatible SRV without
  // enabling such images in the raw motion discovery/transport list.
  constexpr auto rgba = DXGI_FORMAT_R16G16B16A16_FLOAT;
  Check(!bridge::MotionFormat(rgba), "FP16 scene colour is not a generic raw motion candidate");
  auto packed = gpu.Texture(WIDTH, HEIGHT, rgba, D3D12_RESOURCE_STATE_COPY_DEST);
  auto copy = gpu.CreateTextureTransfer(packed.Get());
  const std::vector<std::array<uint16_t, 4>> values(WIDTH * HEIGHT, {0, 0x3400, 0xb000, 0});
  gpu.UploadTexture(packed.Get(), copy, reinterpret_cast<const uint8_t*>(values.data()), values.size() * 8, WIDTH * 8);
  constexpr auto common = D3D12_RESOURCE_STATE_COMMON;
  gpu.Transition(packed.Get(), D3D12_RESOURCE_STATE_COPY_DEST, common);
  const auto handle = writer.RecordKnownMotion(channel, gpu.device.Get(), gpu.list.Get(), SLOT,
      packed.Get(), common, rgba, WIDTH, HEIGHT, {.5f, -.5f}, {}, generation + 10, generation + 20, {}, true);
  Check(handle && bridge::Inherited(handle) == known_recipient.get(), "packed FP16 uses the same normalized plane");
  const auto transfer = gpu.CreateTextureTransfer(known_image.Get());
  gpu.Transition(known_image.Get(), common, D3D12_RESOURCE_STATE_COPY_SOURCE);
  gpu.RecordTextureReadback(known_image.Get(), transfer);
  gpu.Transition(known_image.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, common);
  gpu.Submit();
  uint32_t decoded{};
  std::memcpy(&decoded, gpu.ReadTexture(transfer).data(), sizeof(decoded));
  Check(decoded == 0x2c003000u, "packed FP16 YZ NDC to signed UV");
  writer.Release(SLOT);
}

void Gpu(bool hardware, UINT vendor, bool debug, bool dx12_only = false) {
  if (debug) {
    ComPtr<ID3D12Debug> layer;
    Require(D3D12GetDebugInterface(IID_PPV_ARGS(&layer)), "D3D12 debug layer");
    layer->EnableDebugLayer();
  }
  d3d12_test::Gpu gpu(hardware, WIDTH, HEIGHT, &D3D12CreateDevice, D3D12_COMMAND_LIST_TYPE_DIRECT, vendor);
  SharedDepth12(gpu);
  if (dx12_only) {
    if (debug) {
      ComPtr<ID3D12InfoQueue> info;
      Require(gpu.device.As(&info), "D3D12 debug messages");
      CheckDebug(info.Get(), D3D12_MESSAGE{});
    }
    std::cout << "WARP DX12 normalized and raw motion plus depth passed arch=" << sizeof(void*) * 8 << '\n';
    return;
  }
  ComPtr<IDXGIAdapter1> adapter;
  const auto luid = gpu.device->GetAdapterLuid();
  Require(gpu.factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter)), "match D3D11 adapter");
  ComPtr<ID3D11Device> base;
  ComPtr<ID3D11DeviceContext> immediate;
  Require(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, debug ? D3D11_CREATE_DEVICE_DEBUG : 0,
                            nullptr, 0, D3D11_SDK_VERSION, &base, nullptr, &immediate), "D3D11 device");
  ComPtr<ID3D11Device5> device;
  ComPtr<ID3D11DeviceContext4> context;
  Require(base.As(&device), "device5");
  Require(immediate.As(&context), "context4");
  ComPtr<ID3D11Fence> ready;
  ComPtr<ID3D12Fence> opened;
  Require(device->CreateFence(0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(&ready)), "shared ready fence");
  HANDLE handle = nullptr;
  Require(ready->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &handle), "export ready fence");
  const HRESULT hr = gpu.device->OpenSharedHandle(handle, IID_PPV_ARGS(&opened));
  CloseHandle(handle);
  Require(hr, "open ready fence on D3D12");

  GameState state(device.Get(), context.Get());
  DepthConvert11 convert;
  UINT serial = 0;
  const auto read = [&](Slot& slot) {
    Require(context->Signal(ready.Get(), ++serial), "producer signal");
    context->Flush();
    Require(gpu.queue->Wait(opened.Get(), serial), "consumer wait");
    gpu.Transition(slot.opened.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu.RecordTextureReadback(slot.opened.Get(), slot.transfer);
    gpu.Transition(slot.opened.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    gpu.Submit();
    Check(opened->GetCompletedValue() == serial, "fence completion");
    return gpu.ReadTexture(slot.transfer);
  };
  {
    namespace bridge = renodx::addons::dlss5::bridge;
    bridge::Channel channel;
    auto* address = MapViewOfFile(channel.mapping.get(), FILE_MAP_WRITE | FILE_MAP_READ, 0, 0, sizeof(bridge::Session));
    Check(address != nullptr, "map DX11 layer session");
    channel.session.reset(::new (address) bridge::Session{});
    channel.depth_recipient.store(GetCurrentProcess());
    auto& route = channel.session->route;
    route.api = bridge::Api::D3D11;
    route.width = WIDTH;
    route.height = HEIGHT;
    route.format = DXGI_FORMAT_B8G8R8A8_UNORM;
    {
      bridge::DepthSend11 sender;
      std::array<uint32_t, WIDTH * HEIGHT> vectors{};
      std::array<uint8_t, WIDTH * HEIGHT> coverage{};
      for (UINT i = 0; i < vectors.size(); ++i) {
        vectors[i] = i % 4 < 2 ? 0 : 0x3000u;
        coverage[i] = i % 4 == 0 ? 0 : i % 4 == 2 ? 1 : 2;
      }
      const auto create = [&](Slot& out, auto& pixels, DXGI_FORMAT format) {
        const D3D11_TEXTURE2D_DESC desc{.Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = 1,
            .Format = format, .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_SHADER_RESOURCE};
        const D3D11_SUBRESOURCE_DATA data{pixels.data(), WIDTH * UINT(sizeof(pixels[0])), 0};
        Require(base->CreateTexture2D(&desc, &data, &out.texture), "DX11 decoded input");
      };
      Slot motion, mask;
      create(motion, vectors, DXGI_FORMAT_R16G16_FLOAT);
      create(mask, coverage, DXGI_FORMAT_R8_UINT);
      uint64_t published = 0;
      const auto velocity = sender.RecordMotion(channel, 1, base.Get(), immediate.Get(), motion.texture.Get(),
                                                mask.texture.Get(), &published);
      Check(velocity && published && velocity != published, "independent shared UV and R8 planes");
      bridge::OwnedHandle first(bridge::Inherited(velocity)), second(bridge::Inherited(published));
      Require(context->Signal(ready.Get(), ++serial), "one DX11 motion slot signal");
      context->Flush();
      Require(gpu.queue->Wait(opened.Get(), serial), "one DX12 motion slot wait");
      const auto queue_read = [&](Slot& slot, HANDLE handle) {
        Require(gpu.device->OpenSharedHandle(handle, IID_PPV_ARGS(&slot.opened)), "open DX11 scene plane");
        slot.transfer = gpu.CreateTextureTransfer(slot.opened.Get());
        gpu.Transition(slot.opened.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
        gpu.RecordTextureReadback(slot.opened.Get(), slot.transfer);
        gpu.Transition(slot.opened.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
      };
      queue_read(motion, first.get());
      queue_read(mask, second.get());
      gpu.Submit();
      const auto uv = gpu.ReadTexture(motion.transfer), tags = gpu.ReadTexture(mask.transfer);
      Check(uv.size() == sizeof(vectors) && !std::memcmp(uv.data(), vectors.data(), uv.size())
                && tags.size() == sizeof(coverage) && !std::memcmp(tags.data(), coverage.data(), tags.size()),
            "DX11 to DX12 preserves holes, stationary game pixels, reconstructed and moving game pixels");
      Check(sender.RecordMotion(channel, 1, base.Get(), immediate.Get(), motion.texture.Get(), nullptr, &published) == velocity
                && !published, "the slot can offer the same UV without yesterday's coverage");
    }
    bridge::ScenePlaneExports layers;
    std::array<uint32_t, WIDTH * HEIGHT> pixels{};
    for (UINT i = 0; i < pixels.size(); ++i) pixels[i] = 0xff804000u + i;
    const D3D11_TEXTURE2D_DESC desc{.Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = 1,
        .Format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_SHADER_RESOURCE};
    const D3D11_SUBRESOURCE_DATA data{pixels.data(), WIDTH * 4, 0};
    Slot slot;
    Require(base->CreateTexture2D(&desc, &data, &slot.texture), "DX11 pre-UI source");
    const auto publish = [&] { return layers.CopyHudless11(channel, 0, base.Get(), immediate.Get(), slot.texture.Get()); };
    Check(!publish(), "no layer transport without a reader");
    channel.session->discover_requested = TRUE | bridge::Session::HUDLESS;
    const auto recipient = publish();
    Check(recipient != 0, "publish DX11 pre-UI plane without motion or depth");
    bridge::OwnedHandle imported(bridge::Inherited(recipient));
    Require(gpu.device->OpenSharedHandle(imported.get(), IID_PPV_ARGS(&slot.opened)), "open DX11 pre-UI on DX12");
    slot.transfer = gpu.CreateTextureTransfer(slot.opened.Get());
    const auto delivered = read(slot);
    Check(slot.opened->GetDesc().Format == route.format && delivered.size() == sizeof(pixels)
              && !std::memcmp(delivered.data(), pixels.data(), sizeof(pixels)),
          "BGRA sRGB storage survives the existing slot and ready fence");
    UINT levels = 0;
    if (SUCCEEDED(base->CheckMultisampleQualityLevels(desc.Format, 4, &levels)) && levels) {
      auto render = desc;
      render.BindFlags = D3D11_BIND_RENDER_TARGET;
      ComPtr<ID3D11Texture2D> resolve, msaa;
      ComPtr<ID3D11RenderTargetView> target;
      Require(base->CreateTexture2D(&render, nullptr, &resolve), "sRGB resolve scratch");
      render.SampleDesc.Count = 4;
      Require(base->CreateTexture2D(&render, nullptr, &msaa), "multisampled pre-UI source");
      Require(base->CreateRenderTargetView(msaa.Get(), nullptr, &target), "multisampled source view");
      const float blue[]{0.f, 0.f, 1.f, 1.f};
      immediate->ClearRenderTargetView(target.Get(), blue);
      Check(layers.CopyHudless11(channel, 0, base.Get(), immediate.Get(), msaa.Get(), resolve.Get()) == recipient,
            "the same layer slot accepts a multisampled swap image");
      const auto resolved = read(slot);
      pixels.fill(0xff0000ffu);
      Check(resolved.size() == sizeof(pixels) && !std::memcmp(resolved.data(), pixels.data(), sizeof(pixels)),
            "typed sRGB resolve preserves the pre-UI BGRA color");
    }
    channel.session->discover_requested = FALSE;
    Check(!publish(), "withdrawn reader cannot publish a stale plane");
  }
  for (const auto format : {DXGI_FORMAT_R16_FLOAT, DXGI_FORMAT_R32_FLOAT}) {
    Quantization stats;
    std::array<Slot, SLOT_COUNT> slots;
    for (auto& slot : slots) slot.Create(device.Get(), gpu, format);
    RejectInvalid(device.Get(), context.Get(), slots.front().texture.Get());
    for (auto depth : FORMATS) {
      for (bool reversed : {false, true}) {
        auto& slot = slots[serial % SLOT_COUNT];
        Source source(device.Get(), depth, serial);
        state.Bind(context.Get(), source.dsv.Get(), reversed);
        Require(convert.Record(context.Get(), source.texture.Get(), reversed, slot.texture.Get()), "record snapshot");
        state.Verify(context.Get(), source.dsv.Get(), reversed);
        source.Verify(read(slot), reversed, format == DXGI_FORMAT_R16_FLOAT, &stats);
      }
    }
    convert.Reset();
    std::cout << std::setprecision(10) << "format=" << format << " source_formats=" << std::size(FORMATS)
              << " bit_mismatches=0 max_store_error=" << stats.max_error << " max_store_ulp=" << stats.max_ulp
              << " directions=2 slots=" << SLOT_COUNT << " pixels, overwrite and CS/OM/predicate passed\n";
  }
  const UINT baseline = serial;
  Check(baseline == 32, "original 32 frames");
  Constants constants(device.Get());
  for (const auto format : {DXGI_FORMAT_R16_FLOAT, DXGI_FORMAT_R32_FLOAT}) {
    Quantization stats;
    std::array<Slot, SLOT_COUNT> slots;
    for (auto& slot : slots) slot.Create(device.Get(), gpu, format);
    ComPtr<ID3D11Texture2D> cached;
    UINT captures = 0;
    for (const Range range : {Range{0, 0.98f}, Range{0.125f, 0.875f}, Range{}}) {
      for (const bool before_clear : {false, true}) {
        if (!before_clear && range.high == 1) continue;  // Already covered by the baseline.
        for (const bool reversed : {false, true}) {
          auto& slot = slots[serial % SLOT_COUNT];
          Source source(device.Get(), FORMATS[0], serial, RANGE_VALUES);
          constants.Bind(context.Get(), serial - baseline);
          state.Bind(context.Get(), source.dsv.Get(), reversed);
          if (before_clear) {
            auto captured = DepthConvert11::SnapshotBeforeClear(context.Get(), source.texture.Get(), cached.Get());
            Check(captured && captured.Get() != source.texture.Get() && (!cached || cached.Get() == captured.Get()),
                  "private pre-clear snapshot reused");
            cached = std::move(captured);
            ++captures;
            constants.Verify(context.Get());
            // Verify ends by disabling the predicate and clearing the live DSV.
            // The following conversion must read the earlier, nonuniform image.
            state.Verify(context.Get(), source.dsv.Get(), reversed);
            state.Bind(context.Get(), source.dsv.Get(), reversed);
          }
          Require(convert.Record(context.Get(), before_clear ? cached.Get() : source.texture.Get(), reversed,
                                 slot.texture.Get(), before_clear, range.low, range.high), "viewport conversion");
          constants.Verify(context.Get());
          state.Verify(context.Get(), source.dsv.Get(), reversed);
          source.Verify(read(slot), reversed, format == DXGI_FORMAT_R16_FLOAT, &stats, range);
        }
      }
    }
    convert.Reset();
    Check(captures == 6, "D24 pre-clear count");
    std::cout << "format=" << format << " ranged=8 pre_clear=" << captures
              << " bit_mismatches=0 max_store_error=" << stats.max_error << " max_store_ulp=" << stats.max_ulp
              << " viewport, snapshot reuse, overwrite and b0 passed\n";
  }
  Check(serial == baseline + 20 && (!constants.offsets || constants.sliced != 0), "extended frame coverage");
  context->ClearState();
  if (debug) {
    ComPtr<ID3D11InfoQueue> info11;
    ComPtr<ID3D12InfoQueue> info12;
    Require(device.As(&info11), "D3D11 debug messages");
    Require(gpu.device.As(&info12), "D3D12 debug messages");
    CheckDebug(info11.Get(), D3D11_MESSAGE{});
    CheckDebug(info12.Get(), D3D12_MESSAGE{});
  }
  std::cout << (hardware ? "NATIVE_GPU" : "WARP") << " arch=" << sizeof(void*) * 8
            << " debug=" << debug << " shared D3D11 to D3D12 frames=" << serial << " baseline=" << baseline
            << " extended=" << serial - baseline << " cb_offsets=" << constants.offsets
            << " cb_subranges=" << constants.sliced << " passed\n";
}
}  // namespace

int main(int argc, char** argv) try {
  Check(argc == 4, "expected mode, vendor ID and debug flag");
  Cpu();
  const std::string_view mode(argv[1]);
  if (mode == "CPU") return 0;
  Check(mode == "NATIVE_GPU" || mode == "WARP" || mode == "WARP_DX12", "invalid test mode");
  Gpu(mode == "NATIVE_GPU", static_cast<UINT>(std::stoul(argv[2])), std::string_view(argv[3]) == "1", mode == "WARP_DX12");
  return 0;
} catch (const std::exception& error) {
  std::cerr << "Depth conversion failed: " << error.what() << '\n';
  return 1;
}
