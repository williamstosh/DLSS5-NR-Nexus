/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d10_1.h>
#include <wrl/client.h>

#include "source_depth.hpp"

namespace nr::test::source {

class Dx10DepthScene : public DepthScene {
 public:
  void ReleaseView(ID3D10Device* device) {
    device->OMSetRenderTargets(0, nullptr, nullptr);
    view_.Reset();
  }

  static constexpr UINT BindFlags(D3D10_FEATURE_LEVEL1 level, UINT count) {
    // FL10_0 can rasterize into a multisampled depth target but cannot
    // sample its depth. Keep this case independent of shader input support.
    if (level == D3D10_FEATURE_LEVEL_10_0 && count > 1) return D3D10_BIND_DEPTH_STENCIL;
    return D3D10_BIND_DEPTH_STENCIL | D3D10_BIND_SHADER_RESOURCE;
  }

  static Microsoft::WRL::ComPtr<ID3DBlob> CompileFields() {
    static constexpr char SOURCE[] =
#include "scene_fields_hlsl.inc"
        ;
    const D3D_SHADER_MACRO defines[] = {{"SOURCE_DX10", "1"}, {nullptr, nullptr}};
    Microsoft::WRL::ComPtr<ID3DBlob> code, errors;
    const auto hr = D3DCompile(SOURCE, sizeof(SOURCE) - 1, "scene_fields", defines, nullptr, "main", "ps_4_0",
                               D3DCOMPILE_ENABLE_STRICTNESS, 0, &code, &errors);
    if (FAILED(hr) && errors) std::fputs(static_cast<const char*>(errors->GetBufferPointer()), stderr);
    CheckHr(hr, "Compile DX10 scene fields");
    return code;
  }

