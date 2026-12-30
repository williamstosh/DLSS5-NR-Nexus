/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <d3dcompiler.h>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <reshade_api.hpp>

#include "d3d12_test_gpu.hpp"
#include "dx11_scene_test_gpu.hpp"
#include "vulkan_test_api_stubs.hpp"
#include "../temporal/scene_inputs_dx11.hpp"
#include "../temporal/scene_layer_policy_dx11.hpp"
#include "../temporal/scene_layer_policy_dx12.hpp"
#include "../third_party/mfg-unlocker/source/native/scene_feed/layer_probe.h"
#include "../bridge/scene_layers_dx12.hpp"

namespace renodx::addons::dlss5::internal::scene_layers {
#include "../temporal/scene_layers_dx11.hpp"
}

namespace {
namespace hud = renodx::addons::dlss5::internal::scene_layers;
using d3d12_test::Check;
using hud::layers::Draw;
namespace db = renodx::addons::dlss5::scene_feed::database;
namespace rules = renodx::addons::dlss5::scene_feed::layer_rule;

struct LayerCatalog {
  struct Entry {
    db::Key key;
    db::Reading reading;
  };
  std::array<Entry, 3> entries{};
  unsigned located = 0, proven = 0, contradicted = 0, lookups = 0;
  db::Route route = db::Route::BRIDGE;
  bool valid = true;
};
LayerCatalog catalog;

void __stdcall ExchangeLayer(uint32_t size, const db::Key* key, db::Evidence evidence,
                             const db::Recipe* recipe, db::Reading* reading) noexcept {
  const auto index = static_cast<uint32_t>(key->field) - static_cast<uint32_t>(db::Field::HUDLESS);
  if (index >= catalog.entries.size() || size != sizeof(db::Reading) || key->api != db::Api::SOURCE) {
    catalog.valid = false;
    return;
  }
  auto& entry = catalog.entries[index];
  if (evidence == db::Evidence::LOOKUP) {
    ++catalog.lookups;
    if (entry.key.layout == key->layout && entry.key.route == key->route && entry.key.format == key->format) {
      *reading = entry.reading;
    }
    return;
  }
  catalog.valid &= key->route == catalog.route && key->layout && recipe->count == 2;
  if (evidence == db::Evidence::LOCATED) {
    ++catalog.located;
    entry = {*key, {*recipe, db::State::LEARNING}};
  } else if (evidence == db::Evidence::PROVEN) {
    ++catalog.proven;
    entry = {*key, {*recipe, db::State::CONFIRMED}};
  } else if (evidence == db::Evidence::CONTRADICTION) {
    ++catalog.contradicted;
    entry = {};
  }
}

#include "scene_offscreen_layer_dx12_tests.hpp"
#include "scene_bridge_layer_dx12_tests.hpp"

void TestDisplayProxy(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11BlendState* alpha) {
  using Microsoft::WRL::ComPtr;
  constexpr char SHADER[] = R"(
    Texture2D<float4> picture : register(t0);
    cbuffer Display : register(b13) { float scale; };
    float4 VS(uint i : SV_VertexID) : SV_POSITION {
      return float4(float2((i << 1) & 2, i & 2) * float2(2,-2) + float2(-1,1), 0, 1);
    }
    float4 PS(float4 p : SV_POSITION) : SV_TARGET {
      return float4(picture.Load(int3(p.xy,0)).bgr * scale, 1);
    })";
  ComPtr<ID3DBlob> code;
  ComPtr<ID3D11VertexShader> vertex;
  ComPtr<ID3D11PixelShader> pixel;
  Check(SUCCEEDED(D3DCompile(SHADER, sizeof(SHADER) - 1, nullptr, nullptr, nullptr, "VS", "vs_5_0",
                             0, 0, &code, nullptr))
        && SUCCEEDED(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &vertex)),
        "proxy vertex shader");
  Check(SUCCEEDED(D3DCompile(SHADER, sizeof(SHADER) - 1, nullptr, nullptr, nullptr, "PS", "ps_5_0",
                             0, 0, code.ReleaseAndGetAddressOf(), nullptr))
        && SUCCEEDED(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &pixel)),
        "proxy pixel shader");
  constexpr float params[4] = {.125f};
  D3D11_BUFFER_DESC param_desc{.ByteWidth = sizeof(params), .Usage = D3D11_USAGE_IMMUTABLE, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
  const D3D11_SUBRESOURCE_DATA data{.pSysMem = params};
  ComPtr<ID3D11Buffer> constants;
  Check(SUCCEEDED(device->CreateBuffer(&param_desc, &data, &constants)), "proxy constants");
  D3D11_TEXTURE2D_DESC desc{.Width = 128, .Height = 72, .MipLevels = 1, .ArraySize = 1,
      .Format = DXGI_FORMAT_R10G10B10A2_UNORM, .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE};
  ComPtr<ID3D11Texture2D> display, clone, readback;
  ComPtr<ID3D11RenderTargetView> screen, redirected;
  ComPtr<ID3D11ShaderResourceView> source;
  Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &display))
        && SUCCEEDED(device->CreateRenderTargetView(display.Get(), nullptr, &screen)), "10-bit display");
  hud::dx11::Output output{.buffer = reinterpret_cast<uintptr_t>(display.Get()), .shape = desc};
  desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
  Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &clone))
        && SUCCEEDED(device->CreateRenderTargetView(clone.Get(), nullptr, &redirected))
        && SUCCEEDED(device->CreateShaderResourceView(clone.Get(), nullptr, &source)), "FP16 clone");
  desc = output.shape;
  desc.Usage = D3D11_USAGE_STAGING;
  desc.BindFlags = 0;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &readback)), "proxy readback");
  const auto first = [&](ID3D11Texture2D* texture) {
    context->CopyResource(readback.Get(), texture);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    Check(SUCCEEDED(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "proxy read");
    const auto value = *static_cast<const uint32_t*>(mapped.pData);
    context->Unmap(readback.Get(), 0);
    return value;
  };
  const D3D11_VIEWPORT viewport{0, 0, 128, 72, 0, 1};
  context->RSSetViewports(1, &viewport);
  context->OMSetRenderTargets(1, redirected.GetAddressOf(), nullptr);
  context->OMSetBlendState(nullptr, nullptr, UINT_MAX);
  constexpr float scene[] = {0, 0, 8, 1}, hud_color[] = {0, 8, 0, 1};
  context->ClearRenderTargetView(redirected.Get(), scene);
  hud::dx11::Observe(context, &output, 3, 1);
  context->OMSetBlendState(alpha, nullptr, UINT_MAX);
  hud::dx11::Observe(context, &output, 6, 1);
  context->ClearRenderTargetView(redirected.Get(), hud_color);
  context->OMSetBlendState(nullptr, nullptr, UINT_MAX);
  context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  context->VSSetShader(vertex.Get(), nullptr, 0);
  context->PSSetShader(pixel.Get(), nullptr, 0);
  context->PSSetConstantBuffers(13, 1, constants.GetAddressOf());
  context->OMSetRenderTargets(1, screen.GetAddressOf(), nullptr);
  context->PSSetShaderResources(0, 1, source.GetAddressOf());
  context->Draw(3, 0);
  context->OMSetRenderTargets(0, nullptr, nullptr);
  Check(output.Finish(context) && output.before && !output.redirected, "proxy layer not delivered");
  Check(first(output.before.Get()) == 0xc00003ffu && first(display.Get()) == 0xc00ffc00u,
        "display transform, constants or original pixels changed");
  ComPtr<ID3D11RenderTargetView> current;
  ComPtr<ID3D11ShaderResourceView> bound;
  context->OMGetRenderTargets(1, &current, nullptr);
  context->PSGetShaderResources(0, 1, &bound);
  Check(!current && bound == source, "display bindings not restored");

  // Next, the game draws into an offscreen image on its own and then
  // draws a full-screen triangle. The first copy teaches the observer
  // which image to follow, without using the previous turn's snapshot.
  const auto intermediate = reinterpret_cast<uintptr_t>(clone.Get());
  const auto watch = [&](uintptr_t target, UINT count) {
    hud::dx11::ObserveDraw(context, &output, target, {.count = count}, 1);
  };
  context->OMSetRenderTargets(1, screen.GetAddressOf(), nullptr);
  watch(static_cast<uintptr_t>(output.buffer), 3);
  Check(!output.Finish(context) && output.offscreen.Find(intermediate), "DX11 last draw did not identify its input");
  ComPtr<ID3D11ShaderResourceView> game_image;
  Check(SUCCEEDED(device->CreateShaderResourceView(display.Get(), nullptr, &game_image)), "scene for offscreen draw");
  context->OMSetRenderTargets(0, nullptr, nullptr);
  context->PSSetShaderResources(0, 1, game_image.GetAddressOf());
  context->OMSetRenderTargets(1, redirected.GetAddressOf(), nullptr);
  watch(intermediate, 3);
  context->ClearRenderTargetView(redirected.Get(), scene);
  context->OMSetBlendState(alpha, nullptr, UINT_MAX);
  watch(intermediate, 6);
  context->ClearRenderTargetView(redirected.Get(), hud_color);
  context->OMSetBlendState(nullptr, nullptr, UINT_MAX);
  context->OMSetRenderTargets(0, nullptr, nullptr);
  context->PSSetShaderResources(0, 1, source.GetAddressOf());
  context->OMSetRenderTargets(1, screen.GetAddressOf(), nullptr);
  watch(static_cast<uintptr_t>(output.buffer), 3);
  context->Draw(3, 0);
  context->OMGetRenderTargets(1, current.ReleaseAndGetAddressOf(), nullptr);
  context->PSGetShaderResources(0, 1, bound.ReleaseAndGetAddressOf());
  Check(current == screen && bound == source, "last draw lost its color target or input");
  context->OMSetBlendState(alpha, nullptr, UINT_MAX);
  watch(static_cast<uintptr_t>(output.buffer), 6);
  context->OMSetRenderTargets(0, nullptr, nullptr);
  Check(output.Finish(context) && first(output.before.Get()) == 0xc00003ffu && first(display.Get()) == 0xc00ffc00u,
        "offscreen HUD persisted or later overlay replaced the first clean image");

  // A plain texture copy is also a real display operation. The copy
  // variant reuses the saved pixels without replaying the display shader.
  context->ClearState();
  ComPtr<ID3D11Texture2D> raw;
  ComPtr<ID3D11RenderTargetView> raw_view;
  Check(SUCCEEDED(device->CreateTexture2D(&output.shape, nullptr, &raw))
        && SUCCEEDED(device->CreateRenderTargetView(raw.Get(), nullptr, &raw_view)), "plain offscreen picture");
  output.Copied(context, raw.Get(), true);
  Check(!output.Finish(context), "new source reused a previous layer");
  auto* tracked = output.offscreen.Find(reinterpret_cast<uintptr_t>(raw.Get()));
  Check(tracked != nullptr, "whole copy source not followed");
  tracked->Draw(true);
  context->ClearRenderTargetView(raw_view.Get(), scene);
  output.offscreen.Draw(context, *tracked, false, raw.Get(), output.replay);
  context->ClearRenderTargetView(raw_view.Get(), hud_color);
  output.Copied(context, raw.Get(), true);
  context->CopyResource(display.Get(), raw.Get());
  Check(output.Finish(context) && first(output.before.Get()) == 0xfff00000u && first(display.Get()) == 0xc00ffc00u,
        "plain last copy did not keep the offscreen picture before UI");
  output.Copied(context, raw.Get(), false);
  Check(!output.Finish(context), "partial transfer used an expired clean picture");

  ComPtr<ID3D11ShaderResourceView> second;
  Check(SUCCEEDED(device->CreateShaderResourceView(raw.Get(), nullptr, &second)), "second full-screen input");
  context->RSSetViewports(1, &viewport);
  context->OMSetRenderTargets(1, screen.GetAddressOf(), nullptr);
  context->PSSetShaderResources(0, 1, source.GetAddressOf());
  context->PSSetShaderResources(1, 1, second.GetAddressOf());
  watch(static_cast<uintptr_t>(output.buffer), 3);
  Check(output.overlay.scene && !output.Finish(context) && !output.NothingOver(),
        "DX11 unresolved scene and UI join reported a frame without HUD");
  context->ClearState();
  output.Copied(context, raw.Get(), true);
  Check(!output.Finish(context) && output.NothingOver(), "new whole image kept an earlier unresolved join");
}

