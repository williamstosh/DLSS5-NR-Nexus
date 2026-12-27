/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <utility>

#include "../shaders/scene_ue4_view_dx11.h"

namespace renodx::addons::dlss5::sr::scene_dx11::internal {

inline constexpr char GATE[] = R"hlsl(
cbuffer Control : register(b2) {
  uint2 size;
  uint reset;
  uint eligible;
  float2 lastPhase;
  float cpuExposure;
  uint gpuExposure;
  uint2 outputSize;
  uint inferredLayout;
};
RWBuffer<uint> commands : register(u0);

[numthreads(1, 1, 1)]
void main() {
  // The same ordered GPU stream carries the previous gate and exposure.
  // Never expose a result using rejected history while the CPU receipt
  // is in flight. Only an explicit NGX reset lets the chain restart.
  bool allowed = reset || commands[0] != 0;
  float previous = gpuExposure ? asfloat(commands[3]) : cpuExposure;
  bool known = ValidCamera(size) && (!inferredLayout || ValidEngineView());
  bool valid = known && eligible && cameraCut == 0 && allowed && previous > 0
      && all(abs(temporalJitter.zw * float2(0.5, -0.5) * size - lastPhase) < 1e-5)
      && abs(previous * historyScale - exposure.y) <= 1e-5 * exposure.y;
  // TAAU reads at the active render extent but both writers cover every
  // group of the full-size history. Encode the input extent in the receipt.
  uint3 groups = uint3((outputSize + 7) / 8, 1);
  commands[0] = valid ? groups.x : 0;
  commands[1] = valid ? groups.y : 0;
  commands[2] = valid ? groups.z : 0;
  commands[3] = known ? asuint(exposure.y) : 0;
  commands[4] = valid ? 0 : groups.x;
  commands[5] = valid ? 0 : groups.y;
  commands[6] = valid ? 0 : groups.z;
  commands[7] = size.x | (size.y << 16);
}
)hlsl";

// One per stream. A failed or skipped SDK call forces the next request to
// reset, even if its prepared arguments would have selected a DLAA result.
class Gate {
 public:
  struct Control {
    uint32_t width, height, reset, eligible;
    float last_x, last_y, cpu_exposure;
    uint32_t gpu_exposure;
    uint32_t output_width, output_height;
    uint32_t inferred_layout = 0, packed_globals = 0;
  };
  static_assert(sizeof(Control) == 48);

  void Skip() noexcept { prepared_ = false; }

  ID3D11Buffer* Prepare(ID3D11DeviceContext* context, Control control) noexcept {
    const bool prior = std::exchange(prepared_, false);
    if (!context || !control.width || !control.height || control.width > control.output_width
        || control.height > control.output_height || control.output_width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION
        || control.output_height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || control.packed_globals > 1
        || !Initialize(context, control.packed_globals)) return nullptr;
    control.gpu_exposure = prior && control.cpu_exposure == 0.f;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext1> ranged;
    if (FAILED(context->QueryInterface(IID_PPV_ARGS(&ranged)))) return nullptr;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> output;
    Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
    UINT first = 0, count = 0;
    context->CSGetShader(&shader, nullptr, nullptr);
    context->CSGetUnorderedAccessViews(0, 1, &output);
    ranged->CSGetConstantBuffers1(2, 1, &buffer, &first, &count);
    if (!shader || !output) return nullptr;
    context->UpdateSubresource(control_.Get(), 0, nullptr, &control, 0, 0);
    context->CSSetConstantBuffers(2, 1, control_.GetAddressOf());
    context->CSSetUnorderedAccessViews(0, 1, view_.GetAddressOf(), nullptr);
    context->CSSetShader(shaders_[control.packed_globals].Get(), nullptr, 0);
    context->Dispatch(1, 1, 1);
    context->CSSetShader(shader.Get(), nullptr, 0);
    context->CSSetUnorderedAccessViews(0, 1, output.GetAddressOf(), nullptr);
    if (buffer) {
      ranged->CSSetConstantBuffers1(2, 1, buffer.GetAddressOf(), &first, &count);
    } else {
      context->CSSetConstantBuffers(2, 1, buffer.GetAddressOf());
    }
    prepared_ = true;
    // The first GPU-only exposure after a gap can seed the next gate but
    // cannot select DLSS this frame. Leave the original dispatch intact.
    return (prior || control.cpu_exposure > 0.f) ? arguments_.Get() : nullptr;
  }

 private:
  bool Initialize(ID3D11DeviceContext* context, uint32_t packed) noexcept {
    if (shaders_[packed]) return true;
    using scene_feed::dx11::ue4::internal::GPU_VIEW;
    std::array<char, sizeof(GPU_VIEW) + sizeof(GATE) - 1> program;
    std::memcpy(program.data(), GPU_VIEW, sizeof(GPU_VIEW) - 1);
    std::memcpy(program.data() + sizeof(GPU_VIEW) - 1, GATE, sizeof(GATE));
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    // Specialize both the gate and decoder. Declaring c28 on the short
    // permutation would exceed a correctly bound 26-register b0.
    const D3D_SHADER_MACRO macros[]{{"PACKED_GLOBALS", packed ? "1" : "0"}, {nullptr, nullptr}};
    Microsoft::WRL::ComPtr<ID3DBlob> code;
    if (FAILED(D3DCompile(program.data(), program.size() - 1, "scene_gate_dx11", macros, nullptr,
                          "main", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, nullptr))) return false;
    if (!control_ && !CreateBuffers(device.Get())) return false;
    return SUCCEEDED(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shaders_[packed]));
  }

  bool CreateBuffers(ID3D11Device* device) noexcept {
    D3D11_BUFFER_DESC desc{.ByteWidth = 32, .BindFlags = D3D11_BIND_UNORDERED_ACCESS,
                           .MiscFlags = D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS};
    const uint32_t zero[8]{};
    const D3D11_SUBRESOURCE_DATA data{zero};
    D3D11_UNORDERED_ACCESS_VIEW_DESC view{.Format = DXGI_FORMAT_R32_UINT, .ViewDimension = D3D11_UAV_DIMENSION_BUFFER};
    view.Buffer.NumElements = 8;
    if (FAILED(device->CreateBuffer(&desc, &data, arguments_.ReleaseAndGetAddressOf()))
        || FAILED(device->CreateUnorderedAccessView(arguments_.Get(), &view, view_.ReleaseAndGetAddressOf()))) return false;
    desc = {.ByteWidth = sizeof(Control), .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
    return SUCCEEDED(device->CreateBuffer(&desc, nullptr, control_.ReleaseAndGetAddressOf()));
  }

  Microsoft::WRL::ComPtr<ID3D11Buffer> arguments_, control_;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> view_;
  std::array<Microsoft::WRL::ComPtr<ID3D11ComputeShader>, 2> shaders_;
  bool prepared_ = false;
};

}  // namespace renodx::addons::dlss5::sr::scene_dx11::internal