  void Resize(ID3D10Device* device, Size size, const DepthSchedule& schedule, D3D10_FEATURE_LEVEL1 level,
              DXGI_FORMAT scene_color = DXGI_FORMAT_UNKNOWN) {
    const bool fields = scene_color != DXGI_FORMAT_UNKNOWN;
    if (!shader_) {
      const auto code = Compile(false, schedule.reversed, schedule.camera, "vs_4_0", false, fields);
      CheckHr(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), &shader_),
              "CreateVertexShader(DX10 depth)");
      const D3D10_BUFFER_DESC buffer{.ByteWidth = 16, .Usage = D3D10_USAGE_DEFAULT,
                                     .BindFlags = D3D10_BIND_CONSTANT_BUFFER};
      CheckHr(device->CreateBuffer(&buffer, nullptr, &bounds_), "CreateBuffer(DX10 depth)");
      if (schedule.camera) {
        auto camera_desc = buffer;
        camera_desc.ByteWidth = static_cast<UINT>(sizeof(Camera));
        CheckHr(device->CreateBuffer(&camera_desc, nullptr, &camera_), "CreateBuffer(depth camera)");
      }
      if (fields) {
        const auto ps = CompileFields();
        CheckHr(device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), &material_), "DX10 fields PS");
        auto scene_desc = buffer;
        scene_desc.ByteWidth = 8 * sizeof(uint32_t);
        CheckHr(device->CreateBuffer(&scene_desc, nullptr, &constants_), "DX10 fields constants");
        if (schedule.camera && schedule.gap_frames) {
          // Keep drawing the same moving geometry when the DSV and VS camera are absent.
          const auto vs = Compile(false, schedule.reversed, false, "vs_4_0", false, true);
          CheckHr(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), &gap_), "DX10 gap VS");
        }
      }
      constexpr D3D10_DEPTH_STENCILOP_DESC keep{D3D10_STENCIL_OP_KEEP, D3D10_STENCIL_OP_KEEP,
                                                D3D10_STENCIL_OP_KEEP, D3D10_COMPARISON_ALWAYS};
      const D3D10_DEPTH_STENCIL_DESC state{
          .DepthEnable = TRUE, .DepthWriteMask = D3D10_DEPTH_WRITE_MASK_ALL,
          .DepthFunc = schedule.reversed ? D3D10_COMPARISON_GREATER : D3D10_COMPARISON_LESS,
          .StencilReadMask = D3D10_DEFAULT_STENCIL_READ_MASK, .StencilWriteMask = D3D10_DEFAULT_STENCIL_WRITE_MASK,
          .FrontFace = keep, .BackFace = keep};
      CheckHr(device->CreateDepthStencilState(&state, &state_), "CreateDepthStencilState(DX10 depth)");
      const D3D10_RASTERIZER_DESC raster{.FillMode = D3D10_FILL_SOLID, .CullMode = D3D10_CULL_NONE,
          .DepthClipEnable = TRUE, .ScissorEnable = fields, .MultisampleEnable = schedule.SampleCount() > 1};
      CheckHr(device->CreateRasterizerState(&raster, &raster_), "CreateRasterizerState(DX10 depth)");
    }
    if (fields) {
      D3D10_TEXTURE2D_DESC image{.Width = size.width, .Height = size.height, .MipLevels = 1, .ArraySize = 1,
                                 .Format = scene_color, .SampleDesc = {.Count = 1}, .Usage = D3D10_USAGE_DEFAULT,
                                 .BindFlags = D3D10_BIND_SHADER_RESOURCE};
      CheckHr(device->CreateTexture2D(&image, nullptr, upload_.ReleaseAndGetAddressOf()), "DX10 fields upload");
      CheckHr(device->CreateShaderResourceView(upload_.Get(), nullptr, source_.ReleaseAndGetAddressOf()), "DX10 fields SRV");
      image.Format = DXGI_FORMAT_R32G32_FLOAT;
      image.BindFlags |= D3D10_BIND_RENDER_TARGET;
      Microsoft::WRL::ComPtr<ID3D10Texture2D> velocity;
      CheckHr(device->CreateTexture2D(&image, nullptr, &velocity), "DX10 motion");
      CheckHr(device->CreateRenderTargetView(velocity.Get(), nullptr, motion_.ReleaseAndGetAddressOf()), "DX10 motion RTV");
      D3D10_RENDER_TARGET_VIEW_DESC actual{};
      motion_->GetDesc(&actual);
      motion_format = actual.Format;
      Check(motion_format == image.Format, "unexpected DX10 motion target format");
      reset_ = true;
    }
    if (!schedule.enabled) return;
    const auto count = schedule.SampleCount();
    if (count > 1) {
      UINT levels = 0;
      CheckHr(device->CheckMultisampleQualityLevels(DXGI_FORMAT_D24_UNORM_S8_UINT, count, &levels),
              "CheckMultisampleQualityLevels(DX10 D24)");
      Check(levels != 0, "unsupported DX10 D24 sample count");
    }
    // Only the depth-only path can bind a multisampled DSV beside a single-sample swap chain.
    const D3D10_TEXTURE2D_DESC desc{
        .Width = size.width, .Height = size.height, .MipLevels = 1, .ArraySize = 1, .Format = DXGI_FORMAT_R24G8_TYPELESS,
        .SampleDesc = {.Count = count}, .Usage = D3D10_USAGE_DEFAULT,
        .BindFlags = BindFlags(level, count)};
    Microsoft::WRL::ComPtr<ID3D10Texture2D> texture;
    CheckHr(device->CreateTexture2D(&desc, nullptr, &texture), "CreateTexture2D(DX10 depth)");
    const D3D10_DEPTH_STENCIL_VIEW_DESC dsv{.Format = DXGI_FORMAT_D24_UNORM_S8_UINT,
        .ViewDimension = count == 1 ? D3D10_DSV_DIMENSION_TEXTURE2D : D3D10_DSV_DIMENSION_TEXTURE2DMS};
    CheckHr(device->CreateDepthStencilView(texture.Get(), &dsv, &view_), "CreateDepthStencilView(DX10 depth)");
    D3D10_TEXTURE2D_DESC actual{};
    D3D10_DEPTH_STENCIL_VIEW_DESC slice{};
    texture->GetDesc(&actual);
    view_->GetDesc(&slice);
    Check(actual.Width == size.width && actual.Height == size.height && actual.Format == desc.Format
              && actual.SampleDesc.Count == count && !actual.SampleDesc.Quality && actual.MipLevels == 1
              && actual.ArraySize == 1 && slice.Format == dsv.Format && slice.ViewDimension == dsv.ViewDimension
              && (count != 1 || !slice.Texture2D.MipSlice), "unexpected DX10 depth surface");
    samples = actual.SampleDesc.Count;
    bind_flags = actual.BindFlags;
    ++generation;
  }

  void Draw(ID3D10Device* device, Size size, Pattern::Box box, const DepthSchedule& schedule, uint32_t frame,
            ID3D10Texture2D* target = nullptr, const void* pixels = nullptr, UINT pitch = 0, uint32_t pan = 0) {
    auto* expected = schedule.DrawAt(frame) ? view_.Get() : nullptr;
    Microsoft::WRL::ComPtr<ID3D10RenderTargetView> color;
    if (target) {
      CheckHr(device->CreateRenderTargetView(target, nullptr, &color), "DX10 scene RTV");
      ID3D10RenderTargetView* views[]{color.Get(), motion_.Get()};
      device->OMSetRenderTargets(2, views, expected);
      device->UpdateSubresource(upload_.Get(), 0, nullptr, pixels, pitch, 0);
      const uint32_t args[]{size.width, size.height, pan, box.left, previous_left_,
                            !reset_ && pan == previous_pan_ + 1u ? 1u : 0u, schedule.camera ? 1u : 0u,
                            schedule.reversed ? 1u : 0u};
      device->UpdateSubresource(constants_.Get(), 0, nullptr, args, 0, 0);
      device->PSSetConstantBuffers(1, 1, constants_.GetAddressOf());
      device->PSSetShaderResources(0, 1, source_.GetAddressOf());
    } else {
      device->OMSetRenderTargets(0, nullptr, expected);
    }
    if (expected || target) {
      const D3D10_VIEWPORT viewport{0, 0, size.width, size.height, 0.f, 1.f};
      const auto bounds = Bounds(size, box, schedule.camera && expected);
      device->UpdateSubresource(bounds_.Get(), 0, nullptr, bounds.data(), 0, 0);
      device->IASetInputLayout(nullptr);
      device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
      device->VSSetShader(!expected && gap_ ? gap_.Get() : shader_.Get());
      device->VSSetConstantBuffers(0, 1, bounds_.GetAddressOf());
      if (camera_ && expected) {
        BindCamera(device, camera_.Get(), size, box, schedule.reversed);
      } else if (camera_) {
        ID3D10Buffer* empty = nullptr;
        device->VSSetConstantBuffers(1, 1, &empty);
      }
      device->PSSetShader(material_.Get());
      device->RSSetState(raster_.Get());
      device->RSSetViewports(1, &viewport);
      device->OMSetDepthStencilState(state_.Get(), 0);
      if (expected) {
        device->ClearDepthStencilView(expected, D3D10_CLEAR_DEPTH | D3D10_CLEAR_STENCIL, schedule.reversed ? 0.f : 1.f, 0);
      }
      if (target) {
        // Disjoint strips keep both attachments on the same full viewport.
        const auto width = static_cast<LONG>(size.width), height = static_cast<LONG>(size.height);
        for (LONG i = 0; i < 12; ++i) {
          const D3D10_RECT strip{width * i / 12, 0, width * (i + 1) / 12, height};
          device->RSSetScissorRects(1, &strip);
          device->DrawInstanced(4, 2, 0, 0);
        }
        Microsoft::WRL::ComPtr<ID3D10RenderTargetView> actual_color, actual_motion;
        ID3D10RenderTargetView* views[2]{};
        device->OMGetRenderTargets(2, views, nullptr);
        actual_color.Attach(views[0]);
        actual_motion.Attach(views[1]);
        Check(actual_color.Get() == color.Get() && actual_motion.Get() == motion_.Get(), "missing DX10 scene MRT");
        ID3D10ShaderResourceView* empty = nullptr;
        device->PSSetShaderResources(0, 1, &empty);
        device->OMSetRenderTargets(0, nullptr, expected);
        ++counts.frames;
        counts.resets += reset_;
        reset_ = false;
        previous_left_ = box.left;
        previous_pan_ = pan;
      } else {
        device->DrawInstanced(4, 2, 0, 0);
      }
    }
    Microsoft::WRL::ComPtr<ID3D10DepthStencilView> actual;
    device->OMGetRenderTargets(0, nullptr, &actual);
    Check(actual.Get() == expected, "unexpected DX10 DSV before Present");
    bound = actual != nullptr;
  }

  UINT bind_flags = 0;
  SceneFieldCounts counts;

 private:
  Microsoft::WRL::ComPtr<ID3D10DepthStencilView> view_;
  Microsoft::WRL::ComPtr<ID3D10DepthStencilState> state_;
  Microsoft::WRL::ComPtr<ID3D10RasterizerState> raster_;
  Microsoft::WRL::ComPtr<ID3D10VertexShader> shader_;
  Microsoft::WRL::ComPtr<ID3D10Buffer> bounds_;
  Microsoft::WRL::ComPtr<ID3D10Buffer> camera_;
  Microsoft::WRL::ComPtr<ID3D10Buffer> constants_;
  Microsoft::WRL::ComPtr<ID3D10PixelShader> material_;
  Microsoft::WRL::ComPtr<ID3D10VertexShader> gap_;
  Microsoft::WRL::ComPtr<ID3D10Texture2D> upload_;
  Microsoft::WRL::ComPtr<ID3D10ShaderResourceView> source_;
  Microsoft::WRL::ComPtr<ID3D10RenderTargetView> motion_;
  uint32_t previous_left_ = 0, previous_pan_ = 0;
  bool reset_ = true;
};

}  // namespace nr::test::source
