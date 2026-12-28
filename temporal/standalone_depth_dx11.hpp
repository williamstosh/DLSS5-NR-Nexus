/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <utility>

namespace renodx::addons::dlss5::temporal_backend {

class StandaloneDepthDx11 {
  using Texture11 = Microsoft::WRL::ComPtr<ID3D11Texture2D>;

  struct DepthSlotDx11 {
    Microsoft::WRL::ComPtr<ID3D11Device> device11;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext4> context11;
    Microsoft::WRL::ComPtr<ID3D12Device> device12;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue12;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader11;
    Microsoft::WRL::ComPtr<ID3D11Fence> ready11;
    Microsoft::WRL::ComPtr<ID3D12Fence> ready12, done12;
    Texture11 source, stage, shared11, motion_source, motion11, motion_stage;
    Texture11 coverage_source, coverage11;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> motion_shader;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> motion_srv;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> motion_uav;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> stage_srv;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> shared_uav;
    Microsoft::WRL::ComPtr<ID3D12Resource> shared12, motion12, coverage12;
    D3D11_TEXTURE2D_DESC motion_desc{};
    UINT width = 0, height = 0;
    DXGI_FORMAT stage_format = DXGI_FORMAT_UNKNOWN;
    bool depth_stencil = false;
    uint64_t ready_value = 0, done_value = 0;
    bool write_unfenced = false, read_unfenced = false;
    std::shared_ptr<DepthSlotDx11> next_retired;

    HRESULT SealWrite() noexcept {
      const auto next = ready_value + 1;
      const auto result = context11->Signal(ready11.Get(), next);
      context11->Flush();
      if (SUCCEEDED(result)) {
        ready_value = next;
        write_unfenced = false;
      }
      return result;
    }

    HRESULT SealRead() noexcept {
      const auto next = done_value + 1;
      const auto result = queue12->Signal(done12.Get(), next);
      if (SUCCEEDED(result)) {
        done_value = next;
        read_unfenced = false;
      }
      return result;
    }

    bool PollCompletion(ID3D11DeviceContext* locked_context) noexcept {
      if (read_unfenced && SUCCEEDED(device12->GetDeviceRemovedReason())) {
        SealRead();
      }
      if (write_unfenced && context11.Get() == locked_context && SUCCEEDED(device11->GetDeviceRemovedReason())) {
        SealWrite();
      }
      if (source != nullptr || motion_source != nullptr) {
        const auto written = ready11->GetCompletedValue();
        if ((!write_unfenced && written != UINT64_MAX && written >= ready_value)
            || FAILED(device11->GetDeviceRemovedReason())) {
          source.Reset();
          motion_source.Reset();
          coverage_source.Reset();
        }
      }
      if (source != nullptr || motion_source != nullptr) return false;
      if (!read_unfenced && done_value == 0) return true;
      const auto read = done12->GetCompletedValue();
      return (!read_unfenced && read != UINT64_MAX && read >= done_value)
             || FAILED(device12->GetDeviceRemovedReason());
    }
  };

  static void CollectRetired(std::shared_ptr<DepthSlotDx11> retired, ID3D11DeviceContext* locked_context) noexcept {
    std::shared_ptr<DepthSlotDx11> pending;
    auto* tail = &pending;
    // Driver calls and COM release can enter the host. Keep them outside the list lock.
    while (retired != nullptr) {
      auto slot = std::move(retired);
      retired = std::move(slot->next_retired);
      if (slot.use_count() == 1 && slot->PollCompletion(locked_context)) continue;
      *tail = std::move(slot);
      tail = &(*tail)->next_retired;
    }
    if (pending != nullptr) {
      std::unique_lock lock(retired_mutex_);
      *tail = std::move(retired_slots_);
      retired_slots_ = std::move(pending);
    }
  }

 public:
  class Lease {
    friend class StandaloneDepthDx11;

    std::shared_ptr<DepthSlotDx11> slot_;
    uint64_t epoch_ = 0, sequence_ = 0;

