/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3dcompiler.h>

#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "temporal/scene_ue4_dx11.hpp"

namespace renodx::addons::dlss5::scene_feed::dx11::ue4::test {

// Synthetic pass metadata, a no-op shader and real D3D11 views. No game code
// or captured data is needed to exercise the decoder and the SR transaction.
struct Fixture {
  Pass pass{};
  Resources resources{};
  ComPtr<ID3D11DeviceContext> context;
  ComPtr<ID3D11ComputeShader> shader;
  std::array<ComPtr<ID3D11ShaderResourceView>, 6> srvs;
  ComPtr<ID3D11UnorderedAccessView> output;
  ComPtr<ID3D11Buffer> globals, view;

  void UseGpuView() {
    resources.constants_valid = resources.view_valid = false;
    D3D11_BUFFER_DESC desc{};
    globals->GetDesc(&desc);
    resources.view_bound = true;
    resources.globals_valid = desc.ByteWidth >= sizeof(resources.globals);
    resources.globals_bytes = resources.globals_size = desc.ByteWidth;
    resources.globals_valid_bytes = std::min<UINT>(desc.ByteWidth, sizeof(resources.globals));
    resources.globals_offset = 0;
    resources.globals_buffer = globals;
    resources.view_bytes = resources.view_size = sizeof(resources.view);
    resources.view_offset = 0;
    resources.view_buffer = view;
  }

  void UseCpuView() {
    UseGpuView();
    resources.view_valid = true;
    resources.constants_valid = resources.globals_valid;
  }

  void Bind() {
    context->UpdateSubresource(globals.Get(), 0, nullptr, resources.globals.data(), 0, 0);
    context->UpdateSubresource(view.Get(), 0, nullptr, resources.view.data(), 0, 0);
    ID3D11Buffer* buffers[]{globals.Get(), view.Get()};
    context->CSSetConstantBuffers(0, 2, buffers);
    context->CSSetShader(shader.Get(), nullptr, 0);
    context->CSSetUnorderedAccessViews(0, 1, output.GetAddressOf(), nullptr);
    for (UINT i = 0; i < srvs.size(); ++i) {
      context->CSSetShaderResources(i, 1, srvs[i].GetAddressOf());
    }
  }

  // Generate the normalized kernel directly in image coordinates, without
  // using the decoder's ratios or copying game constant buffers.
  void PackGaussian(float alpha = 2.29f) {
    std::array<float, 2> jitter;
    std::memcpy(jitter.data(), resources.view.data() + 126 * 16, sizeof(jitter));
    const float x = jitter[0] * pass.graph.width * .5f;
    const float y = jitter[1] * pass.graph.height * -.5f;
    const auto weight = [&](float u, float v) {
      return std::exp(-alpha * ((u - x) * (u - x) + (v - y) * (v - y)));
    };
    const std::array cross{weight(0, -1), weight(-1, 0), weight(0, 0), weight(1, 0), weight(0, 1)};
    float sum = 0;
    for (float value : cross) sum += value;
    auto* globals = resources.globals.data();
    for (size_t i = 0; i < cross.size(); ++i) {
      const float normalized = cross[i] / sum;
      std::memcpy(globals + (10 + i) * 16, &normalized, sizeof(normalized));
    }
    // The allocation may contain poison beyond the shader declaration.
    std::memset(globals + 26 * 16, 0xff, 3 * 16);
    std::memcpy(resources.view.data() + 132 * 16, globals + 19 * 16, 16);
    Bind();
  }