void TestJoinedDisplay11(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11BlendState* alpha) {
  using Microsoft::WRL::ComPtr;
  namespace feed = renodx::addons::dlss5::scene_feed::dx11::internal;
  context->ClearState();
  constexpr char SHADER[] = R"(
    Texture2D<float4> panel : register(t3);
    Texture2D<float4> scene : register(t7);
    Texture2D<float4> alias : register(t11);
    float4 VS(uint i : SV_VertexID) : SV_POSITION {
      return float4(float2((i << 1) & 2, i & 2) * float2(2,-2) + float2(-1,1), 0, 1);
    }
    float4 UI() : SV_TARGET { return float4(0, 1, 0, 1); }
    float4 PS(float4 p : SV_POSITION) : SV_TARGET {
      int3 q = int3(p.xy, 0);
      return float4((scene.Load(q).bgr + panel.Load(q).rgb + alias.Load(q).rgb) * .5, 1);
    })";
  ComPtr<ID3DBlob> code;
  ComPtr<ID3D11VertexShader> vertex;
  ComPtr<ID3D11PixelShader> compose, paint;
  const auto compile = [&](const char* entry, const char* model) {
    Check(SUCCEEDED(D3DCompile(SHADER, sizeof(SHADER) - 1, nullptr, nullptr, nullptr, entry, model, 0, 0,
                               code.ReleaseAndGetAddressOf(), nullptr)), "DX11 joined shader");
  };
  compile("VS", "vs_5_0");
  Check(SUCCEEDED(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &vertex)), "vertex");
  compile("UI", "ps_5_0");
  Check(SUCCEEDED(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &paint)), "paint");
  feed::TagShader(paint.Get(), code->GetBufferPointer(), code->GetBufferSize(), false);
  const auto identified = db::program::Identify(db::Api::DX11, false, code->GetBufferPointer(), code->GetBufferSize());
  compile("PS", "ps_5_0");
  Check(SUCCEEDED(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &compose)), "compose");
  feed::TagShader(compose.Get(), code->GetBufferPointer(), code->GetBufferSize(), false);
  D3D11_TEXTURE2D_DESC desc{.Width = 128, .Height = 72, .MipLevels = 1, .ArraySize = 1,
      .Format = DXGI_FORMAT_R16G16B16A16_FLOAT, .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE};
  ComPtr<ID3D11Texture2D> display, scene, panel, readback;
  ComPtr<ID3D11RenderTargetView> screen, base, draw;
  ComPtr<ID3D11ShaderResourceView> image, layer;
  Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &display))
        && SUCCEEDED(device->CreateRenderTargetView(display.Get(), nullptr, &screen))
        && SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &scene))
        && SUCCEEDED(device->CreateRenderTargetView(scene.Get(), nullptr, &base))
        && SUCCEEDED(device->CreateShaderResourceView(scene.Get(), nullptr, &image)), "DX11 FP16 join");
  auto staging = desc;
  staging.BindFlags = 0;
  staging.Usage = D3D11_USAGE_STAGING;
  staging.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  Check(SUCCEEDED(device->CreateTexture2D(&staging, nullptr, &readback)), "DX11 FP16 readback");
  const auto first = [&](ID3D11Texture2D* texture) {
    context->CopyResource(readback.Get(), texture);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    Check(SUCCEEDED(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "DX11 joined pixels");
    const auto value = *static_cast<const uint64_t*>(mapped.pData);
    context->Unmap(readback.Get(), 0);
    return value;
  };
  desc.Format = DXGI_FORMAT_B8G8R8A8_TYPELESS;
  constexpr auto format = DXGI_FORMAT_B8G8R8A8_UNORM;
  const D3D11_RENDER_TARGET_VIEW_DESC rtv{.Format = format, .ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D};
  const D3D11_SHADER_RESOURCE_VIEW_DESC srv{.Format = format, .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, .Texture2D = {0, 1}};
  Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &panel))
        && SUCCEEDED(device->CreateRenderTargetView(panel.Get(), &rtv, &draw))
        && SUCCEEDED(device->CreateShaderResourceView(panel.Get(), &srv, &layer)), "DX11 typeless UI views");
  desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
  desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
  ComPtr<ID3D11Texture2D> depth;
  ComPtr<ID3D11DepthStencilView> dsv;
  ComPtr<ID3D11DepthStencilState> disabled;
  D3D11_DEPTH_STENCIL_DESC idle{};
  idle.DepthFunc = D3D11_COMPARISON_ALWAYS;
  idle.FrontFace = idle.BackFace = {D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_COMPARISON_ALWAYS};
  Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &depth))
        && SUCCEEDED(device->CreateDepthStencilView(depth.Get(), nullptr, &dsv))
        && SUCCEEDED(device->CreateDepthStencilState(&idle, &disabled)), "DX11 bound idle DSV");
  const auto output_id = reinterpret_cast<uintptr_t>(display.Get());
  const auto panel_id = reinterpret_cast<uintptr_t>(panel.Get());
  constexpr float blue[] = {0, 0, 8, 1}, transparent[] = {0, 0, 0, 0}, red[] = {1, 0, 0, 0};
  context->ClearRenderTargetView(base.Get(), blue);
  context->VSSetShader(vertex.Get(), nullptr, 0);
  context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  const D3D11_VIEWPORT viewport{0, 0, 128, 72, 0, 1};
  context->RSSetViewports(1, &viewport);
  {
    hud::dx11::Watch watch;
    Check(!watch.Take(context, output_id), "DX11 join first presentation");
    auto owner = hud::dx11::Find(output_id);
    auto& tracker = owner->offscreen.joined;
    const auto present = [&](const float* clear, bool filled = false, bool tested = false) {
      ID3D11ShaderResourceView* none = nullptr;
      context->PSSetShaderResources(3, 1, &none);
      context->PSSetShaderResources(11, 1, &none);
      context->OMSetRenderTargets(1, draw.GetAddressOf(), nullptr);
      context->ClearRenderTargetView(draw.Get(), clear);
      if (auto* input = tracker.Find(panel_id)) input->Reset(format, clear);
      context->PSSetShader(paint.Get(), nullptr, 0);
      context->OMSetBlendState(filled ? nullptr : alpha, nullptr, UINT_MAX);
      hud::dx11::ObserveDraw(context, owner.get(), panel_id, {.count = 3}, 1);
      context->Draw(3, 0);
      context->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH, 1.f, 0);
      context->OMSetRenderTargets(1, screen.GetAddressOf(), dsv.Get());
      context->OMSetDepthStencilState(tested ? nullptr : disabled.Get(), 0);
      context->OMSetBlendState(nullptr, nullptr, UINT_MAX);
      context->PSSetShader(compose.Get(), nullptr, 0);
      context->PSSetShaderResources(3, 1, layer.GetAddressOf());
      context->PSSetShaderResources(7, 1, image.GetAddressOf());
      context->PSSetShaderResources(11, 1, layer.GetAddressOf());
      // Repeated reads in one frame must not count as additional frames.
      hud::dx11::ReadPicture(context, *owner, &tracker);
      hud::dx11::ObserveDraw(context, owner.get(), output_id, {.count = 3}, 1);
      hud::dx11::Publish(owner);
      ComPtr<ID3D11RenderTargetView> bound;
      ComPtr<ID3D11DepthStencilView> bound_depth;
      context->OMGetRenderTargets(1, &bound, &bound_depth);
      Check(bound == screen && bound_depth == dsv, "joined RTV and DSV not restored");
      for (const UINT slot : {3u, 7u, 11u}) {
        ComPtr<ID3D11ShaderResourceView> current;
        context->PSGetShaderResources(slot, 1, &current);
        Check(current == (slot == 7 ? image : layer), "joined SRV not restored");
      }
      context->Draw(3, 0);
      auto result = watch.Take(context, output_id);
      Check(first(display.Get()) == 0x3c0000003c004400ull, "original game UI, HDR or display transform changed");
      return result;
    };
    Check(!present(transparent) && hud::dx11::Find(panel_id) == owner, "DX11 join did not learn the UI input");
    for (uint32_t i = 1; i < hud::layers::kSureApart; ++i) {
      Check(!present(transparent), "DX11 join trusted a single frame twice");
    }
    auto clean = present(transparent);
    Check(clean && first(clean.Get()) == 0x3c00000000004400ull, "DX11 clean join missed a UI alias or the HDR transform");
    const auto panel_rule = watch.rule;
    Check(panel_rule.layout && panel_rule.method == rules::Method::APART && panel_rule.panel.layout
        && !panel_rule.panel.index && !panel_rule.picture.layout, "DX11 layer binding follows both UI aliases");
    clean = present(red);
    Check(clean && first(clean.Get()) == 0x3c00000000004500ull && watch.rule == panel_rule,
          "DX11 join did not reproduce the actual clear color");
    // On a second route only the saved binding is known. The live alias
    // and clear still belong to this draw, without new apartness votes.
    auto& panel_entry = catalog.entries[1];
    panel_entry.key = rules::Binding(panel_rule.panel, db::Field::UI, db::Route::BRIDGE);
    panel_entry.reading.state = db::State::CONFIRMED;
    auto& recipe = panel_entry.reading.recipe;
    recipe.Set(panel_entry.key.method);
    recipe.count = 2;
    recipe.words[0] = static_cast<uint32_t>(rules::Method::APART);
    recipe.words[1] = panel_rule.panel.index;
    tracker.route = db::Route::BRIDGE;
    auto& input = *tracker.Find(panel_id);
    const auto score = std::exchange(input.score, 0u);
    clean = present(transparent);
    Check(clean && first(clean.Get()) == 0x3c00000000004400ull && watch.rule == panel_rule,
          "confirmed UI binding still required more search or used the old clear");
    tracker.route = db::Route::PROCESS;
    input.score = score;
    Check(!present(transparent, false, true), "DX11 joined pass relied on active depth");
    Check(!present(transparent, true), "DX11 full picture mistaken for UI after learning");
    Check(SUCCEEDED(panel->SetPrivateData(feed::SURFACE_KEY, 0, nullptr)) && !present(transparent),
          "DX11 recycled allocation inherited UI evidence");

    // An exact pre-draw RTV also works for a three-vertex overlay. Removing
    // the program leaves the normal alpha-sequence heuristic in charge.
    auto table = std::make_shared<db::program::Index>();
    auto& stage = table->Add(db::Api::DX11, false, db::program::Hash::FNV32, identified.fnv);
    stage.layout = 123;
    stage.Get(db::Field::HUDLESS) = {.state = db::State::CONFIRMED, .slot = 0, .format = DXGI_FORMAT_R16G16B16A16_FLOAT,
                                    .method = "shader.rtv", .value = "rtv-before", .count = 1};
    db::program::Publish(table);
    context->PSSetShader(paint.Get(), nullptr, 0);
    context->OMSetRenderTargets(1, screen.GetAddressOf(), nullptr);
    context->OMSetBlendState(alpha, nullptr, UINT_MAX);
    context->ClearRenderTargetView(screen.Get(), blue);
    const auto before = first(display.Get());
    hud::dx11::ObserveDraw(context, owner.get(), output_id, {.count = 3}, 1);
    context->Draw(3, 0);
    clean = watch.Take(context, output_id);
    Check(clean && first(clean.Get()) == before && first(display.Get()) != before
          && watch.rule.method == rules::Method::PROGRAM, "DX11 matched pre-draw RTV and original overlay");
    const auto scene_id = reinterpret_cast<uintptr_t>(scene.Get());
    owner->offscreen.Finished(scene_id);
    context->OMSetRenderTargets(1, base.GetAddressOf(), nullptr);
    context->ClearRenderTargetView(base.Get(), blue);
    hud::dx11::ObserveDraw(context, owner.get(), scene_id, {.count = 3}, 1);
    context->Draw(3, 0);
    owner->Copied(context, scene.Get(), true);
    context->CopyResource(display.Get(), scene.Get());
    clean = watch.Take(context, output_id);
    Check(clean && first(clean.Get()) == before && first(display.Get()) != before
          && watch.rule.method == rules::Method::PROGRAM, "DX11 confirmed offscreen boundary followed a whole copy");
    db::program::Publish(nullptr);
    context->OMSetRenderTargets(1, screen.GetAddressOf(), nullptr);
    hud::dx11::ObserveDraw(context, owner.get(), output_id, {.count = 3}, 1);
    Check(!watch.Take(context, output_id), "DX11 retired program captured an unrelated overlay");
  }
  Check(!hud::dx11::Find(panel_id) && !hud::dx11::Find(output_id), "DX11 join ownership survived the output");
  context->ClearState();
}

