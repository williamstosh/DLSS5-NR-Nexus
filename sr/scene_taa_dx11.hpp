/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// Adapted from MFG Unlocker live_d3d11.cpp (GameEffectDraw, ApplyEffect,
// CopySquares, ReadTone, WatchTone). Copyright (c) 2026 Michael Robles.
// See third_party/mfg-unlocker/LICENSE.
#pragma once

#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <cstring>

#include "../temporal/scene_inputs_dx11.hpp"
#include "../third_party/mfg-unlocker/source/native/scene_feed/census_policy.h"
#include "../third_party/mfg-unlocker/source/native/scene_feed/live_policy.h"

namespace renodx::addons::dlss5::sr::scene_dx11::internal {

namespace policy = ::scene_feed::live_policy;
namespace frame11 = scene_feed::dx11;
using Microsoft::WRL::ComPtr;

// A game reading 8-bit pixels into a float history can either transfer the
// stored values or linearize them. Compare the game's unedited history with
// the previous input while learning. This never participates in M/D delivery.
struct ToneWatch {
  static constexpr UINT COLUMNS = 8, ROWS = 6, EDGE = 8;
  static_assert(COLUMNS * ROWS == policy::kToneTiles);
  struct Sample {
    ComPtr<ID3D11Texture2D> picture, written;
    uint64_t frame = 0;
    uintptr_t destination = 0;
    bool complete = false;
  };
  std::array<Sample, 4> samples;
  policy::PassToneProof proof;
  uint64_t layout = 0, next = 0;
  UINT width = 0, height = 0;

