/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <array>
#include <climits>
#include <cstdint>
#include <initializer_list>
#include <utility>

namespace renodx::addons::dlss5::temporal_backend::vfg {
using Microsoft::WRL::ComPtr;

class ScRgbCodec {
 public:
  // The host supplies its own canonical device identity when recording and
  // submission may use different ReShade faces of the same physical device.
  using DeviceIdentity = const void* (*)(IUnknown*) noexcept;

  // One binding per command recording. Reuse it only after the owning queue's
  // completion fence retires or the unsubmitted recording is discarded.
  struct Binding {
    bool recorded = false;

    Binding() = default;
    Binding(const Binding&) = delete;
    Binding& operator=(const Binding&) = delete;

    bool CommitSubmitted(ID3D12Fence* fence, uint64_t value) noexcept {
      if (!recorded || completion_ != nullptr || fence == nullptr || value == 0) return false;
      completion_ = fence;
      completion_value_ = value;
      return true;
    }

    bool RetireCompleted() noexcept {
      if (completion_ == nullptr) return false;
      const auto completed = completion_->GetCompletedValue();
      if (completed == UINT64_MAX || completed < completion_value_) return false;
      completion_.Reset();
      completion_value_ = 0;
      ReleaseRecording();
      return true;
    }

    // The owner has abandoned the list and will never submit this recording.
    bool DiscardRecording() noexcept {
      if (!recorded || completion_ != nullptr) return false;
      ReleaseRecording();
      return true;
    }

    // Teardown after a submission whose completion cannot be proven while
    // the device is still live. Abandon ownership so its queued use stays valid.
    void AbandonInFlight() noexcept {
      if (!recorded) return;
      descriptor_device_.Detach();
      shader_views_.Detach();
      render_targets_.Detach();
      texture_.Detach();
      buffer_.Detach();
      scratch_.Detach();
      pipeline_.Detach();
      root_.Detach();
      completion_.Detach();
      completion_value_ = 0;
      recorded = false;
    }

   private:
    friend class ScRgbCodec;

    void ReleaseRecording() noexcept {
      texture_.Reset();
      buffer_.Reset();
      scratch_.Reset();
      pipeline_.Reset();
      root_.Reset();
      recorded = false;
    }

    ComPtr<ID3D12Device> descriptor_device_;
    ComPtr<ID3D12DescriptorHeap> shader_views_, render_targets_;
    ComPtr<ID3D12Resource> texture_, buffer_, scratch_;
    ComPtr<ID3D12PipelineState> pipeline_;
    ComPtr<ID3D12RootSignature> root_;
    ComPtr<ID3D12Fence> completion_;
    uint64_t completion_value_ = 0;
  };

  HRESULT Initialize(ID3D12Device* device, UINT width, UINT height, DeviceIdentity identify_device = nullptr) noexcept {
    if (device == nullptr || width == 0 || height == 0 || width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION
        || height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION) return E_INVALIDARG;
    if (device_ != nullptr) return E_UNEXPECTED;

    const auto required = D3D12_FORMAT_SUPPORT1_TEXTURE2D | D3D12_FORMAT_SUPPORT1_SHADER_LOAD
                          | D3D12_FORMAT_SUPPORT1_RENDER_TARGET;
    for (auto format : {SCRGB_FORMAT, PACKED_FORMAT}) {
      D3D12_FEATURE_DATA_FORMAT_SUPPORT support{.Format = format};
      const auto hr = device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support));
      if (FAILED(hr)) return hr;
      if ((support.Support1 & required) != required) return DXGI_ERROR_UNSUPPORTED;
    }