void TestDx11Snapshot(int argc, char** argv) {
  using Microsoft::WRL::ComPtr;
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  dx11_scene_test::CreateDevice(argc, argv, 0, &device, &context);
  D3D11_TEXTURE2D_DESC desc{.Width = 128, .Height = 72, .MipLevels = 1, .ArraySize = 1,
      .Format = DXGI_FORMAT_B8G8R8A8_UNORM, .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = D3D11_BIND_RENDER_TARGET};
  ComPtr<ID3D11Texture2D> color;
  ComPtr<ID3D11RenderTargetView> view;
  Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &color))
        && SUCCEEDED(device->CreateRenderTargetView(color.Get(), nullptr, &view)), "DX11 display surface");
  hud::dx11::Output output{.buffer = reinterpret_cast<uintptr_t>(color.Get()), .shape = desc};
  const D3D11_VIEWPORT viewport{0, 0, 128, 72, 0, 1};
  context->RSSetViewports(1, &viewport);
  context->OMSetRenderTargets(1, view.GetAddressOf(), nullptr);
  constexpr float scene[] = {0, 0, 1, 1}, overlay[] = {1, 0, 0, 1};
  context->ClearRenderTargetView(view.Get(), scene);
  Check(!output.NothingOver(), "DX11 missing observations are not clean pictures");
  hud::dx11::Observe(context.Get(), &output, 3, 1);
  Check(output.NothingOver(), "DX11 complete picture needs no separate copy");
  D3D11_BLEND_DESC blend{};
  auto& rt = blend.RenderTarget[0];
  rt.BlendEnable = TRUE;
  rt.SrcBlend = rt.SrcBlendAlpha = D3D11_BLEND_ONE;
  rt.DestBlend = rt.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
  rt.BlendOp = rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
  rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
  ComPtr<ID3D11BlendState> alpha;
  Check(SUCCEEDED(device->CreateBlendState(&blend, &alpha)), "DX11 alpha PSO");
  context->OMSetBlendState(alpha.Get(), nullptr, UINT_MAX);
  hud::dx11::Observe(context.Get(), &output, 6, 1);
  context->ClearRenderTargetView(view.Get(), overlay);
  hud::dx11::Observe(context.Get(), &output, 12, 1);
  Check(!output.NothingOver() && output.overlay.Complete(static_cast<uintptr_t>(output.buffer)) && output.before,
        "DX11 saved first layer");
  desc.Usage = D3D11_USAGE_STAGING;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  desc.BindFlags = 0;
  ComPtr<ID3D11Texture2D> read;
  Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &read)), "DX11 readback");
  context->CopyResource(read.Get(), output.before.Get());
  D3D11_MAPPED_SUBRESOURCE mapped{};
  Check(SUCCEEDED(context->Map(read.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "DX11 HUD-less map");
  const auto pixel = *static_cast<const uint32_t*>(mapped.pData);
  context->Unmap(read.Get(), 0);
  Check(pixel == 0xff0000ffu, "DX11 BGRA pre-overlay pixels");

  auto redirected = output.shape;
  redirected.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
  ComPtr<ID3D11Texture2D> clone;
  ComPtr<ID3D11RenderTargetView> clone_view;
  Check(SUCCEEDED(device->CreateTexture2D(&redirected, nullptr, &clone))
        && SUCCEEDED(device->CreateRenderTargetView(clone.Get(), nullptr, &clone_view)), "DX11 redirected render target");
  context->OMSetRenderTargets(1, clone_view.GetAddressOf(), nullptr);
  output.overlay.Scene(static_cast<uintptr_t>(output.buffer));
#if defined(NR_NEXUS_DEV_CONTROL)
  output.observation.enabled = true;
#endif
  hud::dx11::Observe(context.Get(), &output, 6, 1);
  Check(!output.overlay.Complete(static_cast<uintptr_t>(output.buffer)) && !output.NothingOver(),
        "DX11 redirected draw cannot reuse the previous buffer snapshot");
#if defined(NR_NEXUS_DEV_CONTROL)
  Check(output.observation.attempts == 1 && !output.observation.saved
        && output.observation.target == reinterpret_cast<uintptr_t>(clone.Get())
        && output.observation.first_target == output.observation.target && output.observation.first_format == redirected.Format
        && output.observation.texture.Format == redirected.Format && output.observation.view_format == redirected.Format,
        "DX11 layer trace identifies the native redirected RTV");
#endif
  Check(!output.Finish(context.Get()) && !output.redirected, "unrelated pending proxy reused an earlier layer");
  TestDisplayProxy(device.Get(), context.Get(), alpha.Get());
  TestJoinedDisplay11(device.Get(), context.Get(), alpha.Get());
}

void TestDraws() {
  reshade::api::blend_desc blend{};
  Check(hud::Classify(blend, false).normal == Draw::Opaque, "opaque scene");
  blend.blend_enable[0] = true;
  blend.source_color_blend_factor[0] = reshade::api::blend_factor::source_alpha;
  blend.dest_color_blend_factor[0] = reshade::api::blend_factor::one_minus_source_alpha;
  const auto overlay = hud::Classify(blend, true);
  Check(overlay.flat == Draw::Alpha && overlay.normal == Draw::Unknown, "bound vs unbound DSV");
  blend.source_color_blend_factor[0] = reshade::api::blend_factor::one;
  Check(hud::Classify(blend, false).normal == Draw::Alpha, "premultiplied overlay");
  blend.dest_color_blend_factor[0] = reshade::api::blend_factor::one;
  Check(hud::Classify(blend, false).flat == Draw::Unknown, "additive pass");
  hud::Drawing<int> scene, first, second;
  Check(!scene.Draw(Draw::Opaque, true, 3, 1), "scene draw is not a UI capture");
  Check(first.Draw(Draw::Alpha, false, 6, 1), "first overlay");
  first.before = 1;
  Check(!first.Draw(Draw::Alpha, false, 12, 1), "keep first snapshot");
  Check(second.Draw(Draw::Alpha, true, 6, 1), "other command list");
  second.before = 2;
  hud::Boundary<int> boundary;
  Check(!boundary.NothingOver(), "unseen list does not report a quiet frame");
  boundary.Add(scene);
  Check(boundary.NothingOver(), "a proved complete picture needs no separate layer");
  boundary.Add(first);
  boundary.Add(second);
  Check(!boundary.NothingOver() && boundary.frame.Kept() && boundary.before == 1, "earliest layer in submission order");
  boundary.Add(scene);
  Check(!boundary.frame.Kept() && !boundary.before, "new scene replaces the saved layer");
  boundary.Add(second);
  Check(boundary.frame.Kept() && boundary.before == 2, "updated candidate");
  hud::Drawing<int> later;
  later.Draw(Draw::Unknown, true, 3, 1);
  boundary.Add(later);
  Check(!boundary.NothingOver() && !boundary.frame.Kept() && !boundary.before, "unclassified overwrite");
}

void TestLayerRebind() {
  catalog = {};
  constexpr auto route = db::Route::BRIDGE;
  const rules::Sample original{.layout = 51, .format = DXGI_FORMAT_R8G8B8A8_UNORM, .method = rules::Method::REDRAW,
                               .picture = {52, DXGI_FORMAT_R8G8B8A8_UNORM, 1}, .panel = {53, DXGI_FORMAT_R8G8B8A8_UNORM, 0}};
  const auto picture = [&] { return rules::Preferred(original.picture, 2, db::Field::LAYERS, route); };
  const auto panel = [&] { return rules::Preferred(original.panel, 2, db::Field::UI, route); };
  rules::Verification owner, peer;
  Check(!picture().direct && !panel().direct && !owner.Select(original, route, 1), "new layout already direct");
  owner.Retire(1);
  Check(picture().direct && picture().index == 1 && panel().direct && peer.Select(original, route, 2),
        "a completed proof did not refresh an unchanged binding");
  const auto lookups = catalog.lookups;
  db::BindHost(ExchangeLayer);
  Check(peer.Select(original, route, 3) && panel().direct && picture().direct && catalog.lookups == lookups,
        "an unchanged host triggered lookup on a stable pass");

  // The observed input differs. A gap or the observation alone cannot
  // revoke it, but a completed contrary comparison must reach other readers.
  auto changed = original;
  changed.picture.index = 0;
  Check(!owner.Select(changed, route, 4) && !catalog.contradicted && picture().index == 1,
        "a pending comparison either trusted or retired the old input");
  owner.Retire(4);
  Check(catalog.contradicted == 1 && picture().direct && !picture().index && !peer.Select(original, route, 5),
        "a confirmed capture masked a contrary input on another reader");

  // No draw occurs while detached. Even at the same exchange address
  // neither the old direct selection nor its pending proof belongs here.
  db::BindHost(nullptr);
  catalog = {};
  db::BindHost(ExchangeLayer);
  peer.Retire(5);
  Check(!catalog.proven && !catalog.located && !catalog.contradicted && !picture().direct && !panel().direct,
        "rebound host inherited a selection or an in-flight proof");
  Check(!owner.Select(changed, route, 6) && catalog.located == 3 && !catalog.proven,
        "rebound capture reused a withdrawn recipe");
}

void TestProbe(bool standing, bool hardware) {
  constexpr UINT WIDTH = 128, HEIGHT = 72;
  constexpr auto READ = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  constexpr auto PRESENT = D3D12_RESOURCE_STATE_PRESENT;
  constexpr auto SRC = D3D12_RESOURCE_STATE_COPY_SOURCE;
  constexpr auto DST = D3D12_RESOURCE_STATE_COPY_DEST;
  d3d12_test::Gpu gpu(hardware, WIDTH, HEIGHT);
  auto picture = gpu.Texture(WIDTH, HEIGHT);
  auto candidate = gpu.Texture(WIDTH, HEIGHT, DXGI_FORMAT_R8G8B8A8_UNORM, READ);
  auto display = gpu.CreateTextureTransfer(picture.Get());
  auto layer = gpu.CreateTextureTransfer(candidate.Get());
  hud::layers::Detector detector;
  catalog = {};
  const rules::Sample sample{.layout = 42, .format = DXGI_FORMAT_R8G8B8A8_UNORM, .method = rules::Method::REDRAW,
                             .picture = {43, DXGI_FORMAT_R8G8B8A8_UNORM, 1}, .panel = {44, DXGI_FORMAT_R8G8B8A8_UNORM, 0}};
  rules::Verification verify;
  bool separated = false;
  const uint64_t last = standing ? 35 : 9;
  // Moving scene, stationary opaque UI, then a full-screen post-effect.
  // Exercise the upstream same-frame GPU veto before the CPU sees the cut.
  for (uint64_t frame = 1; frame <= last; ++frame) {
    detector.Retire(gpu.fence->GetCompletedValue(), frame);
    verify.Retire(detector.Proven());
    const bool confirmed = verify.Select(sample, db::Route::BRIDGE, frame);
    Check(confirmed == (detector.Proven() != 0), "only a completed comparison confirms the observed layer");
    Check(catalog.located == 3 && catalog.proven == (confirmed ? 3u : 0u) && !catalog.contradicted && catalog.valid,
          "unchanged layout was scored repeatedly");
    if (!standing && frame == 7) {
      detector.Quiet(frame, gpu.fence->GetCompletedValue());
      continue;
    }
    const bool cut = frame == last;
    std::vector<uint32_t> scene(WIDTH * HEIGHT, frame % 2 ? 0xff222222u : 0xff999999u);
    auto final = scene;
    std::fill_n(final.begin(), cut ? WIDTH * HEIGHT : 4 * WIDTH, 0xff00ee66u);
    // A second moving object is drawn after the same opaque background.
    // It must stay in the scene, even once the UI has held for 32 frames.
    const size_t sprite = 20 * WIDTH + 2 * static_cast<size_t>(frame);
    if (standing && !cut) final[sprite] = 0xff0055ffu;
    const auto upload = [&](ID3D12Resource* texture, auto& transfer, const auto& pixels, D3D12_RESOURCE_STATES state) {
      gpu.Transition(texture, state, DST);
      gpu.UploadTexture(texture, transfer, reinterpret_cast<const uint8_t*>(pixels.data()), pixels.size() * 4, WIDTH * 4);
      gpu.Transition(texture, DST, state);
    };
    upload(picture.Get(), display, final, PRESENT);
    upload(candidate.Get(), layer, scene, READ);
    const auto slot = static_cast<uint32_t>((frame - 1) % hud::layers::Detector::kSlots);
    auto* clean = detector.Record(gpu.device.Get(), gpu.list.Get(), slot, frame, gpu.fence->GetCompletedValue(),
                                  {.picture = picture.Get(), .candidate = candidate.Get(), .standing = standing,
                                   .confirmed = standing && confirmed});
    if (clean) {
      // Exercise the same handoff used by the presenter after the probe:
      // the source layer stays alive independently of its double buffer.
      gpu.Transition(clean, READ, SRC);
      gpu.Transition(candidate.Get(), READ, DST);
      gpu.list->CopyResource(candidate.Get(), clean);
      gpu.Transition(clean, SRC, READ);
      gpu.Transition(candidate.Get(), DST, SRC);
      gpu.RecordTextureReadback(candidate.Get(), layer);
      gpu.Transition(candidate.Get(), SRC, READ);
    }
    gpu.Transition(picture.Get(), PRESENT, SRC);
    gpu.RecordTextureReadback(picture.Get(), display);
    gpu.Transition(picture.Get(), SRC, PRESENT);
    gpu.Submit();
    detector.Submitted(slot, gpu.serial);
    const auto actual = gpu.ReadTexture(display);
    Check(std::memcmp(actual.data(), final.data(), actual.size()) == 0, "application picture changed");
    if (!standing && frame == 8) Check(clean != nullptr, "quiet frame discarded layer continuity");
    if (cut) Check(clean != nullptr, "missing output on veto frame");
    if (!clean) continue;
    const auto result = gpu.ReadTexture(layer);
    const bool hold = !cut && (!standing || frame >= 32);
    auto expected = hold ? scene : final;
    if (standing && !cut) expected[sprite] = final[sprite];
    Check(std::memcmp(result.data(), expected.data(), result.size()) == 0,
          cut ? "full-screen effect mistaken for UI" : "HUD-less RGB mismatch");
    separated |= hold;
  }
  Check(separated && catalog.proven == 3, "no HUD-less image or actual comparison delivered");
  const auto hint = rules::Preferred(sample.picture, 2, db::Field::LAYERS, db::Route::BRIDGE);
  Check(hint.direct && hint.method == rules::Method::REDRAW && hint.index == 1, "confirmed picture binding");
  const auto count = catalog.lookups;
  Check(!rules::Preferred(sample.picture, 1, db::Field::LAYERS, db::Route::BRIDGE).direct && catalog.lookups == count,
        "expired ordinal caused a lookup or direct access");
  Check(!verify.Select({}, db::Route::BRIDGE, last + 1) && !catalog.contradicted, "a missing layer contradicted a binding");
  auto changed = sample;
  ++changed.layout;
  Check(!verify.Select(changed, db::Route::BRIDGE, last + 2), "layout change inherited the last GPU proof");
  verify.Retire(detector.Proven());
  Check(catalog.proven == 3 && !catalog.contradicted, "a retired comparison was assigned to a different layout");
}
}  // namespace