  policy::PassTone Observe(ID3D11DeviceContext* context, const frame11::Pass& pass,
                           const frame11::Resources& resources) noexcept {
    const auto& graph = pass.graph;
    const auto& color = pass.inputs[graph.color];
    const auto& target = pass.outputs[graph.output];
    if (layout != graph.layout || width != color.width || height != color.height) {
      *this = {};
      layout = graph.layout;
      width = color.width;
      height = color.height;
    }
    if (proof.Known()) return proof.Tone();
    if (width < COLUMNS * EDGE || height < ROWS * EDGE || width != target.width || height != target.height) {
      return policy::PassTone::eUnknown;
    }
    const auto copy = [&](ComPtr<ID3D11Texture2D>* staging, ID3D11Texture2D* source, DXGI_FORMAT format) {
      if (!source) return false;
      if (!*staging) {
        ComPtr<ID3D11Device> device;
        context->GetDevice(&device);
        const D3D11_TEXTURE2D_DESC desc{
            .Width = COLUMNS * EDGE, .Height = ROWS * EDGE, .MipLevels = 1, .ArraySize = 1,
            .Format = format, .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_STAGING, .CPUAccessFlags = D3D11_CPU_ACCESS_READ};
        if (FAILED(device->CreateTexture2D(&desc, nullptr, staging->GetAddressOf()))) return false;
      }
      for (UINT row = 0; row < ROWS; ++row) {
        for (UINT column = 0; column < COLUMNS; ++column) {
          const UINT x = (2 * column + 1) * width / (2 * COLUMNS) - EDGE / 2;
          const UINT y = (2 * row + 1) * height / (2 * ROWS) - EDGE / 2;
          const D3D11_BOX box{x, y, 0, x + EDGE, y + EDGE, 1};
          context->CopySubresourceRegion(staging->Get(), 0, column * EDGE, row * EDGE, 0, source, 0, &box);
        }
      }
      return true;
    };
    for (;;) {
      Sample* oldest = nullptr;
      for (auto& sample : samples) {
        if (sample.complete && (!oldest || sample.frame < oldest->frame)) {
          oldest = &sample;
        }
      }
      if (!oldest) break;
      D3D11_MAPPED_SUBRESOURCE wrote{}, read{};
      const auto ready = context->Map(oldest->written.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &wrote);
      if (ready == DXGI_ERROR_WAS_STILL_DRAWING) break;
      if (SUCCEEDED(ready)) {
        if (SUCCEEDED(context->Map(oldest->picture.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &read))) {
          std::array<policy::ToneTile, policy::kToneTiles> tiles{};
          for (UINT y = 0; y < ROWS * EDGE; ++y) {
            const auto* bytes = static_cast<const uint8_t*>(read.pData) + size_t(y) * read.RowPitch;
            const auto* floats = static_cast<const uint8_t*>(wrote.pData) + size_t(y) * wrote.RowPitch;
            for (UINT x = 0; x < COLUMNS * EDGE; ++x) {
              auto& tile = tiles[y / EDGE * COLUMNS + x / EDGE];
              for (UINT channel = 0; channel < 3; ++channel) {
                const float value = bytes[x * 4 + channel] / 255.f;
                uint16_t half = 0;
                std::memcpy(&half, floats + x * 8 + channel * 2, sizeof(half));
                tile.plain += value;
                tile.decoded += policy::SrgbDecode(value);
                tile.written += ::scene_feed::census_policy::HalfToFloat(half);
              }
            }
          }
          context->Unmap(oldest->picture.Get(), 0);
          constexpr float SHARE = 1.f / (EDGE * EDGE * 3);
          for (auto& tile : tiles) {
            tile.plain *= SHARE;
            tile.decoded *= SHARE;
            tile.written *= SHARE;
          }
          proof.Add(policy::ReadPassTone(tiles.data(), policy::kToneTiles));
        }
        context->Unmap(oldest->written.Get(), 0);
      }
      oldest->frame = 0;
      oldest->complete = false;
      if (proof.Known()) {
        samples = {};
        return proof.Tone();
      }
    }
    const auto sequence = pass.frame.sequence;
    for (auto& sample : samples) {
      if (!sample.frame || sample.complete || sample.frame == sequence) continue;
      for (UINT i = 0; sample.frame + 1 == sequence && i < pass.input_count; ++i) {
        const auto& history = pass.inputs[i];
        if (history.id == sample.destination && history.format == target.format && !history.mip
            && history.width == width && history.height == height) {
          sample.complete = copy(&sample.written, resources.inputs[i].Get(), target.format);
          break;
        }
      }
      if (!sample.complete) sample.frame = 0;
    }
    if (sequence < next) return proof.Tone();
    for (auto& sample : samples) {
      if (sample.frame) continue;
      const auto format = (policy::CopyGroup(color.format) == DXGI_FORMAT_B8G8R8A8_TYPELESS
                               ? DXGI_FORMAT_B8G8R8A8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM);
      if (!copy(&sample.picture, resources.inputs[graph.color].Get(), format)) break;
      sample.destination = target.id;
      sample.frame = sequence;
      next = sequence + proof.FramesToNext();
      break;
    }
    return proof.Tone();
  }
};

// Nexus evaluates on the immediate D3D11 device. Keep the same private
// input/output boundary as the UE writer, including when Before SR edits
// the input. Only the final copy can change the application's picture.
struct TemporalPicture {
  ToneWatch tone;
  ComPtr<ID3D11Texture2D> input, packed;
  ComPtr<ID3D11RenderTargetView> input_view, packed_view;
  ComPtr<ID3D11ShaderResourceView> packed_read, scratch_read;
  ComPtr<ID3D11VertexShader> vertex;
  std::array<ComPtr<ID3D11PixelShader>, 3> pixel;
  ComPtr<ID3DDeviceContextState> state;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  UINT width = 0, height = 0, packed_width = 0, packed_height = 0;

  enum Transfer : UINT { COPY, DECODE, ENCODE };