    Lease(const std::shared_ptr<DepthSlotDx11>& slot, uint64_t epoch, uint64_t sequence)
        : slot_(slot), epoch_(epoch), sequence_(sequence) {}

   public:
    Lease() = default;
    Lease(Lease&&) noexcept = default;
    Lease& operator=(Lease&&) noexcept = default;

    explicit operator bool() const noexcept { return slot_ != nullptr; }
    uint64_t Epoch() const noexcept { return epoch_; }
    uint64_t Sequence() const noexcept { return sequence_; }
    ID3D12Resource* Resource12() const noexcept { return (slot_ != nullptr ? slot_->shared12.Get() : nullptr); }
    ID3D12Resource* Motion12() const noexcept {
      return (slot_ != nullptr && slot_->motion_source != nullptr ? slot_->motion12.Get() : nullptr);
    }
    ID3D12Resource* Coverage12() const noexcept {
      return (slot_ && slot_->coverage_source ? slot_->coverage12.Get() : nullptr);
    }
    ID3D12Fence* ReadyFence() const noexcept { return (slot_ != nullptr ? slot_->ready12.Get() : nullptr); }
    uint64_t ReadyValue() const noexcept { return (slot_ != nullptr ? slot_->ready_value : 0); }

    // Fetch Motion12 and Coverage12 before consuming the lease. The closure submits all reads on
    // the capture queue and leaves them in COMMON (implicit read promotion/decay also works).
    // The slot is sealed even if it only queued a wait.
    template <typename Submit>
    HRESULT SubmitRead(Submit&& submit) {
      if (slot_ == nullptr) return E_UNEXPECTED;
      const auto slot = std::move(slot_);
      if (slot->ready11->GetCompletedValue() == UINT64_MAX || slot->ready12->GetCompletedValue() == UINT64_MAX) {
        return DXGI_ERROR_DEVICE_REMOVED;
      }
      const auto wait = slot->queue12->Wait(slot->ready12.Get(), slot->ready_value);
      if (FAILED(wait)) return wait;
      slot->read_unfenced = true;
      try {
        std::forward<Submit>(submit)(slot->shared12.Get());
      } catch (...) {
        slot->SealRead();
        throw;
      }
      return slot->SealRead();
    }
  };

  using SameDevice = bool (*)(IUnknown*, IUnknown*);

  // The embedded bytecode outlives this owner. The source callback serializes Capture,
  // Lease operations and teardown, and supplies the native interfaces under the context lock.
  // same_device resolves public GetDevice faces to their actual device in a proxy host.
  explicit StandaloneDepthDx11(std::span<const std::byte> shader, SameDevice same_device = nullptr,
                              std::span<const std::byte> motion_shader = {})
      : shader_(shader), motion_shader_(motion_shader), same_device_(same_device) {}
  StandaloneDepthDx11(const StandaloneDepthDx11&) = delete;
  StandaloneDepthDx11& operator=(const StandaloneDepthDx11&) = delete;
  ~StandaloneDepthDx11() { Retire(); }

  // Supply the matching native immediate context only while its D3D11 lock is held.
  // With no context, polling can still retire completed/removed devices and repair D3D12 tails.
  static void PollRetired(ID3D11DeviceContext* locked_context = nullptr) noexcept {
    std::shared_ptr<DepthSlotDx11> retired;
    {
      std::unique_lock lock(retired_mutex_);
      retired = std::move(retired_slots_);
    }
    CollectRetired(std::move(retired), locked_context);
  }

  void Retire(ID3D11DeviceContext* locked_context = nullptr) noexcept {
    PollRetired(locked_context);
    std::shared_ptr<DepthSlotDx11> retired;
    for (auto& slot : slots_) {
      if (slot == nullptr) continue;
      slot->next_retired = std::move(retired);
      retired = std::move(slot);
    }
    CollectRetired(std::move(retired), locked_context);
  }

