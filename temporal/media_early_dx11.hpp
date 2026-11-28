/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <utility>

namespace renodx::addons::dlss5::temporal_media::early_dx11 {
using Microsoft::WRL::ComPtr;
inline thread_local ID3D11VideoProcessorOutputView* private_output = nullptr;

struct ColorPlan {
  DXGI_FORMAT input = DXGI_FORMAT_UNKNOWN;
  DXGI_COLOR_SPACE_TYPE input_space = DXGI_COLOR_SPACE_CUSTOM;
  DXGI_FORMAT rgb = DXGI_FORMAT_UNKNOWN;
  DXGI_COLOR_SPACE_TYPE rgb_space = DXGI_COLOR_SPACE_CUSTOM;
  uint32_t storage_width = 0, storage_height = 0;
  uint32_t source_width = 0, source_height = 0;
  uint32_t output_width = 0, output_height = 0;
  bool operator==(const ColorPlan&) const = default;
};

struct ReadyColor {
  ComPtr<ID3D12Resource> color;
  ComPtr<ID3D12Fence> write;
  uint64_t value = 0;
};

// One reusable analysis-only slot. Keep the producer and reader completion
// points separate; neither the decoder nor the frame owner waits for them.
class SourceColor {
 public:
  SourceColor(const ColorPlan& plan, ID3D11Device* native, ID3D12Device* consumer) : plan_(plan), producer_device_(native), consumer_device_(consumer) {
    if (native == nullptr || consumer == nullptr || plan.input == DXGI_FORMAT_UNKNOWN
        || plan.rgb == DXGI_FORMAT_UNKNOWN || plan.input_space == DXGI_COLOR_SPACE_CUSTOM
        || plan.rgb_space == DXGI_COLOR_SPACE_CUSTOM || !plan.storage_width || !plan.storage_height
        || !plan.source_width || !plan.source_height || !plan.output_width || !plan.output_height
        || plan.source_width > plan.storage_width || plan.source_height > plan.storage_height
        || plan.storage_width > INT32_MAX || plan.storage_height > INT32_MAX
        || plan.output_width > INT32_MAX || plan.output_height > INT32_MAX) return;
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC adapter_description{};
    if (FAILED(native->QueryInterface(IID_PPV_ARGS(&dxgi))) || FAILED(dxgi->GetAdapter(&adapter))
        || FAILED(adapter->GetDesc(&adapter_description))) return;
    const auto target_adapter = consumer->GetAdapterLuid();
    if (adapter_description.AdapterLuid.HighPart != target_adapter.HighPart
        || adapter_description.AdapterLuid.LowPart != target_adapter.LowPart) return;
    ComPtr<ID3D11DeviceContext> immediate;
    native->GetImmediateContext(&immediate);
    ComPtr<ID3D11Device5> device5;
    if (immediate == nullptr || immediate->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE
        || FAILED(immediate.As(&commands_)) || FAILED(immediate.As(&video_context_))
        || FAILED(immediate.As(&protection_)) || !protection_->GetMultithreadProtected()
        || FAILED(native->QueryInterface(IID_PPV_ARGS(&device5)))
        || FAILED(native->QueryInterface(IID_PPV_ARGS(&video_device_)))) return;

    const D3D11_VIDEO_PROCESSOR_CONTENT_DESC process{
        .InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE,
        .InputWidth = plan.storage_width, .InputHeight = plan.storage_height,
        .OutputWidth = plan.output_width, .OutputHeight = plan.output_height,
        .Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL};
    ComPtr<ID3D11VideoProcessorEnumerator1> capabilities;
    BOOL supported = FALSE;
    if (FAILED(video_device_->CreateVideoProcessorEnumerator(&process, &formats_))
        || FAILED(formats_.As(&capabilities))
        || FAILED(capabilities->CheckVideoProcessorFormatConversion(plan.input, plan.input_space, plan.rgb,
                                                                    plan.rgb_space, &supported))
        || !supported || FAILED(video_device_->CreateVideoProcessor(formats_.Get(), 0, &processor_))) return;
    const D3D11_TEXTURE2D_DESC shared{
        .Width = plan.output_width, .Height = plan.output_height, .MipLevels = 1, .ArraySize = 1,
        .Format = plan.rgb, .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
        .MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE};
    ComPtr<ID3D11Texture2D> rgb;
    ComPtr<IDXGIResource1> resource;
    if (FAILED(native->CreateTexture2D(&shared, nullptr, &rgb)) || FAILED(rgb.As(&resource))) return;
    constexpr D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC output_description{.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D};
    if (FAILED(video_device_->CreateVideoProcessorOutputView(rgb.Get(), formats_.Get(), &output_description, &output_))) return;
    HANDLE image_share = nullptr;
    if (FAILED(resource->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &image_share))) return;
    const auto opened = consumer->OpenSharedHandle(image_share, IID_PPV_ARGS(&shared_));
    CloseHandle(image_share);
    if (FAILED(opened) || FAILED(consumer->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&write_)))) return;
    HANDLE fence_share = nullptr;
    if (FAILED(consumer->CreateSharedHandle(write_.Get(), nullptr, GENERIC_ALL, nullptr, &fence_share))) {
      write_.Reset();
      return;
    }
    const auto fence = device5->OpenSharedFence(fence_share, IID_PPV_ARGS(&producer_fence_));
    CloseHandle(fence_share);
    if (FAILED(fence)) write_.Reset();
  }

  bool Ready() const noexcept { return producer_fence_ != nullptr; }

  bool Idle() const noexcept {
    if (!Ready() || write_value_ == UINT64_MAX) return false;
    const auto written = write_->GetCompletedValue();
    if (written == UINT64_MAX || written < write_value_) return false;
    if (read_ == nullptr) return true;
    const auto read = read_->GetCompletedValue();
    return read != UINT64_MAX && read >= read_value_;
  }

  bool Matches(const ColorPlan& plan, ID3D11Device* device, ID3D12Device* consumer) const noexcept {
    return plan_ == plan && producer_device_.Get() == device && consumer_device_ == consumer;
  }

  void MarkRead(ID3D12Fence* fence, uint64_t point) noexcept {
    read_ = fence;
    read_value_ = point;
  }

  std::optional<ReadyColor> Convert(ID3D11Texture2D* picture, UINT subresource) {
    if (!Idle() || picture == nullptr) return std::nullopt;
    D3D11_TEXTURE2D_DESC shape{};
    picture->GetDesc(&shape);
    ComPtr<ID3D11Device> actual_device;
    picture->GetDevice(&actual_device);
    if (actual_device != producer_device_ || shape.Format != plan_.input
        || shape.Width != plan_.storage_width || shape.Height != plan_.storage_height
        || shape.MipLevels != 1 || subresource >= shape.ArraySize || shape.SampleDesc.Count != 1) return std::nullopt;
    const D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC view{.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D,
        .Texture2D = {.ArraySlice = subresource}};
    ComPtr<ID3D11VideoProcessorInputView> input;
    if (FAILED(video_device_->CreateVideoProcessorInputView(picture, formats_.Get(), &view, &input))) return std::nullopt;
    protection_->Enter();
    const auto leave = [this](int*) { protection_->Leave(); };
    int turn = 0;
    const std::unique_ptr<int, decltype(leave)> protected_calls(&turn, leave);
    const RECT source{0, 0, static_cast<LONG>(plan_.source_width), static_cast<LONG>(plan_.source_height)};
    const RECT output{0, 0, static_cast<LONG>(plan_.output_width), static_cast<LONG>(plan_.output_height)};
    video_context_->VideoProcessorSetStreamColorSpace1(processor_.Get(), 0, plan_.input_space);
    video_context_->VideoProcessorSetOutputColorSpace1(processor_.Get(), plan_.rgb_space);
    video_context_->VideoProcessorSetStreamAutoProcessingMode(processor_.Get(), 0, FALSE);
    video_context_->VideoProcessorSetStreamSourceRect(processor_.Get(), 0, TRUE, &source);
    video_context_->VideoProcessorSetStreamDestRect(processor_.Get(), 0, TRUE, &output);
    video_context_->VideoProcessorSetOutputTargetRect(processor_.Get(), TRUE, &output);
    const D3D11_VIDEO_PROCESSOR_STREAM stream{.Enable = TRUE, .pInputSurface = input.Get()};
    const auto former = std::exchange(private_output, output_.Get());
    const auto result = video_context_->VideoProcessorBlt(processor_.Get(), output_.Get(), 0, 1, &stream);
    private_output = former;
    if (FAILED(result)) return std::nullopt;
    if (FAILED(commands_->Signal(producer_fence_.Get(), ++write_value_))) {
      // A real Blt may be in flight without a reportable completion point.
      // Do not reuse this allocation again.
      write_value_ = UINT64_MAX;
      return std::nullopt;
    }
    read_.Reset();
    read_value_ = 0;
    return ReadyColor{.color = shared_, .write = write_, .value = write_value_};
  }

 private:
  ColorPlan plan_;
  ComPtr<ID3D11Device> producer_device_;
  ID3D12Device* consumer_device_;  // identity only; shared resources retain it
  ComPtr<ID3D11Multithread> protection_;
  ComPtr<ID3D11DeviceContext4> commands_;
  ComPtr<ID3D11VideoContext1> video_context_;
  ComPtr<ID3D11VideoDevice> video_device_;
  ComPtr<ID3D11VideoProcessorEnumerator> formats_;
  ComPtr<ID3D11VideoProcessor> processor_;
  ComPtr<ID3D11VideoProcessorOutputView> output_;
  ComPtr<ID3D11Fence> producer_fence_;
  ComPtr<ID3D12Resource> shared_;
  ComPtr<ID3D12Fence> write_;
  ComPtr<ID3D12Fence> read_;
  uint64_t write_value_ = 0, read_value_ = 0;
};

}  // namespace renodx::addons::dlss5::temporal_media::early_dx11