  bool Advance(float pre_exposure = 1.f) {
    const auto history = pass.input_count - 1;
    ID3D11ShaderResourceView* empty_srv = nullptr;
    ID3D11UnorderedAccessView* empty_uav = nullptr;
    context->CSSetShaderResources(history, 1, &empty_srv);
    context->CSSetUnorderedAccessViews(0, 1, &empty_uav, nullptr);
    std::swap(resources.inputs[history], resources.outputs[0]);
    std::swap(pass.inputs[history].id, pass.outputs[0].id);
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    if (FAILED(device->CreateShaderResourceView(resources.inputs[history].Get(), nullptr,
                                                srvs[history].ReleaseAndGetAddressOf()))
        || FAILED(device->CreateUnorderedAccessView(resources.outputs[0].Get(), nullptr, output.ReleaseAndGetAddressOf()))) {
      return false;
    }
    ++pass.frame.sequence;
    LARGE_INTEGER frequency{};
    if (!QueryPerformanceFrequency(&frequency)) return false;
    pass.qpc += frequency.QuadPart / 60;
    auto* jitter = resources.view.data() + 126 * 16;
    std::memcpy(jitter + 8, jitter, 8);
    float render_width = 0;
    std::memcpy(&render_width, resources.globals.data() + 27 * 16, sizeof(render_width));
    if (pass.graph.width) render_width = static_cast<float>(pass.graph.width);
    const float x = (pass.frame.sequence % 2 ? .5f : -.5f) / render_width;
    for (const size_t reg : {30u, 126u}) {
      std::memcpy(resources.view.data() + 16 * reg, &x, sizeof(x));
    }
    const std::array jitter_pixels{x * render_width * .5f, -.5f};
    std::memcpy(resources.globals.data() + 28 * 16, jitter_pixels.data(), sizeof(jitter_pixels));
    auto* exposure = resources.view.data() + 135 * 16 + 4;
    float previous = 0.f;
    std::memcpy(&previous, exposure, sizeof(previous));
    if (!(previous > 0.f && pre_exposure > 0.f)) return false;
    const std::array multipliers{pre_exposure, 1.f / pre_exposure};
    std::memcpy(exposure, multipliers.data(), sizeof(multipliers));
    const float history_scale = pre_exposure / previous;
    std::memcpy(resources.globals.data(), &history_scale, sizeof(history_scale));
    const float sentinel[]{2, 2, 2, 2};
    context->ClearUnorderedAccessViewFloat(output.Get(), sentinel);
    Bind();
    return true;
  }

  bool SetupTaau(ID3D11DeviceContext* immediate, uint32_t width, uint32_t height,
                 uint32_t output_width, uint32_t output_height) {
    return width < output_width && height < output_height
        && Setup(immediate, width, height, {}, output_width, output_height);
  }

