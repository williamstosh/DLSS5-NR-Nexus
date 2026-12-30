/* Copyright (c) 2026 Michael Robles. SPDX-License-Identifier: MIT
 * Adapted from MFG-Unlocker #267, tests/scene_feed/live_d3d12_warp_test.cpp,
 * RunUpscaler. See third_party/mfg-unlocker/LICENSE. */
#pragma once

#include <d3d12.h>
#include <d3dcompiler.h>
#include <DirectXPackedVector.h>
#include <wrl/client.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>

#include "source_frame.hpp"
#include "source_scene_hud_dx12.hpp"

namespace nr::test::source {

// Engine-owned compute passes, without an FSR DLL or test access to the add-on.
// The original sharpening marks a small patch by swapping R and B. The following
// pass inherits the table and CBV and reports the current history and jitter.
class EmbeddedFsr2 {
  using Resource = Microsoft::WRL::ComPtr<ID3D12Resource>;
  enum Step : UINT { MEASURE, DILATE, ACCUMULATE, SHARPEN, AFTER, SPATIAL, COUNT };
  static constexpr auto RGBA = DXGI_FORMAT_R16G16B16A16_FLOAT;
  static constexpr auto XY = DXGI_FORMAT_R16G16_FLOAT;
  static constexpr auto READ = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  static constexpr auto WRITE = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
  static constexpr auto COPY = D3D12_RESOURCE_STATE_COPY_SOURCE;
  static constexpr UINT TABLE = 9;
  static constexpr UINT BLOCK = D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;
  static constexpr UINT STRIDE = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
  static constexpr UINT HUD_OFFSET = 6 * BLOCK;

  struct Sample {
    Resource buffer;
    uint32_t frame = 0;
    uint32_t segment = 0, frame_index = 0, cut_source_frame = 0;
    bool reset_probe = false;
    float green = 0, jitter_x = 0, jitter_y = 0, motion_x = 0;
    bool pending = false, wrong_groups = false, wrong_constants = false, resumed = false;
    bool read_only = false, aliased = false;
  };

  Microsoft::WRL::ComPtr<ID3D12RootSignature> root_;
  std::array<Microsoft::WRL::ComPtr<ID3D12PipelineState>, COUNT> shaders_;
  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> views_, colors_, depths_;
  Resource color_, motion_, depth_, dilated_, exposure_, history_[2], output_, restored_output_;
  Microsoft::WRL::ComPtr<ID3D12Heap> motion_heap_;
  Resource alias_target_;
  UINT64 alias_bytes_ = 0, alias_offset_ = 0;
  std::array<Sample, 2> samples_;
  D3D12_CPU_DESCRIPTOR_HANDLE color_rtv_{}, motion_rtv_{}, alias_rtv_{}, dsv_{};
  UINT table_stride_ = 0;
  std::optional<Dx12SceneHud> hud_;
  Size render_;
  Size output_size_;
  DXGI_FORMAT output_format_;
  uint32_t generation_frame_ = 0;
  uint32_t segment_ = 0, cut_source_frame_ = 0;
  bool faults_ = false, snorm_ = false, explicit_cut_ = false;
  bool known_depth_ = false, reversed_depth_ = false;
  bool retain_fields_ = false, fields_initialized_ = false;
  bool alias_overlap_ = false, alias_probe_ = false;

 public:
  enum class DepthDirection { UNKNOWN, FORWARD, REVERSED };
  enum class ReceiptProbe { NONE, READ_ONLY, DISJOINT, OVERLAP };
  struct Mode {
    bool enabled = false, faults = false, source_switch = false;
    DXGI_FORMAT motion_resource = XY, motion_view = XY;
    DepthDirection depth_direction = DepthDirection::UNKNOWN;
    bool cut_probe = false;
    ReceiptProbe receipt_probe = ReceiptProbe::NONE;
    bool scene_hud = false;
  };

  struct Counts {
    struct Segment {
      uint32_t frames = 0, changed = 0;
    };
    std::array<Segment, 3> segments{};
    uint32_t snorm_frames = 0, depth_frames = 0, cut_probe_frames = 0, hud_frames = 0;
    uint32_t receipt_frames = 0, read_only_frames = 0, alias_frames = 0;
    uint32_t frames = 0, original = 0, changed = 0, wrong_groups = 0, wrong_constants = 0, resumed = 0, resumed_changed = 0;
  };