  // The source owner has paired the depth texture and any SR motion with the viewport and FrameID.
  [[nodiscard]] Lease Capture(ID3D11Device* device11, ID3D11DeviceContext* context11,
                              ID3D12Device* device12, ID3D12CommandQueue* queue12,
                              ID3D11Texture2D* depth, uint64_t epoch, uint64_t sequence,
                              ID3D11Texture2D* motion = nullptr, bool keep_motion_on_invalid_depth = false,
                              ID3D11Texture2D* coverage = nullptr) {
    using Microsoft::WRL::ComPtr;
    if (device11 == nullptr || context11 == nullptr || device12 == nullptr || queue12 == nullptr
        || (depth == nullptr && motion == nullptr) || epoch == 0 || sequence == 0
        || context11->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return {};
    PollRetired(context11);

    D3D11_TEXTURE2D_DESC desc{};
    if (depth != nullptr) {
      depth->GetDesc(&desc);
    }
    bool invalid_depth = depth != nullptr && (shader_.empty() || desc.SampleDesc.Count != 1
        || desc.ArraySize != 1 || desc.MipLevels != 1);
    bool depth_stencil = (desc.BindFlags & D3D11_BIND_DEPTH_STENCIL) != 0;
    DXGI_FORMAT stage_format = DXGI_FORMAT_UNKNOWN;
    DXGI_FORMAT srv_format = DXGI_FORMAT_UNKNOWN;
    switch (desc.Format) {
      case DXGI_FORMAT_UNKNOWN:
        invalid_depth |= depth != nullptr;
        break;
      case DXGI_FORMAT_D32_FLOAT:
      case DXGI_FORMAT_R32_TYPELESS:
        stage_format = DXGI_FORMAT_R32_TYPELESS;
        srv_format = DXGI_FORMAT_R32_FLOAT;
        break;
      case DXGI_FORMAT_D24_UNORM_S8_UINT:
      case DXGI_FORMAT_R24G8_TYPELESS:
        stage_format = DXGI_FORMAT_R24G8_TYPELESS;
        srv_format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        break;
      case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
      case DXGI_FORMAT_R32G8X24_TYPELESS:
        stage_format = DXGI_FORMAT_R32G8X24_TYPELESS;
        srv_format = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
        break;
      case DXGI_FORMAT_D16_UNORM:
      case DXGI_FORMAT_R16_TYPELESS:
        stage_format = DXGI_FORMAT_R16_TYPELESS;
        srv_format = DXGI_FORMAT_R16_UNORM;
        break;
      case DXGI_FORMAT_R32_FLOAT:
      case DXGI_FORMAT_R16_FLOAT:
      case DXGI_FORMAT_R16_UNORM:
        invalid_depth |= depth_stencil;
        stage_format = srv_format = desc.Format;
        break;
      default: invalid_depth = true; break;
    }

    const auto same_device = [this](IUnknown* left, IUnknown* right) {
      if (left == nullptr || right == nullptr) return false;
      if (left == right) return true;
      if (same_device_ != nullptr) return same_device_(left, right);
      ComPtr<IUnknown> left_identity, right_identity;
      return SUCCEEDED(left->QueryInterface(IID_PPV_ARGS(&left_identity)))
             && SUCCEEDED(right->QueryInterface(IID_PPV_ARGS(&right_identity)))
             && left_identity.Get() == right_identity.Get();
    };
    if (depth != nullptr) {
      ComPtr<ID3D11Device> depth_device;
      depth->GetDevice(&depth_device);
      if (!same_device(depth_device.Get(), device11)) return {};
    }
    if (invalid_depth) {
      if (!keep_motion_on_invalid_depth || motion == nullptr) return {};
      depth = nullptr;
      desc = {};
      depth_stencil = false;
      stage_format = srv_format = DXGI_FORMAT_UNKNOWN;
    }

    std::shared_ptr<DepthSlotDx11>* reusable = nullptr;
    std::shared_ptr<DepthSlotDx11>* available = nullptr;
    for (auto& slot : slots_) {
      if (slot != nullptr) {
        if (slot.use_count() != 1 || !slot->PollCompletion(context11)) continue;
        const auto written = slot->ready11->GetCompletedValue();
        const auto read = slot->done12->GetCompletedValue();
        if (reusable == nullptr && !slot->write_unfenced && !slot->read_unfenced
            && written != UINT64_MAX && written >= slot->ready_value && read != UINT64_MAX && read >= slot->done_value
            && slot->device11.Get() == device11
            && slot->context11.Get() == context11 && slot->device12.Get() == device12 && slot->queue12.Get() == queue12
            && slot->width == desc.Width && slot->height == desc.Height && slot->stage_format == stage_format
            && slot->depth_stencil == depth_stencil) {
          reusable = &slot;
        }
      }
      if (available == nullptr || (*available != nullptr && slot == nullptr)) {
        available = &slot;
      }
    }
    if (reusable == nullptr && available == nullptr) return {};

    const auto open_shared_texture = [&](const D3D11_TEXTURE2D_DESC& desc, Texture11* texture11,
                                         ComPtr<ID3D12Resource>* texture12) {
      auto result = device11->CreateTexture2D(&desc, nullptr, texture11->GetAddressOf());
      if (FAILED(result)) return result;
      ComPtr<IDXGIResource1> dxgi_shared;
      result = texture11->As(&dxgi_shared);
      if (FAILED(result)) return result;
      HANDLE handle = nullptr;
      result = dxgi_shared->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &handle);
      if (FAILED(result)) return result;
      result = device12->OpenSharedHandle(handle, IID_PPV_ARGS(texture12->GetAddressOf()));
      CloseHandle(handle);
      return result;
    };

    auto& slot = *(reusable != nullptr ? reusable : available);
    if (reusable == nullptr) {
      ComPtr<ID3D11Device> context_device;
      ComPtr<ID3D12Device> queue_device;
      context11->GetDevice(&context_device);
      if (!same_device(context_device.Get(), device11) || queue12->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT
          || FAILED(queue12->GetDevice(IID_PPV_ARGS(&queue_device))) || !same_device(queue_device.Get(), device12)) return {};

      ComPtr<IDXGIDevice> dxgi_device;
      ComPtr<IDXGIAdapter> adapter;
      DXGI_ADAPTER_DESC adapter_desc{};
      if (FAILED(device11->QueryInterface(IID_PPV_ARGS(&dxgi_device)))
          || FAILED(dxgi_device->GetAdapter(&adapter)) || FAILED(adapter->GetDesc(&adapter_desc))) return {};
      const auto luid12 = device12->GetAdapterLuid();
      if (adapter_desc.AdapterLuid.LowPart != luid12.LowPart || adapter_desc.AdapterLuid.HighPart != luid12.HighPart) return {};

      auto next = std::make_shared<DepthSlotDx11>();
      next->device11 = device11;
      next->device12 = device12;
      next->queue12 = queue12;
      next->width = desc.Width;
      next->height = desc.Height;
      next->stage_format = stage_format;
      next->depth_stencil = depth_stencil;

      D3D11_TEXTURE2D_DESC stage_desc{
          .Width = desc.Width, .Height = desc.Height, .MipLevels = 1, .ArraySize = 1, .Format = stage_format,
          .SampleDesc = desc.SampleDesc, .Usage = D3D11_USAGE_DEFAULT,
          .BindFlags = UINT{D3D11_BIND_SHADER_RESOURCE} | (depth_stencil ? UINT{D3D11_BIND_DEPTH_STENCIL} : 0u)};
      const D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc{
          .Format = srv_format, .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, .Texture2D = {.MipLevels = 1}};
      if (FAILED(context11->QueryInterface(IID_PPV_ARGS(&next->context11)))) return {};
      const D3D11_TEXTURE2D_DESC shared_desc{
          .Width = desc.Width, .Height = desc.Height, .MipLevels = 1, .ArraySize = 1, .Format = DXGI_FORMAT_R32_FLOAT,
          .SampleDesc = {.Count = 1}, .Usage = D3D11_USAGE_DEFAULT,
          .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
          .MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED};
      if (depth != nullptr
          && (FAILED(device11->CreateComputeShader(shader_.data(), shader_.size(), nullptr, &next->shader11))
              || FAILED(device11->CreateTexture2D(&stage_desc, nullptr, &next->stage))
              || FAILED(device11->CreateShaderResourceView(next->stage.Get(), &srv_desc, &next->stage_srv))
              || FAILED(open_shared_texture(shared_desc, &next->shared11, &next->shared12))
              || FAILED(device11->CreateUnorderedAccessView(next->shared11.Get(), nullptr, &next->shared_uav)))) {
        if (!keep_motion_on_invalid_depth || motion == nullptr) return {};
        // No D11 commands or fence values were issued for the failed depth setup.
        depth = nullptr;
        next->width = next->height = 0;
        next->stage_format = DXGI_FORMAT_UNKNOWN;
        next->depth_stencil = false;
        next->shader11.Reset();
        next->stage.Reset();
        next->stage_srv.Reset();
        next->shared11.Reset();
        next->shared12.Reset();
        next->shared_uav.Reset();
      }

      ComPtr<ID3D11Device5> device11_fence;
      HANDLE handle = nullptr;
      if (FAILED(device11->QueryInterface(IID_PPV_ARGS(&device11_fence)))
          || FAILED(device12->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&next->done12)))
          || FAILED(device12->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&next->ready12)))
          || FAILED(device12->CreateSharedHandle(next->ready12.Get(), nullptr, GENERIC_ALL, nullptr, &handle))) return {};
      const auto open_fence = device11_fence->OpenSharedFence(handle, IID_PPV_ARGS(&next->ready11));
      CloseHandle(handle);
      if (FAILED(open_fence)) return {};
      slot = std::move(next);
    }

    if (motion != nullptr) {
      D3D11_TEXTURE2D_DESC motion_desc{};
      motion->GetDesc(&motion_desc);
      ComPtr<ID3D11Device> motion_device;
      motion->GetDevice(&motion_device);
      if (motion_desc.SampleDesc.Count == 1 && motion_desc.MipLevels == 1 && motion_desc.ArraySize == 1
          && (motion_desc.Format == DXGI_FORMAT_R16G16_FLOAT || motion_desc.Format == DXGI_FORMAT_R32G32_FLOAT
              || motion_desc.Format == DXGI_FORMAT_R16G16_SNORM)
          && same_device(motion_device.Get(), device11)) {
        if (slot->motion_desc.Format != motion_desc.Format || slot->motion_desc.Width != motion_desc.Width
            || slot->motion_desc.Height != motion_desc.Height) {
          slot->motion_desc = {};
          slot->coverage11.Reset();
          slot->coverage12.Reset();
          slot->motion11.Reset();
          slot->motion12.Reset();
          slot->motion_stage.Reset();
          slot->motion_srv.Reset();
          slot->motion_uav.Reset();
          D3D11_FEATURE_DATA_FORMAT_SUPPORT2 support{.InFormat = motion_desc.Format};
          const auto unsupported = [](HRESULT result) {
            return result == DXGI_ERROR_UNSUPPORTED || result == E_INVALIDARG || result == DXGI_ERROR_INVALID_CALL;
          };
          HRESULT result = DXGI_ERROR_UNSUPPORTED;
          if (FAILED(device11->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT2, &support, sizeof(support)))
              || (support.OutFormatSupport2 & D3D11_FORMAT_SUPPORT2_SHAREABLE) != 0) {
            D3D11_TEXTURE2D_DESC shared_desc{
                .Width = motion_desc.Width, .Height = motion_desc.Height, .MipLevels = 1, .ArraySize = 1,
                .Format = motion_desc.Format, .SampleDesc = {.Count = 1}, .Usage = D3D11_USAGE_DEFAULT,
                .MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED};
            UINT format_support = 0;
            device11->CheckFormatSupport(motion_desc.Format, &format_support);
            constexpr std::pair<UINT, UINT> BIND_OPTIONS[]{
                {0, 0}, {D3D11_FORMAT_SUPPORT_RENDER_TARGET, D3D11_BIND_RENDER_TARGET},
                {D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW, D3D11_BIND_UNORDERED_ACCESS}};
            for (const auto& [required, bind] : BIND_OPTIONS) {
              if ((format_support & required) != required) continue;
              shared_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | bind;
              Texture11 shared11;
              ComPtr<ID3D12Resource> shared12;
              result = open_shared_texture(shared_desc, &shared11, &shared12);
              if (SUCCEEDED(result) && shared12->GetDesc().Format == motion_desc.Format) {
                slot->motion11 = std::move(shared11);
                slot->motion12 = std::move(shared12);
                break;
              }
              if (SUCCEEDED(result)) {
                result = DXGI_ERROR_UNSUPPORTED;
              }
              if (!unsupported(result)) break;
            }
          }
          // Match the ordinary D3D11 bridge: when RG32 cannot be shared,
          // expand the channel count without changing either vector component.
          if (slot->motion12 == nullptr && unsupported(result)
              && motion_desc.Format == DXGI_FORMAT_R32G32_FLOAT && !motion_shader_.empty()) {
            D3D11_TEXTURE2D_DESC stage_desc{
                .Width = motion_desc.Width, .Height = motion_desc.Height, .MipLevels = 1, .ArraySize = 1,
                .Format = motion_desc.Format, .SampleDesc = {.Count = 1}, .Usage = D3D11_USAGE_DEFAULT,
                .BindFlags = D3D11_BIND_SHADER_RESOURCE};
            auto shared_desc = stage_desc;
            shared_desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
            shared_desc.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;
            shared_desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED;
            Texture11 stage, shared11;
            ComPtr<ID3D11ShaderResourceView> srv;
            ComPtr<ID3D11UnorderedAccessView> uav;
            ComPtr<ID3D12Resource> shared12;
            if (slot->motion_shader == nullptr) {
              result = device11->CreateComputeShader(motion_shader_.data(), motion_shader_.size(),
                                                     nullptr, &slot->motion_shader);
            } else {
              result = S_OK;
            }
            if (SUCCEEDED(result)) result = device11->CreateTexture2D(&stage_desc, nullptr, &stage);
            if (SUCCEEDED(result)) result = device11->CreateShaderResourceView(stage.Get(), nullptr, &srv);
            if (SUCCEEDED(result)) result = open_shared_texture(shared_desc, &shared11, &shared12);
            if (SUCCEEDED(result) && shared12->GetDesc().Format != shared_desc.Format) result = DXGI_ERROR_UNSUPPORTED;
            if (SUCCEEDED(result)) result = device11->CreateUnorderedAccessView(shared11.Get(), nullptr, &uav);
            if (SUCCEEDED(result)) {
              slot->motion_stage = std::move(stage);
              slot->motion_srv = std::move(srv);
              slot->motion_uav = std::move(uav);
              slot->motion11 = std::move(shared11);
              slot->motion12 = std::move(shared12);
            }
          }
          // Remember an unsupported shape so it doesn't try to allocate a twin again every frame.
          if (SUCCEEDED(result) || unsupported(result)) {
            slot->motion_desc = motion_desc;
          }
        }
        if (slot->motion12 != nullptr) {
          slot->motion_source = motion;
          // The decoder writes an R8_UINT tag for every UV texel. Keep it on
          // this same slot and signal, without coupling the lifetime of D to M.
          if (coverage) {
            if (!slot->coverage12) {
              D3D11_TEXTURE2D_DESC tags{
                  .Width = motion_desc.Width, .Height = motion_desc.Height, .MipLevels = 1, .ArraySize = 1,
                  .Format = DXGI_FORMAT_R8_UINT, .SampleDesc = {.Count = 1}, .Usage = D3D11_USAGE_DEFAULT,
                  .BindFlags = D3D11_BIND_SHADER_RESOURCE,
                  .MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED};
              if (FAILED(open_shared_texture(tags, &slot->coverage11, &slot->coverage12))) {
                slot->coverage11.Reset();
                slot->coverage12.Reset();
              }
            }
            if (slot->coverage12) slot->coverage_source = coverage;
          }
        }
      }
    }

    if (depth == nullptr && slot->motion_source == nullptr) return {};
    slot->source = depth;
    slot->write_unfenced = true;
    ComPtr<ID3D11Predicate> predicate;
    BOOL predicate_value = FALSE;
    context11->GetPredication(&predicate, &predicate_value);
    if (predicate != nullptr) {
      context11->SetPredication(nullptr, FALSE);
    }
    if (slot->motion_source != nullptr) {
      context11->CopyResource(slot->motion_stage != nullptr ? slot->motion_stage.Get() : slot->motion11.Get(),
                              slot->motion_source.Get());
      if (slot->coverage_source) context11->CopyResource(slot->coverage11.Get(), slot->coverage_source.Get());
    }
    if (depth != nullptr) {
      // The private textures cannot alias application bindings. The copy
      // also works when the source DSV is still bound for output.
      context11->CopySubresourceRegion(slot->stage.Get(), 0, 0, 0, 0, depth, 0, nullptr);
    }
    if (depth != nullptr || (slot->motion_source != nullptr && slot->motion_stage != nullptr)) {
      ComPtr<ID3D11ComputeShader> saved_shader;
      ComPtr<ID3D11ShaderResourceView> saved_srv;
      ComPtr<ID3D11UnorderedAccessView> saved_uav;
      std::array<ID3D11ClassInstance*, D3D11_SHADER_MAX_INTERFACES> instances{};
      UINT instance_count = static_cast<UINT>(instances.size());
      context11->CSGetShader(&saved_shader, instances.data(), &instance_count);
      context11->CSGetShaderResources(0, 1, &saved_srv);
      context11->CSGetUnorderedAccessViews(0, 1, &saved_uav);
      const auto convert = [&](ID3D11ComputeShader* shader, ID3D11ShaderResourceView* srv,
                               ID3D11UnorderedAccessView* uav, UINT width, UINT height) {
        context11->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
        context11->CSSetShaderResources(0, 1, &srv);
        context11->CSSetShader(shader, nullptr, 0);
        context11->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
      };
      if (slot->motion_source != nullptr && slot->motion_stage != nullptr) {
        convert(slot->motion_shader.Get(), slot->motion_srv.Get(), slot->motion_uav.Get(),
                slot->motion_desc.Width, slot->motion_desc.Height);
      }
      if (depth != nullptr) {
        convert(slot->shader11.Get(), slot->stage_srv.Get(), slot->shared_uav.Get(), desc.Width, desc.Height);
      }
      constexpr UINT KEEP_COUNTER = static_cast<UINT>(-1);
      context11->CSSetUnorderedAccessViews(0, 1, saved_uav.GetAddressOf(), &KEEP_COUNTER);
      context11->CSSetShaderResources(0, 1, saved_srv.GetAddressOf());
      context11->CSSetShader(saved_shader.Get(), instances.data(), instance_count);
      for (UINT i = 0; i < instance_count; ++i) {
        if (instances[i] != nullptr) {
          instances[i]->Release();
        }
      }
    }
    if (predicate != nullptr) {
      context11->SetPredication(predicate.Get(), predicate_value);
    }
    if (FAILED(slot->SealWrite())) return {};
    return Lease(slot, epoch, sequence);
  }

 private:
  inline static std::shared_mutex retired_mutex_;
  inline static std::shared_ptr<DepthSlotDx11> retired_slots_;
  std::span<const std::byte> shader_, motion_shader_;
  SameDevice same_device_;
  std::array<std::shared_ptr<DepthSlotDx11>, 3> slots_;
};

}  // namespace renodx::addons::dlss5::temporal_backend