  bool Convert(ID3D11DeviceContext* context, ID3D11ShaderResourceView* source, ID3D11RenderTargetView* destination,
               UINT x, UINT y, Transfer mode) noexcept {
    ComPtr<ID3D11DeviceContext1> immediate;
    if (FAILED(context->QueryInterface(IID_PPV_ARGS(&immediate)))) return false;
    if (!state || !vertex || !pixel[mode]) {
      ComPtr<ID3D11Device1> device;
      ComPtr<ID3D11Device> base;
      context->GetDevice(&base);
      if (FAILED(base.As(&device))) return false;
      const auto level = device->GetFeatureLevel();
      if (!state && FAILED(device->CreateDeviceContextState(0, &level, 1, D3D11_SDK_VERSION,
                                                           __uuidof(ID3D11Device), nullptr, &state))) return false;
      static constexpr char SHADER[] = R"hlsl(
Texture2D<float4> image : register(t0);
float4 VS(uint i : SV_VertexID) : SV_Position {
  float2 uv = float2((i << 1) & 2, i & 2);
  return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}
float4 PS(float4 pos : SV_Position) : SV_Target {
  float4 value = image.Load(int3(pos.xy, 0));
#if MODE == 1
  const float3 hi = pow(max((value.rgb + .055) / 1.055, 0), 2.4);
  value.rgb = lerp(value.rgb / 12.92, hi, step(.04045, value.rgb));
#elif MODE == 2
  const float3 hi = 1.055 * pow(max(value.rgb, 0), 1.0 / 2.4) - .055;
  value.rgb = lerp(value.rgb * 12.92, hi, step(.0031308, value.rgb));
#endif
  return value;
}
)hlsl";
      const D3D_SHADER_MACRO defines[]{{"MODE", mode == DECODE ? "1" : mode == ENCODE ? "2" : "0"}, {}};
      ComPtr<ID3DBlob> code;
      if (!vertex && (FAILED(D3DCompile(SHADER, sizeof(SHADER) - 1, nullptr, defines, nullptr, "VS", "vs_5_0",
                                       D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, nullptr))
                      || FAILED(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &vertex)))) {
        return false;
      }
      if (!pixel[mode] && (FAILED(D3DCompile(SHADER, sizeof(SHADER) - 1, nullptr, defines, nullptr, "PS", "ps_5_0",
                                             D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, code.ReleaseAndGetAddressOf(), nullptr))
          || FAILED(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &pixel[mode])))) {
        return false;
      }
    }
    ComPtr<ID3DDeviceContextState> saved;
    immediate->SwapDeviceContextState(state.Get(), &saved);
    const D3D11_VIEWPORT viewport{.Width = float(x), .Height = float(y), .MaxDepth = 1.f};
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->RSSetViewports(1, &viewport);
    context->VSSetShader(vertex.Get(), nullptr, 0);
    context->PSSetShader(pixel[mode].Get(), nullptr, 0);
    context->PSSetShaderResources(0, 1, &source);
    context->OMSetRenderTargets(1, &destination, nullptr);
    context->Draw(3, 0);
    ID3D11ShaderResourceView* empty = nullptr;
    context->PSSetShaderResources(0, 1, &empty);
    context->OMSetRenderTargets(0, nullptr, nullptr);
    immediate->SwapDeviceContextState(saved.Get(), nullptr);
    return true;
  }


  bool Prepare(ID3D11DeviceContext* context, const frame11::Pass& pass, const frame11::Resources& resources,
               UINT render_width, UINT render_height) noexcept {
    const auto& graph = pass.graph;
    const auto& picture = pass.inputs[graph.color];
    const auto& target = pass.outputs[graph.output];
    auto* source = resources.inputs[graph.color].Get();
    if (!source || !resources.outputs[graph.output] || (!graph.camera_event && !pass.compute && !pass.draw.count)) return false;
    // As in PlainDispatch, a predicated command may perform no writes.
    // This constrains substitution only. The pass still supplies its guides.
    ComPtr<ID3D11Predicate> predicate;
    BOOL value = FALSE;
    context->GetPredication(&predicate, &value);
    if (predicate) return false;
    if (!pass.compute && !graph.camera_event) {
      ComPtr<ID3D11RasterizerState> raster;
      context->RSGetState(&raster);
      if (raster) {
        D3D11_RASTERIZER_DESC desc{};
        raster->GetDesc(&desc);
        if (desc.FillMode != D3D11_FILL_SOLID) return false;
        if (desc.ScissorEnable) {
          UINT count = 1;
          D3D11_RECT rect{};
          context->RSGetScissorRects(&count, &rect);
          if (!count || rect.left > 0 || rect.top > 0 || float(rect.right) < pass.viewport.Width - 2.f
              || float(rect.bottom) < pass.viewport.Height - 2.f) return false;
        }
      }
    }
    // DirectPassRefusal: the viewport and active image are rounded independently.
    if (pass.frame.family == frame11::MotionFamily::eCreation && !pass.compute
        && pass.viewport.Width < float(pass.frame.width) && pass.viewport.Height < float(pass.frame.height)
        && (std::abs(pass.viewport.Width - float(render_width)) > 2.f
            || std::abs(pass.viewport.Height - float(render_height)) > 2.f)) return false;
    Transfer mode = COPY;
    // A scale draw still runs its own shader and consumes a view of
    // the same format. The transfer to its RTV is the game's.
    if (!graph.scale_draw && !graph.camera_event && policy::ToneOutput(picture.format, target.format)) {
      const auto encoding = tone.Observe(context, pass, resources);
      if (!tone.proof.Known()) return false;
      const bool srgb = picture.format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB
                        || picture.format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
      if (encoding == policy::PassTone::eDecoded && !srgb) mode = DECODE;
      if (encoding == policy::PassTone::ePlain && srgb) mode = ENCODE;
    }
    if (width != render_width || height != render_height) {
      input.Reset();
      input_view.Reset();
      width = render_width;
      height = render_height;
    }
    if (!input) {
      ComPtr<ID3D11Device> device;
      context->GetDevice(&device);
      D3D11_TEXTURE2D_DESC desc{
          .Width = width, .Height = height, .MipLevels = 1, .ArraySize = 1,
          .Format = DXGI_FORMAT_R16G16B16A16_FLOAT, .SampleDesc = {1, 0},
          .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET | D3D11_BIND_UNORDERED_ACCESS};
      if (FAILED(device->CreateTexture2D(&desc, nullptr, input.ReleaseAndGetAddressOf()))
          || FAILED(device->CreateRenderTargetView(input.Get(), nullptr, input_view.ReleaseAndGetAddressOf()))) {
        input.Reset();
        return false;
      }
    }
    if (picture.format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
      const D3D11_BOX region{0, 0, 0, width, height, 1};
      context->CopySubresourceRegion(input.Get(), 0, 0, 0, 0, source, picture.mip, &region);
      return true;
    }
    // Use the game's typed SRV, including its sRGB and typeless mappings.
    ComPtr<ID3D11ShaderResourceView> view;
    if (graph.camera_event) {
      view = resources.camera_view;
    } else if (pass.compute) {
      context->CSGetShaderResources(picture.slot, 1, &view);
    } else {
      context->PSGetShaderResources(picture.slot, 1, &view);
    }
    return view && Convert(context, view.Get(), input_view.Get(), width, height, mode);
  }

  // The stretching draw can use a different typed view (notably sRGB).
  // Resolve that view here rather than guessing its format at TAA.
  bool Pack(ID3D11DeviceContext* context, ID3D11Texture2D* result, DXGI_FORMAT target,
            UINT x, UINT y, bool readable) noexcept {
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    if (!scratch_read && FAILED(device->CreateShaderResourceView(result, nullptr, &scratch_read))) return false;
    if (target == DXGI_FORMAT_R16G16B16A16_FLOAT) return true;
    if (!packed_view || format != target || packed_width != x || packed_height != y) {
      packed_view.Reset();
      packed_read.Reset();
      const D3D11_TEXTURE2D_DESC desc{
          .Width = x, .Height = y, .MipLevels = 1, .ArraySize = 1,
          .Format = target, .SampleDesc = {1, 0}, .BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE};
      if (FAILED(device->CreateTexture2D(&desc, nullptr, packed.ReleaseAndGetAddressOf()))
          || FAILED(device->CreateRenderTargetView(packed.Get(), nullptr, &packed_view))) return false;
      format = target;
      packed_width = x;
      packed_height = y;
    }
    if (readable && !packed_read && FAILED(device->CreateShaderResourceView(packed.Get(), nullptr, &packed_read))) return false;
    return Convert(context, scratch_read.Get(), packed_view.Get(), x, y, COPY);
  }

  static void Replay(ID3D11DeviceContext* context, const frame11::Pass& pass) noexcept {
    if (pass.compute) {
      context->Dispatch(pass.groups[0], pass.groups[1], pass.groups[2]);
    } else if (pass.draw.indexed) {
      const auto& draw = pass.draw;
      context->DrawIndexedInstanced(draw.count, 1, draw.first, draw.base_vertex, draw.instance);
    } else {
      context->DrawInstanced(pass.draw.count, 1, pass.draw.first, pass.draw.instance);
    }
  }

  bool Commit(ID3D11DeviceContext* context, const frame11::Pass& pass, const frame11::Resources& resources,
              ID3D11Texture2D* result) noexcept {
    const bool stretch = pass.graph.stretch_input < pass.input_count;
    const auto slot = stretch ? 0u : pass.graph.output;
    const auto& target = pass.outputs[slot];
    // live_d3d11.cpp, StretchBinding. The TAA itself has already run. In
    // Dunia the game samples its smaller picture; temporarily bind the
    // full-size result in that slot. A corner pass instead samples only a
    // region, so preserve the draw and replace the picture it produces.
    if (stretch && pass.graph.stretch == frame11::Stretch::RESAMPLE) {
      const auto& read = pass.inputs[pass.graph.stretch_input];
      auto* replacement = resources.camera_view.Get();
      if (!replacement) {
        if (!Pack(context, result, read.format, target.width, target.height, true)) return false;
        replacement = read.format == DXGI_FORMAT_R16G16B16A16_FLOAT ? scratch_read.Get() : packed_read.Get();
      }
      ComPtr<ID3D11ShaderResourceView> original;
      context->PSGetShaderResources(read.slot, 1, &original);
      if (resources.camera_layer) {
        ComPtr<ID3D11RenderTargetView> game;
        ComPtr<ID3D11DepthStencilView> depth;
        context->OMGetRenderTargets(1, &game, &depth);
        context->OMSetRenderTargets(1, resources.camera_layer.GetAddressOf(), nullptr);
        context->PSSetShaderResources(read.slot, 1, &replacement);
        Replay(context, pass);
        context->OMSetRenderTargets(1, game.GetAddressOf(), depth.Get());
      }
      if (resources.camera_overlay) replacement = resources.camera_overlay.Get();
      context->PSSetShaderResources(read.slot, 1, &replacement);
      Replay(context, pass);
      context->PSSetShaderResources(read.slot, 1, original.GetAddressOf());
      return true;
    }
    // D3D11 CopySubresourceRegion does not resolve multisampled targets.
    if (target.samples != 1) return false;
    if (target.format != DXGI_FORMAT_R16G16B16A16_FLOAT) {
      if (!Pack(context, result, target.format, target.width, target.height, false)) return false;
      result = packed.Get();
    }

    // AfterEverything has no pending game command. The camera and its
    // auxiliary targets already ran. Copy only the successful private result.
    if (pass.graph.camera_event) {
      context->CopySubresourceRegion(resources.outputs[slot].Get(), target.subresource, 0, 0, 0, result, 0, nullptr);
      return true;
    }

    // ApplyEffect's side-output rule at the last reversible point. The native
    // immediate context replays the original only once, with its own bindings.
    // No fallible work follows a game write. On any earlier failure ReShade
    // calls the original unchanged, including the game's history and masks.
    bool replay = stretch || pass.output_count > 1 || pass.other_views;
    if (!replay) {
      // PlainDispatch checks the extra UAV registers and stream outputs.
      // Retain the writing command when they are present.
      ComPtr<ID3D11Device> device;
      context->GetDevice(&device);
      constexpr UINT LOW = D3D11_PS_CS_UAV_REGISTER_COUNT;
      constexpr UINT HIGH = D3D11_1_UAV_SLOT_COUNT;
      const UINT limit = (device->GetFeatureLevel() >= D3D_FEATURE_LEVEL_11_1 ? HIGH : LOW);
      ID3D11UnorderedAccessView* views[HIGH]{};
      if (!pass.compute) {
        ComPtr<ID3D11DepthStencilView> depth;
        context->OMGetRenderTargetsAndUnorderedAccessViews(0, nullptr, &depth, 0, limit, views);
        replay = depth != nullptr;
        ID3D11Buffer* streams[D3D11_SO_BUFFER_SLOT_COUNT]{};
        context->SOGetTargets(D3D11_SO_BUFFER_SLOT_COUNT, streams);
        for (auto* stream : streams) {
          if (!stream) continue;
          stream->Release();
          replay = true;
        }
      } else if (limit > LOW) {
        context->CSGetUnorderedAccessViews(LOW, limit - LOW, views);
      }
      for (auto* view : views) {
        if (!view) continue;
        view->Release();
        replay = true;
      }
    }
    if (replay) Replay(context, pass);
    context->CopySubresourceRegion(resources.outputs[slot].Get(), target.subresource, 0, 0, 0, result, 0, nullptr);
    return true;
  }
};

}  // namespace renodx::addons::dlss5::sr::scene_dx11::internal
