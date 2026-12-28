/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <cstdio>
#include <stdexcept>

#include "../bridge/scene_legacy_layers.hpp"

#pragma warning(push)
#pragma warning(disable : 4100)
#include "vulkan_test_api_stubs.hpp"
#pragma warning(pop)

namespace {
namespace legacy = renodx::addons::dlss5::bridge::legacy;
namespace capture = legacy::layer_capture;
namespace api = reshade::api;
using Microsoft::WRL::ComPtr;

void Check(bool ok, const char* message) {
  if (!ok) throw std::runtime_error(message);
}

void Sequence() {
  // Both low words are GL_BACK. Only the displayed resource is eligible.
  const legacy::Surface output{.resource = {(uint64_t{0x8218} << 40) | GL_BACK}, .width = 64, .height = 32};
  const legacy::Surface other{.resource = {(uint64_t{GL_TEXTURE_2D} << 40) | GL_BACK}};
  legacy::Draw draw{.vertices = 6, .instances = 1, .blend = true, .viewport = {0, 0, 64, 32},
                    .colors = {&output, 1}, .src = api::blend_factor::source_alpha,
                    .dst = api::blend_factor::one_minus_source_alpha};
  capture::Interval sequence;
  unsigned copies = 0;
  const auto observe = [&](bool success = true) {
    if (sequence.Target(draw)) {
      sequence.Observe(draw, capture::Bound(draw), draw.viewport, [&] {
        ++copies;
        return legacy::Image{.handle = success ? 23u : 0u};
      });
    }
  };
  observe();
  Check(!copies, "no demand");
  sequence.Open(output.resource, 64, 32);
  sequence.Transfer(output, true);
  draw.colors = {&other, 1};
  observe();
  Check(!copies, "unrelated resource");
  draw.colors = {&output, 1};
  observe();
  sequence.Clear(other);
  draw.color_mask = 8;
  observe();
  draw.color_mask = 15;
  observe();
  Check(copies == 1 && sequence.Take(output.resource).handle == 23, "one save before first overlay");
  Check(!sequence.Take(output.resource), "delivered once");

  sequence.Open(output.resource, 64, 32);
  observe();
  Check(copies == 1, "no previous interval");
  sequence.Transfer(output, true);
  observe(false);
  observe();
  Check(copies == 2 && !sequence.Take(output.resource), "failed first capture cannot save a partial HUD");
  sequence.Open(output.resource, 64, 32);
  sequence.Transfer(output, true);
  observe();
  sequence.Transfer(output, false);
  Check(!sequence.Take(output.resource), "partial overwrite");
  sequence.Open(output.resource, 64, 32);
  sequence.Transfer(output, true);
  observe();
  sequence.Clear(output);
  Check(!sequence.Take(output.resource), "clear");
  sequence.Open(output.resource, 64, 32);
  sequence.Transfer(output, true);
  observe();
  Check(!sequence.Take(other.resource), "changed output");
  Check(capture::StorageGl(api::format::b8g8r8x8_unorm) == DXGI_FORMAT_R8G8B8A8_UNORM
            && capture::StorageGl(api::format::r16g16b16a16_float) == DXGI_FORMAT_R16G16B16A16_FLOAT
            && capture::Storage9(D3DFMT_X8R8G8B8) == DXGI_FORMAT_B8G8R8X8_UNORM,
        "storage order");
}

void Snapshot() {
  ComPtr<ID3D10Device> device;
  Check(SUCCEEDED(D3D10CreateDevice(nullptr, D3D10_DRIVER_TYPE_WARP, nullptr, 0, D3D10_SDK_VERSION, &device)),
        "D3D10 WARP");
  D3D10_TEXTURE2D_DESC desc{.Width = 64, .Height = 32, .MipLevels = 1, .ArraySize = 1,
                            .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc = {1, 0},
                            .BindFlags = D3D10_BIND_RENDER_TARGET};
  ComPtr<ID3D10Texture2D> color, readback;
  ComPtr<ID3D10RenderTargetView> view;
  Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &color))
            && SUCCEEDED(device->CreateRenderTargetView(color.Get(), nullptr, &view)), "display color");
  desc.Usage = D3D10_USAGE_STAGING;
  desc.BindFlags = 0;
  desc.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
  Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &readback)), "staging");
  const auto pixel = [&](ID3D10Texture2D* image) {
    device->CopyResource(readback.Get(), image);
    D3D10_MAPPED_TEXTURE2D mapped{};
    Check(SUCCEEDED(readback->Map(0, D3D10_MAP_READ, 0, &mapped)), "read pixel");
    const auto value = *static_cast<const uint32_t*>(mapped.pData);
    readback->Unmap(0);
    return value;
  };

  const D3D10_VIEWPORT viewport{0, 0, desc.Width, desc.Height, 0.f, 1.f};
  device->RSSetViewports(1, &viewport);
  device->OMSetRenderTargets(1, view.GetAddressOf(), nullptr);
  struct Adapter final : nr::test::vk::DeviceApiStubs {
    ID3D10Device* device = nullptr;
    uint64_t get_native() const override { return reinterpret_cast<uintptr_t>(device); }
    api::device_api get_api() const override { return api::device_api::d3d10; }
  } adapter;
  adapter.device = device.Get();
  const legacy::Surface output{.resource = {reinterpret_cast<uintptr_t>(color.Get())},
                               .format = api::format::r8g8b8a8_unorm, .width = desc.Width, .height = desc.Height};
  legacy::Draw draw{.vertices = 3, .instances = 1, .colors = {&output, 1}};
  legacy::Layers layers;
  layers.Open(&adapter, output.resource, desc.Width, desc.Height, true);
  constexpr float scene[]{0, 0, 1, 1}, overlay[]{1, 0, 0, 1};
  bool quiet = false;
  layers.OnDraw(draw);
  Check(!layers.Take(output.resource, &quiet) && quiet, "complete scene with no overlay");
  Check(!layers.Take(output.resource, &quiet) && !quiet, "missing interval is not a quiet frame");
  layers.Open(&adapter, output.resource, desc.Width, desc.Height, true);
  layers.OnDraw(draw);
  device->ClearRenderTargetView(view.Get(), scene);
  D3D10_BLEND_DESC blend{};
  blend.BlendEnable[0] = TRUE;
  blend.SrcBlend = blend.SrcBlendAlpha = D3D10_BLEND_ONE;
  blend.DestBlend = blend.DestBlendAlpha = D3D10_BLEND_INV_SRC_ALPHA;
  blend.BlendOp = blend.BlendOpAlpha = D3D10_BLEND_OP_ADD;
  blend.RenderTargetWriteMask[0] = D3D10_COLOR_WRITE_ENABLE_ALL;
  ComPtr<ID3D10BlendState> alpha;
  Check(SUCCEEDED(device->CreateBlendState(&blend, &alpha)), "alpha");
  device->OMSetBlendState(alpha.Get(), nullptr, UINT_MAX);
  draw.vertices = 6;
  layers.OnDraw(draw);
  device->ClearRenderTargetView(view.Get(), overlay);
  layers.OnDraw(draw);
  const auto image = layers.Take(output.resource);
  Check(image && image.width == desc.Width && image.height == desc.Height
            && image.format == desc.Format && image.samples == 1, "delivery");
  auto* snapshot = reinterpret_cast<ID3D10Texture2D*>(static_cast<uintptr_t>(image.handle));
  Check(pixel(snapshot) == 0xffff0000u && pixel(color.Get()) == 0xff0000ffu, "distinct scene and output");
  layers.Open(&adapter, output.resource, desc.Width, desc.Height, false);
  layers.Transfer(output, {}, true);
  layers.OnDraw(draw);
  Check(!layers.Take(output.resource), "disabled");
  layers.Open(&adapter, output.resource, desc.Width, desc.Height, true);
  layers.Transfer(output, {}, true);
  layers.OnDraw(draw);
  layers.Destroy(output.resource);
  Check(!layers.Take(output.resource), "retired before present");
}
}  // namespace

int main() {
  try {
    Sequence();
    Snapshot();
    std::puts("NR_RELEASE_PARITY scene-legacy-layers boundary pre_ui=1 once=1 overwrite=1 game_color=unchanged");
    std::puts("PASS scene-legacy-layers");
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "FAIL scene-legacy-layers: %s\n", error.what());
    return 1;
  }
}