  EmbeddedFsr2(ID3D12Device* device, Size size, Mode mode, DXGI_FORMAT output_format)
      : render_{(size.width * 2 + 1) / 3, (size.height * 2 + 1) / 3}, output_size_(size),
        output_format_(output_format), faults_(mode.faults), snorm_(mode.motion_view != XY),
        known_depth_(mode.depth_direction != DepthDirection::UNKNOWN),
        reversed_depth_(mode.depth_direction == DepthDirection::REVERSED),
        retain_fields_(mode.receipt_probe == ReceiptProbe::READ_ONLY),
        alias_overlap_(mode.receipt_probe == ReceiptProbe::OVERLAP),
        alias_probe_(mode.receipt_probe == ReceiptProbe::DISJOINT || alias_overlap_) {
    Check(render_.width >= 320 && render_.height >= 180, "embedded FSR2 needs at least 480 x 270 output");
    const D3D12_DESCRIPTOR_RANGE ranges[] = {
        {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 5, 0, 0, 0}, {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 4, 0, 0, 5}};
    const D3D12_ROOT_PARAMETER parameters[] = {
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE, .DescriptorTable = {2, ranges}},
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV, .Descriptor = {0, 0}}};
    const D3D12_ROOT_SIGNATURE_DESC desc{.NumParameters = 2, .pParameters = parameters};
    Microsoft::WRL::ComPtr<ID3DBlob> blob;
    CheckHr(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr), "FSR2 root layout");
    CheckHr(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root_)),
            "FSR2 root signature");
    static constexpr char CODE[] = R"(
      cbuffer cbFSR2 : register(b0) {
        int2 renderSize; int2 maxRenderSize; int2 displaySize; int2 colourSize;
        int2 lumaSize; int lumaMip; int frameIndex;
        float4 deviceToView; float2 jitter; float2 vectorScale; float2 downscale;
        float2 jitterCancellation; float4 padding0; float4 padding1;
        uint2 probePoint; uint resetProbe;
      };
      Texture2D<float> depth : register(t0);
      Texture2D<float2> vectors : register(t1);
      Texture2D<float4> colour : register(t2);
      Texture2D<float2> dilatedIn : register(t3);
      Texture2D<float4> accumulatedIn : register(t4);
      RWTexture2D<float2> dilated : register(u0);
      RWTexture2D<float4> accumulated : register(u1);
      RWTexture2D<float4> output : register(u2);
      RWTexture2D<float2> exposure : register(u3);
      [numthreads(64, 1, 1)] void MeasureCS(uint3 id : SV_DispatchThreadID) {
        if (!id.x) exposure[uint2(0, 0)] = colour[uint2(0, 0)].xx;
      }
      [numthreads(8, 8, 1)] void DilateCS(uint3 id : SV_DispatchThreadID) {
        dilated[id.xy] = vectors[id.xy] + depth[id.xy] * 1e-30;
      }
      [numthreads(8, 8, 1)] void AccumulateCS(uint3 id : SV_DispatchThreadID) {
        const uint2 at = id.xy * uint2(renderSize) / uint2(displaySize);
        float4 prior = frameIndex ? accumulatedIn[id.xy] : float4(0, 0, 0, 0);
        float4 value = colour[at] + (prior + dilatedIn[at].x + depth[at]) * 1e-30;
        // A reserved history pixel observes the same prior-read branch as the ordinary accumulation.
        if (resetProbe && all(id.xy == uint2(33, 0)))
          value.a = frameIndex ? accumulatedIn[uint2(16, 16)].a : 0;
        accumulated[id.xy] = value;
      }
      [numthreads(8, 8, 1)] void SpatialCS(uint3 id : SV_DispatchThreadID) {
        accumulated[id.xy] = colour[id.xy * uint2(renderSize) / uint2(displaySize)];
      }
      [numthreads(16, 16, 1)] void SharpenCS(uint3 id : SV_DispatchThreadID) {
        float4 value = accumulatedIn[id.xy];
        if (resetProbe && all(id.xy == uint2(33, 0))) value.a = 1;
        output[id.xy] = all(id.xy < 32) ? value.bgra : value;
      }
      [numthreads(1, 1, 1)] void AfterCS(uint3 id : SV_DispatchThreadID) {
        dilated[id.xy] = jitter + float2(accumulatedIn[id.xy].g, 0);
        if (deviceToView.z > 0) dilated[uint2(1, 0)] = float2(depth[uint2(0, 0)], depth[probePoint]);
        if (resetProbe) dilated[uint2(2, 0)] = float2(frameIndex ? 1 : 0, accumulatedIn[uint2(33, 0)].a);
      }
    )";
    constexpr const char* ENTRIES[COUNT] = {"MeasureCS", "DilateCS", "AccumulateCS", "SharpenCS", "AfterCS", "SpatialCS"};
    for (UINT i = 0; i < (mode.source_switch ? COUNT : SPATIAL); ++i) {
      Microsoft::WRL::ComPtr<ID3DBlob> code, errors;
      const auto hr = D3DCompile(CODE, sizeof(CODE) - 1, "embedded_fsr2", nullptr, nullptr, ENTRIES[i],
                                 "cs_5_0", D3DCOMPILE_ENABLE_STRICTNESS, 0, &code, &errors);
      if (FAILED(hr) && errors) {
        std::fputs(static_cast<const char*>(errors->GetBufferPointer()), stderr);
      }
      CheckHr(hr, ENTRIES[i]);
      const D3D12_COMPUTE_PIPELINE_STATE_DESC state{
          .pRootSignature = root_.Get(), .CS = {code->GetBufferPointer(), code->GetBufferSize()}};
      CheckHr(device->CreateComputePipelineState(&state, IID_PPV_ARGS(&shaders_[i])), "FSR2 pipeline");
    }

    const auto texture = [&](DXGI_FORMAT format, Size dimensions, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state) {
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
      const D3D12_RESOURCE_DESC info{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = dimensions.width,
          .Height = dimensions.height, .DepthOrArraySize = 1, .MipLevels = 1, .Format = format,
          .SampleDesc = {.Count = 1}, .Flags = flags};
      Resource resource;
      CheckHr(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &info, state, nullptr,
                                              IID_PPV_ARGS(&resource)), "FSR2 texture");
      return resource;
    };
    constexpr auto UAV = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    color_ = texture(RGBA, render_, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET);
    if (alias_probe_) {
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
      const D3D12_RESOURCE_DESC motion_info{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = render_.width,
          .Height = render_.height, .DepthOrArraySize = 1, .MipLevels = 1, .Format = mode.motion_resource,
          .SampleDesc = {.Count = 1}, .Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
      alias_bytes_ = device->GetResourceAllocationInfo(0, 1, &motion_info).SizeInBytes;
      Check(alias_bytes_ && alias_bytes_ != UINT64_MAX, "FSR2 placed motion allocation");
      alias_offset_ = (alias_overlap_ ? 0 : alias_bytes_);
      const D3D12_HEAP_DESC layout{.SizeInBytes = 2 * alias_bytes_, .Properties = heap,
                                   .Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_RT_DS_TEXTURES};
      CheckHr(device->CreateHeap(&layout, IID_PPV_ARGS(&motion_heap_)), "FSR2 motion heap");
      CheckHr(device->CreatePlacedResource(motion_heap_.Get(), 0, &motion_info, D3D12_RESOURCE_STATE_RENDER_TARGET,
                                           nullptr, IID_PPV_ARGS(&motion_)), "FSR2 placed motion");
      CheckHr(device->CreatePlacedResource(motion_heap_.Get(), alias_offset_, &motion_info,
                                           D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(&alias_target_)),
              "FSR2 incoming alias texture");
    } else {
      motion_ = texture(mode.motion_resource, render_, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                        D3D12_RESOURCE_STATE_RENDER_TARGET);
    }
    Check(motion_->GetDesc().Format == mode.motion_resource, "unexpected FSR2 motion texture format");
    depth_ = texture(DXGI_FORMAT_R32_TYPELESS, render_, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    dilated_ = texture(XY, render_, UAV, READ);
    exposure_ = texture(DXGI_FORMAT_R32G32_FLOAT, {1, 1}, UAV, READ);
    for (auto& previous : history_) {
      previous = texture(RGBA, size, UAV, READ);
    }
    // Write the actual swap-chain format in the final pass, with no conversion on the copy.
    output_ = texture(output_format_, size, UAV, READ);
    // Keep the old allocation alive so that resumed SR cannot reuse its identity.
    if (mode.source_switch) restored_output_ = texture(output_format_, size, UAV, READ);
    Check(output_->GetDesc().Format == output_format_, "unexpected FSR2 output texture format");
    if (mode.scene_hud) hud_.emplace(device, root_.Get(), output_->GetDesc());

    const UINT tables = mode.source_switch ? 8u : 4u;
    const D3D12_DESCRIPTOR_HEAP_DESC views{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, .NumDescriptors = tables * TABLE,
                                           .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
    const D3D12_DESCRIPTOR_HEAP_DESC colors{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = alias_probe_ ? 3u : 2u};
    const D3D12_DESCRIPTOR_HEAP_DESC depths{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV, .NumDescriptors = 1};
    CheckHr(device->CreateDescriptorHeap(&views, IID_PPV_ARGS(&views_)), "FSR2 views");
    CheckHr(device->CreateDescriptorHeap(&colors, IID_PPV_ARGS(&colors_)), "FSR2 RTVs");
    CheckHr(device->CreateDescriptorHeap(&depths, IID_PPV_ARGS(&depths_)), "FSR2 DSV");
    color_rtv_ = colors_->GetCPUDescriptorHandleForHeapStart();
    motion_rtv_ = {color_rtv_.ptr + device->GetDescriptorHandleIncrementSize(colors.Type)};
    dsv_ = depths_->GetCPUDescriptorHandleForHeapStart();
    device->CreateRenderTargetView(color_.Get(), nullptr, color_rtv_);
    const D3D12_RENDER_TARGET_VIEW_DESC vectors{.Format = mode.motion_view, .ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D};
    device->CreateRenderTargetView(motion_.Get(), (snorm_ ? &vectors : nullptr), motion_rtv_);
    if (alias_probe_) {
      alias_rtv_ = {motion_rtv_.ptr + device->GetDescriptorHandleIncrementSize(colors.Type)};
      device->CreateRenderTargetView(alias_target_.Get(), (snorm_ ? &vectors : nullptr), alias_rtv_);
    }
    const D3D12_DEPTH_STENCIL_VIEW_DESC depth_view{.Format = DXGI_FORMAT_D32_FLOAT,
                                                  .ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D};
    device->CreateDepthStencilView(depth_.Get(), &depth_view, dsv_);
    const D3D12_SHADER_RESOURCE_VIEW_DESC depth_read{.Format = DXGI_FORMAT_R32_FLOAT,
        .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D, .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
        .Texture2D = {.MipLevels = 1}};
    auto motion_read = depth_read;
    motion_read.Format = mode.motion_view;
    const auto step = device->GetDescriptorHandleIncrementSize(views.Type);
    table_stride_ = step * TABLE;
    for (UINT table = 0; table < tables; ++table) {
      const auto at = [&](UINT index) {
        return D3D12_CPU_DESCRIPTOR_HANDLE{views_->GetCPUDescriptorHandleForHeapStart().ptr + (table * TABLE + index) * step};
      };
      const UINT turn = (table / 2) & 1;
      const UINT previous = ((table & 1) ? turn : (turn ^ 1));
      device->CreateShaderResourceView(depth_.Get(), &depth_read, at(0));
      device->CreateShaderResourceView(motion_.Get(), (snorm_ ? &motion_read : nullptr), at(1));
      device->CreateShaderResourceView(color_.Get(), nullptr, at(2));
      device->CreateShaderResourceView(dilated_.Get(), nullptr, at(3));
      device->CreateShaderResourceView(history_[previous].Get(), nullptr, at(4));
      device->CreateUnorderedAccessView(dilated_.Get(), nullptr, nullptr, at(5));
      device->CreateUnorderedAccessView(history_[turn].Get(), nullptr, nullptr, at(6));
      device->CreateUnorderedAccessView(table < 4 ? output_.Get() : restored_output_.Get(), nullptr, nullptr, at(7));
      device->CreateUnorderedAccessView(exposure_.Get(), nullptr, nullptr, at(8));
    }
    const D3D12_HEAP_PROPERTIES read_heap{.Type = D3D12_HEAP_TYPE_READBACK};
    const UINT sample_bytes = hud_ ? HUD_OFFSET + BLOCK : (mode.cut_probe || known_depth_ ? 6 : 4) * BLOCK;
    const D3D12_RESOURCE_DESC read_info{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = sample_bytes, .Height = 1,
        .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {.Count = 1}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    for (auto& sample : samples_) {
      CheckHr(device->CreateCommittedResource(&read_heap, D3D12_HEAP_FLAG_NONE, &read_info,
                                              D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&sample.buffer)),
              "FSR2 sample buffer");
    }
  }

  void SetSegment(uint32_t segment) {
    if (segment == segment_) return;
    Check(segment <= 2 && restored_output_, "invalid FSR2 switch segment");
    segment_ = segment;
    generation_frame_ = 0;
    explicit_cut_ = false;
  }

  void CutHistory(uint32_t source_frame) {
    generation_frame_ = 0;
    explicit_cut_ = true;
    cut_source_frame_ = source_frame;
  }

  // Called only after the source slot's fence or the final queue fence.
  void Read(UINT slot, Counts* counts) {
    auto& sample = samples_.at(slot);
    if (!sample.pending) return;
    const UINT last_probe = sample.reset_probe ? 5u : known_depth_ ? 4u : (snorm_ || retain_fields_ || alias_probe_) ? 3u : 2u;
    const D3D12_RANGE read_range{0, hud_ ? HUD_OFFSET + 8 : last_probe * BLOCK + 4}, no_write{0, 0};
    void* mapped = nullptr;
    CheckHr(sample.buffer->Map(0, &read_range, &mapped), "FSR2 readback");
    uint16_t before[4]{}, shown[4]{}, hud[4]{}, after[2]{}, motion[2]{}, depth[2]{}, reset_probe[2]{};
    const auto* bytes = static_cast<const uint8_t*>(mapped);
    std::memcpy(before, bytes, sizeof(before));
    const auto read_color = [&](UINT offset, uint16_t (&color)[4]) {
      if (output_format_ == RGBA) {
        std::memcpy(color, bytes + offset, sizeof(color));
      } else {
        for (UINT i = 0; i < 4; ++i) color[i] = bytes[offset + i];
      }
    };
    read_color(BLOCK, shown);
    if (hud_) read_color(HUD_OFFSET, hud);
    std::memcpy(after, bytes + 2 * BLOCK, sizeof(after));
    if (snorm_ || sample.reset_probe || retain_fields_ || alias_probe_) {
      std::memcpy(motion, bytes + 3 * BLOCK, sizeof(motion));
    }
    if (known_depth_) std::memcpy(depth, bytes + 4 * BLOCK, sizeof(depth));
    if (sample.reset_probe) std::memcpy(reset_probe, bytes + 5 * BLOCK, sizeof(reset_probe));
    sample.buffer->Unmap(0, &no_write);
    sample.pending = false;
    using DirectX::PackedVector::XMConvertHalfToFloat;
    if (known_depth_) {
      const float distant = XMConvertHalfToFloat(depth[0]), near_depth = XMConvertHalfToFloat(depth[1]);
      Check(distant == (reversed_depth_ ? 0.f : 1.f) && near_depth == (reversed_depth_ ? .75f : .25f),
            "FSR2 sampled real depth plane direction");
      if (!counts->depth_frames) {
        std::printf("{\"event\":\"fsr2_depth_sample\",\"frame\":%u,\"distant\":%.2f,\"near\":%.2f}\n",
                    sample.frame, distant, near_depth);
      }
      ++counts->depth_frames;
    }
    if (sample.reset_probe) {
      const float expected = sample.frame_index ? 1.f : 0.f;
      Check(XMConvertHalfToFloat(reset_probe[0]) == expected && XMConvertHalfToFloat(reset_probe[1]) == expected,
            "FSR2 history read after explicit reset");
      std::printf("{\"event\":\"fsr2_reset_probe\",\"frame\":%u,\"frame_index\":%u,\"prior_read\":%u}\n",
                  sample.cut_source_frame, sample.frame_index, unsigned(expected));
      ++counts->cut_probe_frames;
    }
    if (snorm_ || sample.reset_probe || retain_fields_ || alias_probe_) {
      // Stored vectors (FP16 or signed normalized) are sampled into the RG16F dilation target.
      Check(std::fabs(XMConvertHalfToFloat(motion[0]) - sample.motion_x) <= 2.f / 32767.f
                && XMConvertHalfToFloat(motion[1]) == 0.f, "FSR2 sampled foreground motion");
      if (snorm_) ++counts->snorm_frames;
    }
    const auto decode = [&](uint16_t code) {
      return (output_format_ == RGBA ? XMConvertHalfToFloat(code) : (static_cast<float>(code) / 255.f));
    };
    if (hud_) {
      Check(decode(hud[0]) == 1.f && std::fabs(decode(hud[1]) - .75f) < .005f
                && decode(hud[2]) == 0.f && decode(hud[3]) == 1.f, "missing DX12 status bar in swap chain");
      if (!counts->hud_frames) {
        std::printf("{\"event\":\"fsr2_hud_sample\",\"frame\":%u,\"rgba\":[%u,%u,%u,%u]}\n",
                    sample.frame, hud[0], hud[1], hud[2], hud[3]);
      }
      ++counts->hud_frames;
    }
    const auto red = decode(shown[0]), green = decode(shown[1]), blue = decode(shown[2]);
    const bool own = (output_format_ == RGBA
        ? (red == .75f && green == sample.green && blue == .25f)
        : (shown[0] == 191 && shown[1] == std::lround(sample.green * 255.f) && shown[2] == 64 && shown[3] == 255));
    const bool restored = XMConvertHalfToFloat(after[0]) == sample.jitter_x + sample.green
        && XMConvertHalfToFloat(after[1]) == sample.jitter_y;
    const bool known = XMConvertHalfToFloat(before[0]) == .25f && XMConvertHalfToFloat(before[1]) == sample.green
        && XMConvertHalfToFloat(before[2]) == .75f;
    // Report a scene-colored output separately from proof of which SDK ran.
    const bool scene = std::fabs(red - .25f) < .125f && std::isfinite(green) && std::fabs(blue - .75f) < .125f;
    if (!known || !restored || (!own && !scene)
        || (!own && (sample.wrong_groups || sample.wrong_constants || sample.segment == 1))) {
      std::fprintf(stderr, "FSR2 frame %u: history %04x %04x %04x shown %04x %04x %04x inherited %04x %04x\n",
                   sample.frame, before[0], before[1], before[2], shown[0], shown[1], shown[2], after[0], after[1]);
      throw std::runtime_error("unexpected FSR2 history, output or inherited bindings");
    }
    if (retain_fields_ || alias_probe_) {
      if ((!counts->read_only_frames && sample.read_only) || (!counts->alias_frames && sample.aliased)) {
        std::printf("{\"event\":\"fsr2_receipt_sample\",\"frame\":%u,\"read_only\":%u,\"alias\":%u,"
                    "\"allocation_bytes\":%llu,\"after_offset\":%llu,\"motion_x\":%.9g,\"motion_y\":%.9g}\n",
                    sample.frame, unsigned(sample.read_only), unsigned(sample.aliased),
                    static_cast<unsigned long long>(alias_bytes_), static_cast<unsigned long long>(alias_offset_),
                    XMConvertHalfToFloat(motion[0]), XMConvertHalfToFloat(motion[1]));
      }
      ++counts->receipt_frames;
      counts->read_only_frames += sample.read_only;
      counts->alias_frames += sample.aliased;
    }
    // Preserve the raw channel codes of each resource without a per-frame log.
    if ((own && !counts->original) || (!own && !counts->changed) || sample.wrong_groups || sample.wrong_constants
        || sample.resumed) {
      std::printf("{\"event\":\"fsr2_sample\",\"frame\":%u,\"history\":[%u,%u,%u],\"shown\":[%u,%u,%u],"
                  "\"inherited\":[%u,%u],\"wrong_groups\":%u,\"wrong_constants\":%u,\"resumed\":%u}\n",
                  sample.frame, before[0], before[1], before[2], shown[0], shown[1], shown[2], after[0], after[1],
                  unsigned(sample.wrong_groups), unsigned(sample.wrong_constants), unsigned(sample.resumed));
    }
    ++counts->frames;
    auto& segment = counts->segments[sample.segment];
    ++segment.frames;
    segment.changed += !own;
    counts->original += own;
    counts->changed += !own;
    counts->wrong_groups += sample.wrong_groups;
    counts->wrong_constants += sample.wrong_constants;
    counts->resumed += sample.resumed;
    counts->resumed_changed += sample.resumed && !own;
  }

  void Draw(ID3D12GraphicsCommandList* list, ID3D12Resource* back, ID3D12Resource* constants, UINT slot, uint32_t frame) {
    auto& sample = samples_.at(slot);
    Check(!sample.pending, "FSR2 sample not retired");
    sample.frame = frame;
    sample.segment = segment_;
    sample.read_only = retain_fields_ && fields_initialized_;
    sample.aliased = alias_probe_;
    const bool spatial = segment_ == 1;
    sample.frame_index = generation_frame_;
    sample.reset_probe = explicit_cut_ && generation_frame_ <= 1 && !spatial;
    sample.cut_source_frame = cut_source_frame_ + generation_frame_;
    sample.wrong_groups = !spatial && faults_ && frame % 64 == 45;
    sample.wrong_constants = !spatial && faults_ && frame % 64 == 46;
    sample.resumed = !spatial && faults_ && frame % 64 == 47;
    const auto turn = generation_frame_ & 1;
    constexpr float JITTER_X[]{.25f, -.25f, .125f, -.375f, .375f, -.125f, .0625f, -.0625f};
    constexpr float JITTER_Y[]{-.125f, .375f, -.375f, .125f, -.25f, .25f, -.0625f, .0625f};
    sample.jitter_x = JITTER_X[frame % 8];
    sample.jitter_y = JITTER_Y[frame % 8];
    sample.green = .375f + .03125f * static_cast<float>(frame % 8);
    if (output_format_ == DXGI_FORMAT_R8G8B8A8_UNORM) {
      // Keep every frame's half-precision marker off the UNORM rounding midpoint.
      sample.green += .015625f;
    }
    const auto width = output_size_.width, height = output_size_.height;
    const auto x = render_.width, y = render_.height;
    const uint32_t sizes[12]{x, y, x, y, width + sample.wrong_constants, height, x, y, 0, 0, 0, generation_frame_};
    float values[64]{};
    std::memcpy(values, sizes, sizeof(sizes));
    // AMD FSR2 setupDeviceDepthToViewSpaceDepthParams, finite projection and 90-degree vertical FOV.
    if (known_depth_) {
      const float near_plane = reversed_depth_ ? 1000.f : .1f, far_plane = reversed_depth_ ? .1f : 1000.f;
      const float q = far_plane / (near_plane - far_plane);
      values[12] = -q;
      values[13] = q * near_plane;
      values[14] = float(x) / float(y);
      values[15] = 1.f;
    }
    const auto box = Pattern::Foreground(render_, retain_fields_ ? 0u : frame);
    const uint32_t probe[3]{box.left + 1, box.top + 1, unsigned(sample.reset_probe)};
    std::memcpy(values + 32, probe, sizeof(probe));
    values[16] = sample.jitter_x;
    values[17] = sample.jitter_y;
    values[18] = 1.f;
    values[19] = -1.f;
    values[20] = static_cast<float>(x) / static_cast<float>(width);
    values[21] = static_cast<float>(y) / static_cast<float>(height);
    const D3D12_RANGE no_read{0, 0}, written{0, sizeof(values)};
    void* mapped = nullptr;
    CheckHr(constants->Map(0, &no_read, &mapped), "Map(FSR2 CBV)");
    std::memcpy(mapped, values, sizeof(values));
    constants->Unmap(0, &written);

    // The explicit temporal reset does not change the game object motion or the source frame identity.
    const auto prior = Pattern::Foreground(render_,
        retain_fields_ ? 0u : ((generation_frame_ || sample.reset_probe) && frame ? frame - 1 : frame));
    const D3D12_RECT rect{LONG(box.left), LONG(box.top), LONG(box.right), LONG(box.bottom)};
    const float sky[]{.25f, sample.green, .75f, 1.f}, moving[]{.875f, .625f, .125f, 1.f}, still[4]{};
    const float delta[]{(float(prior.left) - float(box.left)) / float(x), 0.f, 0.f, 0.f};
    sample.motion_x = delta[0];
    list->ClearRenderTargetView(color_rtv_, sky, 0, nullptr);
    list->ClearRenderTargetView(color_rtv_, moving, 1, &rect);
    // Re-activate the outgoing motion target before initializing it.
    if (alias_probe_) {
      const D3D12_RESOURCE_BARRIER alias{.Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING,
                                         .Aliasing = {nullptr, motion_.Get()}};
      list->ResourceBarrier(1, &alias);
    }
    if (!sample.read_only) {
      list->ClearRenderTargetView(motion_rtv_, still, 0, nullptr);
      list->ClearRenderTargetView(motion_rtv_, delta, 1, &rect);
      list->ClearDepthStencilView(dsv_, D3D12_CLEAR_FLAG_DEPTH, reversed_depth_ ? 0.f : 1.f, 0, 0, nullptr);
      list->ClearDepthStencilView(dsv_, D3D12_CLEAR_FLAG_DEPTH, reversed_depth_ ? .75f : .25f, 0, 1, &rect);
    }
    const auto move = [&](ID3D12Resource* resource, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
      const D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                           .Transition = {resource, 0, from, to}};
      list->ResourceBarrier(1, &barrier);
    };
    move(color_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, READ);
    // The initialized static scene stays in the actual READ state across Execute/Present.
    if (!sample.read_only) {
      move(motion_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, READ);
      move(depth_.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, READ);
    }
    list->SetDescriptorHeaps(1, views_.GetAddressOf());
    list->SetComputeRootSignature(root_.Get());
    list->SetComputeRootConstantBufferView(1, constants->GetGPUVirtualAddress());
    const auto pass = [&](Step step, ID3D12Resource* output, UINT groups_x, UINT groups_y) {
      move(output, READ, WRITE);
      const auto table = (segment_ == 2 ? 4u : 0u) + 2 * turn + (step == SHARPEN);
      list->SetPipelineState(shaders_[step].Get());
      list->SetComputeRootDescriptorTable(0, {views_->GetGPUDescriptorHandleForHeapStart().ptr + table * table_stride_});
      list->Dispatch(groups_x, groups_y, 1);
    };
    if (!spatial) {
      pass(MEASURE, exposure_.Get(), 1, 1);
      move(exposure_.Get(), WRITE, READ);
    }
    if (!spatial || snorm_) {
      pass(DILATE, dilated_.Get(), (x + 7) / 8, (y + 7) / 8);
      move(dilated_.Get(), WRITE, READ);
    }
    // The spatial path reads no history. Its final PSO, input rotation and
    // destination are deliberately identical to the first temporal segment.
    auto* accumulated = history_[turn].Get();
    auto* output = segment_ == 2 ? restored_output_.Get() : output_.Get();
    pass(spatial ? SPATIAL : ACCUMULATE, accumulated, (width + 7) / 8, (height + 7) / 8);
    move(accumulated, WRITE, READ);
    pass(SHARPEN, output, (width + 15) / 16 + sample.wrong_groups, (height + 15) / 16);
    move(dilated_.Get(), READ, WRITE);
    list->SetPipelineState(shaders_[AFTER].Get());
    list->Dispatch(1, 1, 1);

    move(output, WRITE, COPY);
    if (hud_) {
      hud_->Composite(list, root_.Get(), output, back, output_size_, move);
    } else {
      list->CopyResource(back, output);
    }
    move(output, COPY, READ);
    // The scene is sampled before sharpening; its actual delivered pixel comes
    // from the swap chain. All samples retire with the existing source slot.
    const auto pixel = [&](ID3D12Resource* resource, D3D12_RESOURCE_STATES state, UINT offset, UINT col, UINT row,
                           DXGI_FORMAT format) {
      const D3D12_TEXTURE_COPY_LOCATION source{.pResource = resource,
          .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
      const D3D12_TEXTURE_COPY_LOCATION dest{.pResource = sample.buffer.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
          .PlacedFootprint = {.Offset = offset, .Footprint = {format, 1, 1, 1, STRIDE}}};
      const D3D12_BOX point{col, row, 0, col + 1, row + 1, 1};
      move(resource, state, COPY);
      list->CopyTextureRegion(&dest, 0, 0, 0, &source, &point);
      move(resource, COPY, state);
    };
    pixel(accumulated, READ, 0, 16, 16, RGBA);
    pixel(back, D3D12_RESOURCE_STATE_COPY_DEST, BLOCK, 16, 16, output_format_);
    // The status bar's solid fill is separate from the sharpening and history probes.
    if (hud_) pixel(back, D3D12_RESOURCE_STATE_COPY_DEST, HUD_OFFSET, width * 13 / 16, height / 8, output_format_);
    pixel(dilated_.Get(), WRITE, 2 * BLOCK, 0, 0, XY);
    if (snorm_ || sample.reset_probe || retain_fields_ || alias_probe_) {
      pixel(dilated_.Get(), WRITE, 3 * BLOCK, box.left + 1, box.top + 1, XY);
    }
    if (known_depth_) pixel(dilated_.Get(), WRITE, 4 * BLOCK, 1, 0, XY);
    if (sample.reset_probe) pixel(dilated_.Get(), WRITE, 5 * BLOCK, 2, 0, XY);
    move(dilated_.Get(), WRITE, READ);
    move(color_.Get(), READ, D3D12_RESOURCE_STATE_RENDER_TARGET);
    if (!retain_fields_) {
      move(motion_.Get(), READ, D3D12_RESOURCE_STATE_RENDER_TARGET);
      move(depth_.Get(), READ, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    }
    fields_initialized_ = true;
    // The produced color and its depth are unrelated to the incoming allocation.
    // Actually activate and clear the new RT after FSR, rather than merely
    // calling the observer with synthetic resource identities.
    if (alias_probe_) {
      const D3D12_RESOURCE_BARRIER alias{.Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING,
                                         .Aliasing = {nullptr, alias_target_.Get()}};
      list->ResourceBarrier(1, &alias);
      list->ClearRenderTargetView(alias_rtv_, still, 0, nullptr);
    }
    ++generation_frame_;
    sample.pending = true;
  }
};

}  // namespace nr::test::source