int main(int argc, char** argv) {
  try {
    const bool hardware = argc == 2 && std::string_view(argv[1]) == "--hardware";
    Check(argc == 1 || hardware, "Usage: fixture [--hardware]");
#if defined(NR_NEXUS_TEST_WARP_ONLY)
    Check(!hardware, "hardware adapter forbidden in WARP-only test build");
#endif
    db::BindHost(ExchangeLayer);
    TestDx11Snapshot(argc, argv);
    TestDraws();
    TestOffscreenLayers12(hardware);
    TestBridgeLayers12(hardware);
    TestLayerRebind();
    TestProbe(false, hardware);
    TestProbe(true, hardware);
    db::BindHost(nullptr);
    std::printf("PASS scene-layers-dx12 evidence=%s\n", hardware ? "NATIVE_GPU" : "WARP");
    std::puts("NR_RELEASE_PARITY scene-layers-dx12 boundary dx11=1 proxy=1 offscreen11=1 offscreen12=1 apart=1 order=1 overwrite=1 hudless=1 cut=1 application=unchanged");
    std::puts("NR_RELEASE_PARITY scene-layers-dx12 joined11 fp16=1 typeless=1 aliases=1 clear=1 overwrite=1 reuse=1 bindings=restored application=unchanged");
#if defined(NR_NEXUS_DEV_CONTROL)
    std::puts("PASS scene-layers-dx12 dev=1");
#else
    std::puts("PASS scene-layers-dx12 dev=0");
#endif
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "FAIL scene-layers-dx12: %s\n", error.what());
    return 1;
  }
}