    // D3DCompile consumes an in-memory shader in both the add-on and offline
    // fixtures. Match v6_color.hlsli's BT.2087 matrices and ST.2084 transfer.
    constexpr char shader[] = R"(
Texture2D<float4> source_texture : register(t0);

static const float M1 = 0.1593017578125;
static const float M2 = 78.84375;
static const float C1 = 0.8359375;
static const float C2 = 18.8515625;
static const float C3 = 18.6875;
static const float SCRGB_TO_PQ_LINEAR = 80.0 / 10000.0;

static const float3x3 BT709_TO_BT2020 = float3x3(
  0.6274040, 0.3292820, 0.0433136,
  0.0690970, 0.9195400, 0.0113612,
  0.0163916, 0.0880132, 0.8955950);
static const float3x3 BT2020_TO_BT709 = float3x3(
   1.6604910, -0.5876411, -0.0728499,
  -0.1245505,  1.1328999, -0.0083494,
  -0.0181508, -0.1005789,  1.1187297);

float4 VS(uint index : SV_VertexID) : SV_Position {
  return float4(float2((index << 1) & 2, index & 2) * float2(2, -2) + float2(-1, 1), 0, 1);
}

float4 Pack(float4 position : SV_Position) : SV_Target {
  const float4 scene = source_texture.Load(int3(int2(position.xy), 0));
  // Clamp in BT.2020. In-gamut colors can have negative scRGB components.
  const float3 linear_2020 = saturate(mul(BT709_TO_BT2020, scene.rgb) * SCRGB_TO_PQ_LINEAR);
  const float3 x = pow(linear_2020, M1);
  return float4(pow((C1 + C2 * x) / (1.0 + C3 * x), M2), scene.a);
}

float4 Unpack(float4 position : SV_Position) : SV_Target {
  const float4 packed = source_texture.Load(int3(int2(position.xy), 0));
  const float3 x = pow(packed.rgb, 1.0 / M2);
  const float3 linear_2020 = pow(max(x - C1, 0.0) / (C2 - C3 * x), 1.0 / M1);
  return float4(mul(BT2020_TO_BT709, linear_2020) / SCRGB_TO_PQ_LINEAR, packed.a);
}
)";

    const auto device_identity = IdentifyDevice(device, identify_device);
    if (device_identity == nullptr) return E_INVALIDARG;

    ComPtr<ID3DBlob> vertex;
    auto hr = D3DCompile(shader, sizeof(shader) - 1, "vfg_scrgb_codec", nullptr, nullptr,
                    "VS", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &vertex, nullptr);
    if (FAILED(hr)) return hr;

    const D3D12_DESCRIPTOR_RANGE range{.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV, .NumDescriptors = 1};
    const D3D12_ROOT_PARAMETER parameter{.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
                                         .DescriptorTable = {1, &range},
                                         .ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL};
    const D3D12_ROOT_SIGNATURE_DESC signature_desc{.NumParameters = 1, .pParameters = &parameter};
    ComPtr<ID3DBlob> signature;
    hr = D3D12SerializeRootSignature(&signature_desc, D3D_ROOT_SIGNATURE_VERSION_1, &signature, nullptr);
    if (FAILED(hr)) return hr;
    ComPtr<ID3D12RootSignature> root;
    hr = device->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(), IID_PPV_ARGS(&root));
    if (FAILED(hr)) return hr;

    D3D12_GRAPHICS_PIPELINE_STATE_DESC pipeline{};
    pipeline.pRootSignature = root.Get();
    pipeline.VS = {vertex->GetBufferPointer(), vertex->GetBufferSize()};
    pipeline.BlendState.RenderTarget[0] = {
        .SrcBlend = D3D12_BLEND_ONE,
        .DestBlend = D3D12_BLEND_ZERO,
        .BlendOp = D3D12_BLEND_OP_ADD,
        .SrcBlendAlpha = D3D12_BLEND_ONE,
        .DestBlendAlpha = D3D12_BLEND_ZERO,
        .BlendOpAlpha = D3D12_BLEND_OP_ADD,
        .LogicOp = D3D12_LOGIC_OP_NOOP,
        .RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL};
    pipeline.SampleMask = UINT_MAX;
    pipeline.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pipeline.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pipeline.RasterizerState.DepthClipEnable = TRUE;
    pipeline.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    pipeline.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    pipeline.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pipeline.NumRenderTargets = 1;
    pipeline.SampleDesc = {1, 0};

    const auto create_pipeline = [&](const char* entry, DXGI_FORMAT target, ID3D12PipelineState** state) {
      ComPtr<ID3DBlob> pixel;
      const auto compiled = D3DCompile(shader, sizeof(shader) - 1, "vfg_scrgb_codec", nullptr, nullptr,
                                       entry, "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &pixel, nullptr);
      if (FAILED(compiled)) return compiled;
      pipeline.PS = {pixel->GetBufferPointer(), pixel->GetBufferSize()};
      pipeline.RTVFormats[0] = target;
      return device->CreateGraphicsPipelineState(&pipeline, IID_PPV_ARGS(state));
    };
    ComPtr<ID3D12PipelineState> pack, unpack;
    hr = create_pipeline("Pack", PACKED_FORMAT, pack.GetAddressOf());
    if (FAILED(hr)) return hr;
    hr = create_pipeline("Unpack", SCRGB_FORMAT, unpack.GetAddressOf());
    if (FAILED(hr)) return hr;

    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT, .CreationNodeMask = 1, .VisibleNodeMask = 1};
    const D3D12_RESOURCE_DESC scratch_desc{
        .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        .Width = width,
        .Height = height,
        .DepthOrArraySize = 1,
        .MipLevels = 1,
        .Format = PACKED_FORMAT,
        .SampleDesc = {1, 0},
        .Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
    std::array<ComPtr<ID3D12Resource>, 2> scratch;
    for (auto& texture : scratch) {
      hr = device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &scratch_desc,
                                           D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&texture));
      if (FAILED(hr)) return hr;
    }

    device_ = device;
    device_identity_ = device_identity;
    identify_device_ = identify_device;
    root_ = std::move(root);
    pack_ = std::move(pack);
    unpack_ = std::move(unpack);
    scratch_ = std::move(scratch);
    width_ = width;
    height_ = height;
    return S_OK;
  }

  // Record on a private direct list outside a render pass with predication
  // disabled. The model producer and physical presenter own distinct scratch
  // textures and each serializes its own direction. The owner fences buffer access.
  HRESULT RecordPack(ID3D12GraphicsCommandList* commands, ID3D12Resource* scene, D3D12_RESOURCE_STATES scene_state,
                     ID3D12Resource* shared_buffer, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint,
                     Binding* binding, bool shared_read = false, const char** failure_stage = nullptr) const noexcept {
    return Record(true, commands, scene, scene_state, shared_buffer, footprint, binding, shared_read, failure_stage);
  }

  HRESULT RecordUnpack(ID3D12GraphicsCommandList* commands, ID3D12Resource* physical,
                       D3D12_RESOURCE_STATES physical_state, ID3D12Resource* shared_buffer,
                       const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint, Binding* binding) const noexcept {
    return Record(false, commands, physical, physical_state, shared_buffer, footprint, binding);
  }

 private:
  static constexpr DXGI_FORMAT SCRGB_FORMAT = DXGI_FORMAT_R16G16B16A16_FLOAT;
  static constexpr DXGI_FORMAT PACKED_FORMAT = DXGI_FORMAT_R10G10B10A2_UNORM;

  static const void* IdentifyDevice(IUnknown* device, DeviceIdentity identify_device) noexcept {
    if (device == nullptr) return nullptr;
    if (identify_device != nullptr) return identify_device(device);
    ComPtr<IUnknown> identity;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&identity)))) return nullptr;
    // The retained device, or the local owner under examination, keeps its
    // canonical IUnknown alive for the identity comparison.
    return identity.Get();
  }

  HRESULT Record(bool pack, ID3D12GraphicsCommandList* commands, ID3D12Resource* texture,
                 D3D12_RESOURCE_STATES texture_state, ID3D12Resource* buffer,
                 const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint, Binding* binding,
                 bool shared_read = false, const char** failure_stage = nullptr) const noexcept {
    const auto fail = [&](HRESULT hr, const char* stage) {
      if (failure_stage != nullptr) *failure_stage = stage;
      return hr;
    };
    if (device_ == nullptr) return fail(E_UNEXPECTED, "codec_uninitialized");
    if (commands == nullptr || texture == nullptr || buffer == nullptr || binding == nullptr
        || commands->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) return fail(E_INVALIDARG, "codec_commands");
    if (binding->recorded) return fail(DXGI_ERROR_WAS_STILL_DRAWING, "codec_binding_busy");

    const auto image = texture->GetDesc();
    const auto storage = buffer->GetDesc();
    const auto& layout = footprint.Footprint;
    if (image.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || image.Width != width_ || image.Height != height_
        || image.MipLevels != 1 || image.DepthOrArraySize != 1 || image.SampleDesc.Count != 1
        || (image.Format != SCRGB_FORMAT && image.Format != DXGI_FORMAT_R16G16B16A16_TYPELESS)
        || (pack && (image.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) != 0)
        || (!pack && (image.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) == 0)) return fail(E_INVALIDARG, "codec_texture");
    const auto row_bytes = uint64_t{4} * width_;
    const auto copy_bytes = uint64_t{layout.RowPitch} * (height_ - 1) + row_bytes;
    if (storage.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER || layout.Format != PACKED_FORMAT
        || layout.Width != width_ || layout.Height != height_ || layout.Depth != 1
        || layout.RowPitch < row_bytes || layout.RowPitch % D3D12_TEXTURE_DATA_PITCH_ALIGNMENT != 0
        || footprint.Offset % D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT != 0
        || footprint.Offset > storage.Width || copy_bytes > storage.Width - footprint.Offset) return fail(E_INVALIDARG, "codec_footprint");

    for (const auto& [child, stage] : std::array{
             std::pair{static_cast<ID3D12DeviceChild*>(commands), "codec_commands_device"},
             std::pair{static_cast<ID3D12DeviceChild*>(texture), "codec_texture_device"},
             std::pair{static_cast<ID3D12DeviceChild*>(buffer), "codec_buffer_device"}}) {
      // Get the device interface before resolving its underlying identity.
      // A native resource can report the raw device while an equivalent
      // ReShade recording list reports the proxy. Neither face implies a
      // different D3D12 owner, but an unrelated native device still must fail.
      ComPtr<ID3D12Device> owner;
      const auto hr = child->GetDevice(IID_PPV_ARGS(&owner));
      if (FAILED(hr)) return fail(hr, stage);
      if (owner.Get() != device_.Get() && IdentifyDevice(owner.Get(), identify_device_) != device_identity_) {
        return fail(E_INVALIDARG, stage);
      }
    }

    if (binding->descriptor_device_.Get() != device_.Get()) {
      const D3D12_DESCRIPTOR_HEAP_DESC srvs{
          .Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
          .NumDescriptors = 1,
          .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
      const D3D12_DESCRIPTOR_HEAP_DESC rtvs{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = 1};
      ComPtr<ID3D12DescriptorHeap> shader_views, render_targets;
      auto hr = device_->CreateDescriptorHeap(&srvs, IID_PPV_ARGS(&shader_views));
      if (FAILED(hr)) return fail(hr, "codec_srv_heap");
      hr = device_->CreateDescriptorHeap(&rtvs, IID_PPV_ARGS(&render_targets));
      if (FAILED(hr)) return fail(hr, "codec_rtv_heap");
      binding->shader_views_ = std::move(shader_views);
      binding->render_targets_ = std::move(render_targets);
      binding->descriptor_device_ = device_;
    }

    auto* scratch = scratch_[pack ? 0 : 1].Get();
    auto* source = (pack ? texture : scratch);
    auto* target = (pack ? scratch : texture);
    auto* pipeline = (pack ? pack_.Get() : unpack_.Get());
    const D3D12_SHADER_RESOURCE_VIEW_DESC srv{
        .Format = (pack ? SCRGB_FORMAT : PACKED_FORMAT),
        .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
        .Texture2D = {.MipLevels = 1}};
    const D3D12_RENDER_TARGET_VIEW_DESC rtv{
        .Format = (pack ? PACKED_FORMAT : SCRGB_FORMAT), .ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D};
    auto* heap = binding->shader_views_.Get();
    const auto render_target = binding->render_targets_->GetCPUDescriptorHandleForHeapStart();
    device_->CreateShaderResourceView(source, &srv, heap->GetCPUDescriptorHandleForHeapStart());
    device_->CreateRenderTargetView(target, &rtv, render_target);

    binding->texture_ = texture;
    binding->buffer_ = buffer;
    binding->scratch_ = scratch;
    binding->pipeline_ = pipeline;
    binding->root_ = root_;

    const auto transition = [&](ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
      if (before == after) return;
      const D3D12_RESOURCE_BARRIER barrier{
          .Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
          .Transition = {.pResource = resource, .Subresource = 0, .StateBefore = before, .StateAfter = after}};
      commands->ResourceBarrier(1, &barrier);
    };
    const D3D12_TEXTURE_COPY_LOCATION linear{
        .pResource = buffer, .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = footprint};
    const D3D12_TEXTURE_COPY_LOCATION packed{
        .pResource = scratch, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
    // Scratch begins and ends in COMMON even across multiple uses of one list.
    // A discarded recording therefore needs no rollback of codec state.
    if (pack) {
      if (!shared_read) {
        transition(texture, texture_state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
      }
      transition(scratch, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_RENDER_TARGET);
    } else {
      transition(buffer, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
      transition(scratch, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
      commands->CopyTextureRegion(&packed, 0, 0, 0, &linear, nullptr);
      transition(buffer, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
      transition(scratch, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
      transition(texture, texture_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    }

    commands->SetDescriptorHeaps(1, &heap);
    commands->SetPipelineState(pipeline);
    commands->SetGraphicsRootSignature(root_.Get());
    commands->SetGraphicsRootDescriptorTable(0, heap->GetGPUDescriptorHandleForHeapStart());
    const D3D12_VIEWPORT viewport{0.f, 0.f, static_cast<float>(width_), static_cast<float>(height_), 0.f, 1.f};
    const D3D12_RECT clip{0, 0, static_cast<LONG>(width_), static_cast<LONG>(height_)};
    commands->RSSetViewports(1, &viewport);
    commands->RSSetScissorRects(1, &clip);
    commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    commands->OMSetRenderTargets(1, &render_target, FALSE, nullptr);
    commands->DrawInstanced(3, 1, 0, 0);
    commands->OMSetRenderTargets(0, nullptr, FALSE, nullptr);

    if (pack) {
      if (!shared_read) {
        transition(texture, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, texture_state);
      }
      transition(scratch, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
      transition(buffer, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
      commands->CopyTextureRegion(&linear, 0, 0, 0, &packed, nullptr);
      transition(buffer, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
      transition(scratch, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    } else {
      transition(texture, D3D12_RESOURCE_STATE_RENDER_TARGET, texture_state);
      transition(scratch, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
    }
    binding->recorded = true;
    return S_OK;
  }

  ComPtr<ID3D12Device> device_;
  const void* device_identity_ = nullptr;
  DeviceIdentity identify_device_ = nullptr;
  ComPtr<ID3D12RootSignature> root_;
  ComPtr<ID3D12PipelineState> pack_, unpack_;
  std::array<ComPtr<ID3D12Resource>, 2> scratch_;
  UINT width_ = 0, height_ = 0;
};
}  // namespace renodx::addons::dlss5::temporal_backend::vfg