  // Exercise the real declaration parser with original synthetic bytecode.
  // The graph evidence is supplied separately by the discovery tests.
  bool SetupEngine(ID3D11DeviceContext* immediate, bool stencil, bool upscale, UINT view_registers = 145,
                   bool packed = false) {
    constexpr UINT W = 32, H = 24;
    if (!(upscale ? SetupTaau(immediate, W, H, W * 2, H * 2) : Setup(immediate, W, H))) return false;
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    if (!stencil) {
      pass.input_count = 5;
      pass.inputs[4] = std::exchange(pass.inputs[5], {});
      pass.inputs[4].slot = 4;
      resources.inputs[4] = std::move(resources.inputs[5]);
      srvs[4] = std::move(srvs[5]);
    }
    if (!stencil || packed) {
      const auto replace = [&](UINT slot, DXGI_FORMAT format, const void* data, UINT pitch) {
        D3D11_TEXTURE2D_DESC desc{};
        resources.inputs[slot]->GetDesc(&desc);
        desc.Format = format;
        const D3D11_SUBRESOURCE_DATA initial{data, pitch};
        auto& texture = resources.inputs[slot];
        ComPtr<ID3D11Texture2D> read;
        return SUCCEEDED(device->CreateTexture2D(&desc, &initial, texture.ReleaseAndGetAddressOf()))
            && SUCCEEDED(device->CreateShaderResourceView(texture.Get(), nullptr, srvs[slot].ReleaseAndGetAddressOf()))
            && dx11::internal::ReadSurface(srvs[slot].Get(), pass.frame, slot, 0, format, &pass.inputs[slot], &read);
      };
      const std::vector<uint64_t> white(W * H, 0x3c003c003c003c00ull);
      const std::vector<uint32_t> clear(W * H);
      if (!replace(1, DXGI_FORMAT_R16G16B16A16_FLOAT, white.data(), W * 8)
          || (!stencil && !replace(3, DXGI_FORMAT_R16G16_UNORM, clear.data(), W * 4))) return false;
    }
    constexpr char source[] = R"hlsl(
      Texture2D<float4> adaptation : register(t0);
      Texture2D<float4> color : register(t1);
      Texture2D<float> depth : register(t2);
      Texture2D<float2> velocity : register(t3);
#if STENCIL
      Texture2D<uint2> stencilPlane : register(t4);
      Texture2D<float4> history : register(t5);
#else
      Texture2D<float4> history : register(t4);
#endif
      cbuffer TemporalParams : register(b0) { float4 a : packoffset(LAST_GLOBAL_REGISTER); }
      cbuffer ViewParams : register(b1) { float4 b : packoffset(LAST_VIEW_REGISTER); }
      RWTexture2D<float4> output : register(u0);
      [numthreads(8,8,1)]
      void main(uint3 id : SV_DispatchThreadID) {
        float4 value = color[id.xy] + history[id.xy] + adaptation[uint2(0,0)] + depth[id.xy] + a + b;
        value.xy += velocity[id.xy];
#if STENCIL
        value.xy += stencilPlane[id.xy];
#endif
        output[id.xy] = value;
      }
    )hlsl";
    const auto last = "c" + std::to_string(view_registers - 1);
    const D3D_SHADER_MACRO definitions[]{{"STENCIL", stencil ? "1" : "0"}, {"LAST_VIEW_REGISTER", last.c_str()},
                                         {"LAST_GLOBAL_REGISTER", packed ? "c25" : "c28"}, {nullptr, nullptr}};
    ComPtr<ID3DBlob> code, errors;
    if (FAILED(D3DCompile(source, sizeof(source) - 1, nullptr, definitions, nullptr, "main", "cs_5_0",
                          0, 0, &code, &errors))) {
      if (errors) std::fwrite(errors->GetBufferPointer(), 1, errors->GetBufferSize(), stderr);
      return false;
    }
    if (FAILED(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
                                            shader.ReleaseAndGetAddressOf()))) return false;
    dx11::internal::TagShader(shader.Get(), code->GetBufferPointer(), code->GetBufferSize(), true);
    UINT bytes = sizeof(pass.shader);
    if (FAILED(shader->GetPrivateData(dx11::internal::SHADER_KEY, &bytes, &pass.shader))
        || bytes != sizeof(pass.shader)) return false;
    pass.graph = {.temporal = true, .accepted = true, .layout = stencil ? 2u : 1u,
                  .color = 1, .depth = 2, .motion = 3, .history = pass.input_count - 1, .output = 0,
                  .width = W, .height = H, .depth_draws = 4, .motion_draws = 2};
    Bind();
    return true;
  }

  bool Setup(ID3D11DeviceContext* immediate, uint32_t width = 32, uint32_t height = 24,
             std::span<const uint64_t> depth_samples = {}, uint32_t output_width = 0, uint32_t output_height = 0) {
    const bool taau = output_width != 0;
    if (!taau) {
      output_width = width;
      output_height = height;
    }
    if (!immediate || width < 2 || height < 2 || output_width < width || output_height < height) return false;
    context = immediate;
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    pass = {.frame = {.sequence = 1, .epoch = 1, .width = output_width, .height = output_height},
            .qpc = 1, .index = 1, .compute = true,
            .shader = {.crc32 = taau ? TAAU_SHADER_CRC32 : SHADER_CRC32,
                       .size = taau ? TAAU_SHADER_BYTES : SHADER_BYTES, .threads = {8, 8, 1},
                       .textures = 0x3f, .buffers = 3, .reflected = true},
            .groups = {(output_width + 7) / 8, (output_height + 7) / 8, 1},
            .input_count = 6, .output_count = 1, .colors = 2, .depths = 1, .motions = 1};
    const char source[] = "[numthreads(8,8,1)] void main() {}";
    ComPtr<ID3DBlob> code;
    if (FAILED(D3DCompile(source, sizeof(source) - 1, nullptr, nullptr, nullptr, "main", "cs_5_0", 0, 0, &code, nullptr))
        || FAILED(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader))
        || FAILED(shader->SetPrivateData(dx11::internal::SHADER_KEY, sizeof(pass.shader), &pass.shader))) return false;

    constexpr DXGI_FORMAT formats[]{
        DXGI_FORMAT_R32G32B32A32_FLOAT, DXGI_FORMAT_R11G11B10_FLOAT, DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS,
        DXGI_FORMAT_R16G16B16A16_UNORM, DXGI_FORMAT_X32_TYPELESS_G8X24_UINT, DXGI_FORMAT_R16G16B16A16_FLOAT};
    D3D11_TEXTURE2D_DESC desc{.MipLevels = 1, .ArraySize = 1, .SampleDesc = {1, 0}};
    const size_t pixels = size_t(width) * height;
    if (!depth_samples.empty() && depth_samples.size() != pixels) return false;
    const std::vector<uint64_t> depth(depth_samples.empty() ? pixels : 0, std::bit_cast<uint32_t>(0.25f));
    const std::vector<uint64_t> clear(size_t(output_width) * output_height, 0);
    const std::vector<uint32_t> white(pixels, 0x781e03c0u);
    const float exposure[4]{1, 1, 1, 1};
    for (uint32_t slot = 0; slot < 6; ++slot) {
      auto& texture = resources.inputs[slot];
      if (slot == 4) {
        texture = resources.inputs[2];
      } else {
        desc.Width = (slot == 0 ? 1u : width);
        desc.Height = (slot == 0 ? 1u : height);
        desc.Format = (slot == 2 ? DXGI_FORMAT_R32G8X24_TYPELESS : formats[slot]);
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (slot == 5) {
          desc.Width = output_width;
          desc.Height = output_height;
          desc.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;
        }
        D3D11_SUBRESOURCE_DATA initial{clear.data(), desc.Width * 8};
        if (slot == 0) {
          initial = {exposure, 16};
        }
        if (slot == 1) {
          initial = {white.data(), width * 4};
        }
        if (slot == 2) {
          desc.BindFlags |= D3D11_BIND_DEPTH_STENCIL;
          initial = {(depth_samples.empty() ? depth.data() : depth_samples.data()), width * 8};
        }
        if (FAILED(device->CreateTexture2D(&desc, &initial, &texture))) return false;
      }
      D3D11_SHADER_RESOURCE_VIEW_DESC srv{.Format = formats[slot], .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D};
      srv.Texture2D.MipLevels = 1;
      if (FAILED(device->CreateShaderResourceView(texture.Get(), &srv, &srvs[slot]))) return false;
      ComPtr<ID3D11Texture2D> read;
      if (!dx11::internal::ReadSurface(srvs[slot].Get(), pass.frame, slot, 0, formats[slot],
                                      &pass.inputs[slot], &read)) return false;
    }
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &resources.outputs[0]))
        || FAILED(device->CreateUnorderedAccessView(resources.outputs[0].Get(), nullptr, &output))) return false;
    ComPtr<ID3D11Texture2D> read;
    if (!dx11::internal::ReadSurface(output.Get(), pass.frame, 0, 0, desc.Format, &pass.outputs[0], &read)) return false;
    const float sentinel[]{2, 2, 2, 2};
    context->ClearUnorderedAccessViewFloat(output.Get(), sentinel);

    const auto set_register = [](auto* bytes, size_t index, std::array<float, 4> value) {
      std::memcpy(bytes->data() + index * 16, value.data(), 16);
    };
    const float w = static_cast<float>(width);
    const float h = static_cast<float>(height);
    const std::array<float, 4> size{w, h, 1 / w, 1 / h};
    set_register(&resources.globals, 0, {1, 0, 0, 0});
    set_register(&resources.globals, 19, size);
    const std::array input_bounds{0u, 0u, width - 1, height - 1};
    std::memcpy(resources.globals.data() + 20 * 16, input_bounds.data(), sizeof(input_bounds));
    const float ow = static_cast<float>(output_width);
    const float oh = static_cast<float>(output_height);
    set_register(&resources.globals, 21, {ow, oh, 1 / ow, 1 / oh});
    set_register(&resources.globals, 22, {.5f / ow, .5f / oh, 1 - .5f / ow, 1 - .5f / oh});
    set_register(&resources.globals, 23, {ow, oh, 1 / ow, 1 / oh});
    set_register(&resources.globals, 24, {0, 0, ow, oh});
    set_register(&resources.globals, 27, size);
    set_register(&resources.globals, 28, {.25f, -.5f, w / ow, ow / w});
    for (size_t row : {28u, 32u}) {
      set_register(&resources.view, row, {1, 0, 0, 0});
      set_register(&resources.view, row + 1, {0, w / h, 0, 0});
      set_register(&resources.view, row + 2, {0, 0, 0, 1});
      set_register(&resources.view, row + 3, {0, 0, 1, 0});
    }
    set_register(&resources.view, 30, {.5f / w, 1.f / h, 0, 1});
    set_register(&resources.view, 122, {1, 0, 0, 0});
    set_register(&resources.view, 123, {0, 1, 0, 0});
    set_register(&resources.view, 124, {.25f, -.5f, 1, 0});
    set_register(&resources.view, 125, {0, 0, 0, 1});
    set_register(&resources.view, 126, {.5f / w, 1.f / h, 0, 0});
    set_register(&resources.view, 130, size);
    set_register(&resources.view, 135, {0, 1, 1, 0});
    D3D11_BUFFER_DESC buffer{.ByteWidth = sizeof(resources.globals), .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
    if (FAILED(device->CreateBuffer(&buffer, nullptr, &globals))) return false;
    buffer.ByteWidth = sizeof(resources.view);
    if (FAILED(device->CreateBuffer(&buffer, nullptr, &view))) return false;
    UseCpuView();
    Bind();
    return true;
  }
};

}  // namespace renodx::addons::dlss5::scene_feed::dx11::ue4::test
