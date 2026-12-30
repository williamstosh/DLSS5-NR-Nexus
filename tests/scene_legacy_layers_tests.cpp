/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <cstdio>
#include <cstring>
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
namespace db = renodx::addons::dlss5::scene_feed::database;

void __stdcall EmptyCatalog(uint32_t, const db::Key*, db::Evidence, const db::Recipe*, db::Reading*) noexcept {}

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
  db::exchange.store(EmptyCatalog);
  capture::Interval sequence;
  unsigned copies = 0;
  const auto transfer = [&](bool full) {
    sequence.Transfer(output, {}, full, [](const auto& image) { return image; });
  };
  const auto observe = [&](bool success = true) {
    if (const auto* target = sequence.Target(draw)) {
      sequence.Observe(draw, *target, capture::Bound(draw), draw.viewport, [&] {
        ++copies;
        return legacy::Image{.handle = success ? 23u : 0u, .format = DXGI_FORMAT_R8G8B8A8_UNORM};
      }, [](const auto&, const auto&) { return legacy::Image{}; });
    }
  };
  observe();
  Check(!copies, "no demand");
  sequence.Open(output.resource, 64, 32);
  transfer(true);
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
  capture::rules::Sample layer;
  Check(copies == 1 && sequence.Take(output.resource, nullptr, &layer).handle == 23 && layer.layout
            && layer.method == capture::rules::Method::DIRECT && layer.format == DXGI_FORMAT_R8G8B8A8_UNORM,
        "one save and its layout before the first overlay");
  Check(!sequence.Take(output.resource, nullptr, &layer) && !layer.layout, "delivered once");

  sequence.Open(output.resource, 64, 32);
  observe();
  Check(copies == 1, "no previous interval");
  transfer(true);
  observe(false);
  observe();
  Check(copies == 2 && !sequence.Take(output.resource), "failed first capture cannot save a partial HUD");
  sequence.Open(output.resource, 64, 32);
  transfer(true);
  observe();
  transfer(false);
  Check(!sequence.Take(output.resource), "partial overwrite");
  sequence.Open(output.resource, 64, 32);
  transfer(true);
  observe();
  sequence.Clear(output);
  Check(!sequence.Take(output.resource), "clear");
  sequence.Open(output.resource, 64, 32);
  transfer(true);
  observe();
  Check(!sequence.Take(other.resource, nullptr, &layer) && !layer.layout, "changed output");
  db::exchange.store(nullptr);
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

  desc.Usage = D3D10_USAGE_DEFAULT;
  desc.BindFlags = D3D10_BIND_RENDER_TARGET | D3D10_BIND_SHADER_RESOURCE;
  desc.CPUAccessFlags = 0;
  ComPtr<ID3D10Texture2D> surface;
  ComPtr<ID3D10RenderTargetView> scene_view;
  ComPtr<ID3D10ShaderResourceView> read;
  Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &surface))
            && SUCCEEDED(device->CreateRenderTargetView(surface.Get(), nullptr, &scene_view))
            && SUCCEEDED(device->CreateShaderResourceView(surface.Get(), nullptr, &read)), "offscreen target");
  const legacy::Surface input{.resource = {reinterpret_cast<uintptr_t>(surface.Get())}, .id = 19,
                              .format = output.format, .width = desc.Width, .height = desc.Height, .slot = 1};
  auto scene_target = input;
  scene_target.slot = 0;
  const auto open = [&] { layers.Open(&adapter, output.resource, desc.Width, desc.Height, true); };
  const auto cover = [&](const legacy::Surface& target, ID3D10RenderTargetView* rtv, bool drawn = false) {
    device->OMSetRenderTargets(1, &rtv, nullptr);
    if (drawn) {
      auto background = output;
      background.id = 44;
      legacy::Draw replace{.vertices = 3, .instances = 1, .viewport = {0, 0, float(desc.Width), float(desc.Height)},
                           .reads = {&background, 1}, .colors = {&target, 1}};
      device->OMSetBlendState(nullptr, nullptr, UINT_MAX);
      layers.OnDraw(replace);
    } else {
      layers.Transfer(target, {}, true);
    }
    device->ClearRenderTargetView(rtv, scene);
    draw.colors = {&target, 1};
    draw.vertices = 6;
    device->OMSetBlendState(alpha.Get(), nullptr, UINT_MAX);
    layers.OnDraw(draw);
    device->ClearRenderTargetView(rtv, overlay);
    layers.OnDraw(draw);
    device->OMSetBlendState(nullptr, nullptr, UINT_MAX);
    device->OMSetRenderTargets(1, view.GetAddressOf(), nullptr);
    draw.colors = {&output, 1};
  };
  open();
  layers.Transfer(output, input, true);
  layers.Take(output.resource);
  open();
  cover(scene_target, scene_view.Get(), true);
  layers.Transfer(output, input, true);
  device->CopyResource(color.Get(), surface.Get());
  device->OMSetBlendState(alpha.Get(), nullptr, UINT_MAX);
  layers.OnDraw(draw);
  const auto copied = layers.Take(output.resource, &quiet);
  Check(copied && !quiet && copied.key == input.id
            && pixel(reinterpret_cast<ID3D10Texture2D*>(static_cast<uintptr_t>(copied.handle))) == 0xffff0000u
            && pixel(color.Get()) == 0xff0000ffu, "whole copy and second overlay keep the first clean picture");
  open();
  cover(scene_target, scene_view.Get());
  layers.Clear(scene_target);
  layers.Transfer(output, input, true);
  Check(!layers.Take(output.resource, &quiet) && !quiet, "cleared source is not quiet");
  open();
  cover(scene_target, scene_view.Get());
  layers.Transfer(scene_target, {}, false);
  layers.Transfer(output, input, true);
  Check(!layers.Take(output.resource, &quiet) && !quiet, "partial source overwrite");
  open();
  cover(scene_target, scene_view.Get());
  layers.Transfer(output, input, true);
  layers.Transfer(output, {}, false);
  Check(!layers.Take(output.resource, &quiet) && !quiet, "partial display overwrite");

  constexpr char program[] = R"(
    Texture2D<float4> source : register(t1);
    float4 VS(uint id : SV_VertexID) : SV_Position {
      return float4(id == 2 ? 3 : -1, id == 1 ? 3 : -1, 0, 1);
    }
    float4 PS(float4 position : SV_Position) : SV_Target {
      return source.Load(int3(position.xy, 0)).brga;
    }
  )";
  const auto compile = [](const char* code, const char* entry, const char* profile) {
    ComPtr<ID3D10Blob> shader, error;
    Check(SUCCEEDED(D3D10CompileShader(code, std::strlen(code), nullptr, nullptr, nullptr, entry, profile, 0,
                                     &shader, &error)), "display shader compile");
    return shader;
  };
  auto vs = compile(program, "VS", "vs_4_0");
  auto ps = compile(program, "PS", "ps_4_0");
  ComPtr<ID3D10VertexShader> vertex;
  ComPtr<ID3D10PixelShader> pixel_shader;
  Check(SUCCEEDED(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), &vertex))
            && SUCCEEDED(device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), &pixel_shader)),
        "create display shaders");
  device->VSSetShader(vertex.Get());
  device->PSSetShader(pixel_shader.Get());
  device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  struct Commands final : nr::test::vk::CommandListApiStubs {
    ID3D10Device* device = nullptr;
    uint32_t replays = 0;
    void draw(uint32_t count, uint32_t instances, uint32_t first, uint32_t start) override {
      ++replays;
      device->DrawInstanced(count, instances, first, start);
    }
  } list;
  list.device = device.Get();
  draw.list = &list;
  draw.vertices = 3;
  draw.reads = {&input, 1};
  layers.Reset();
  open();
  layers.OnDraw(draw);
  layers.Take(output.resource);
  open();
  cover(scene_target, scene_view.Get());
  draw.vertices = 3;
  device->PSSetShaderResources(input.slot, 1, read.GetAddressOf());
  device->ClearRenderTargetView(view.Get(), overlay);
  layers.OnDraw(draw);
  Check(list.replays == 1 && pixel(color.Get()) == 0xff0000ffu, "private display draw");
  device->Draw(3, 0);
  const auto rendered = layers.Take(output.resource, &quiet);
  Check(rendered && !quiet && pixel(reinterpret_cast<ID3D10Texture2D*>(static_cast<uintptr_t>(rendered.handle))) == 0xff0000ffu
            && pixel(color.Get()) == 0xff00ff00u && pixel(surface.Get()) == 0xff0000ffu, "display conversion and original draw");
  open();
  cover(scene_target, scene_view.Get());
  draw.vertices = 3;
  layers.OnDraw(draw);
  Check(!layers.Take(output.resource, &quiet) && !quiet && list.replays == 1, "unbound display source");
  auto other = input;
  other.id = 20;
  const legacy::Surface joined[]{input, other};
  draw.reads = joined;
  open();
  layers.OnDraw(draw);
  Check(!layers.Take(output.resource, &quiet) && !quiet, "joined images cannot establish a quiet frame");

  desc.SampleDesc.Count = 4;
  desc.BindFlags = D3D10_BIND_RENDER_TARGET;
  ComPtr<ID3D10Texture2D> msaa;
  ComPtr<ID3D10RenderTargetView> multisample_view;
  Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &msaa))
            && SUCCEEDED(device->CreateRenderTargetView(msaa.Get(), nullptr, &multisample_view)), "multisample color");
  const legacy::Surface resolved{.resource = {reinterpret_cast<uintptr_t>(msaa.Get())}, .id = 22,
                                 .format = output.format, .width = desc.Width, .height = desc.Height, .samples = 4};
  open();
  layers.Transfer(output, resolved, true);
  layers.Take(output.resource);
  open();
  cover(resolved, multisample_view.Get());
  layers.Transfer(output, resolved, true);
  device->ResolveSubresource(color.Get(), 0, msaa.Get(), 0, desc.Format);
  const auto sample = layers.Take(output.resource, &quiet);
  Check(sample && !quiet && sample.samples == 1 && pixel(reinterpret_cast<ID3D10Texture2D*>(static_cast<uintptr_t>(sample.handle))) == 0xffff0000u
            && pixel(color.Get()) == 0xff0000ffu, "independent pre-overlay resolve");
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
