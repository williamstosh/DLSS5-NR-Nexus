/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once
#include "layer_view_consumed.hpp"
#include "layer_view_native.hpp"
#include "layer_view_final_state.hpp"
#include "../bridge/shared_dx11_twin.hpp"

#include <d3d11_4.h>
#include <vector>
#include <utility>

namespace renodx::addons::dlss5::ui::layer_view {

// Use the actual typed SRV whenever it exists. Typeless allocations common
// to NGX/FSR/Bridge are exposed as their read-only view, not converted.
inline DXGI_FORMAT FloatView(DXGI_FORMAT format, bool depth = false) noexcept {
  switch (format) {
    case DXGI_FORMAT_R16_TYPELESS: return depth ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R16_FLOAT;
    case DXGI_FORMAT_R32_TYPELESS: return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_R24G8_TYPELESS: return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    case DXGI_FORMAT_R32G8X24_TYPELESS: return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
    case DXGI_FORMAT_R16G16_TYPELESS: return DXGI_FORMAT_R16G16_FLOAT;
    case DXGI_FORMAT_R32G32_TYPELESS: return DXGI_FORMAT_R32G32_FLOAT;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_R32G32B32A32_TYPELESS: return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_D16_UNORM:
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
    case DXGI_FORMAT_D32_FLOAT:
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT: return DXGI_FORMAT_UNKNOWN; // typed DSV allocations are not SRVs
    default: return format;
  }
}

using Ready = std::function<bool(uintptr_t)>;
using Retired = std::function<bool()>;

// Only the actual selected GUI host can request a cross-API preview twin.
// The pointer is lifetime-owned, and changes only on host/route transitions.
inline std::mutex dx11_gui_mutex;
inline std::atomic<reshade::api::effect_runtime*> dx11_gui_owner{nullptr};
inline ComPtr<ID3D11Device> dx11_gui_device;

inline void SetDx11GuiDevice(reshade::api::effect_runtime* runtime, ID3D11Device* device) {
  if (!device && !dx11_gui_owner.load(std::memory_order_acquire)) return;
  std::lock_guard lock(dx11_gui_mutex);
  if (dx11_gui_device.Get() != device) {
    dx11_gui_device = device;
  }
  dx11_gui_owner.store(device ? runtime : nullptr, std::memory_order_release);
}
inline void ForgetDx11GuiDevice(reshade::api::effect_runtime* runtime) {
  if (dx11_gui_owner.load(std::memory_order_acquire) != runtime) return;
  std::lock_guard lock(dx11_gui_mutex);
  if (dx11_gui_owner.load(std::memory_order_relaxed) == runtime) {
    dx11_gui_device.Reset();
    dx11_gui_owner.store(nullptr, std::memory_order_release);
  }
}
inline ComPtr<ID3D11Device> ReadDx11GuiDevice() {
  if (!dx11_gui_owner.load(std::memory_order_acquire)) return {};
  std::lock_guard lock(dx11_gui_mutex);
  return dx11_gui_device;
}

inline bool WantsHistory(Request request) noexcept { return request.mode == Mode::VECTOR_CHECK || request.mode == Mode::ALL; }

// Output only: source owners retain the game's actual SRV lifetime. Each
// diagnostic output remains leased until both its real producer retirement
// and every presentation reader's own completion. The preview budget is
// independent of the production model/Frame Generation slot decisions.
template <typename Surface>
std::shared_ptr<Surface> AcquireSurface(std::vector<std::shared_ptr<Surface>>& pool) {
  for (auto& surface : pool) {
    if (surface->retired && surface->retired()) surface->previous.reset();
    if (surface.use_count() == 1 && (!surface->retired || surface->retired())) return surface;
  }
  if (pool.size() >= 8) return {};
  return pool.emplace_back(std::make_shared<Surface>());
}

inline void DiagnosticBarrier(ID3D12GraphicsCommandList* commands, ID3D12Resource* texture,
                              D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
  if (!texture || before == after) return;
  const D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
      .Transition = {texture, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after}};
  commands->ResourceBarrier(1, &barrier);
}

struct SurfaceDx12 {
  RendererDx12 renderer;
  ComPtr<ID3D12Resource> image, history;
  std::shared_ptr<SurfaceDx12> previous;
  Retired retired;
  Ready ready;
  Ready ordered_read;
  Details details;
  Request request;
  DXGI_FORMAT history_format = DXGI_FORMAT_UNKNOWN;
  std::array<uint32_t, 2> size{}, history_size{};
  bool history_valid = false;
  ComPtr<ID3D11Device> shared_device;
  ComPtr<ID3D11Texture2D> shared_image;
  HANDLE shared_handle = nullptr;
  ~SurfaceDx12() { if (shared_handle) CloseHandle(shared_handle); }
};

inline constexpr auto DIAGNOSTIC_READ = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

class CaptureDx12 {
 public:
  // Call after the original consumer SDK succeeds, on its actual list. The
  // caller supplies the resources' real states at that point, and owner-
  // specific submission/read/retirement callbacks, never an inferred fence.
  bool Record(ID3D12GraphicsCommandList* commands, Details details, Inputs in, NativeBindingsDx12 source,
              const std::array<D3D12_RESOURCE_STATES, 3>& states, Ready ready, Retired retired,
              bool ordered_history = false,
              std::shared_ptr<const Preview>* deferred = nullptr,
              ID3D12Fence* history_queue_fence = nullptr, Ready ordered_read = {}) noexcept {
    const auto request = GetRequest();
    if (request.mode == Mode::OFF || request.consumer != details.consumer) return false;
    try {
      StampDetails(details);
      const auto size = PreviewExtent(details.render_width ? details.render_width : details.output_width,
                                      details.render_height ? details.render_height : details.output_height);
      if (!size[0] || !size[1]) return false;
      ComPtr<ID3D12Device> device;
      if (FAILED(commands->GetDevice(IID_PPV_ARGS(&device)))) return false;
      auto surface = AcquireSurface(pool_);
      if (!surface) return false;
      surface->ready = std::move(ready);
      surface->retired = std::move(retired);
      surface->ordered_read = std::move(ordered_read);
      surface->details = details;
      surface->request = request;
      surface->previous.reset();
      surface->history_valid = false;
      // The selected GUI API determines the private preview transport, not
      // the consumer API or backend. NR, SR and FG can all record on D3D12
      // while the real GUI belongs to D3D11.
      const auto gui_device = ReadDx11GuiDevice();
      const auto target_rest = gui_device ? D3D12_RESOURCE_STATE_COMMON : DIAGNOSTIC_READ;
      if (surface->size != size || !surface->image || surface->shared_device.Get() != gui_device.Get()) {
        if (surface->shared_handle) CloseHandle(std::exchange(surface->shared_handle, nullptr));
        surface->image.Reset();
        surface->shared_image.Reset();
        surface->shared_device.Reset();
        if (gui_device) {
          const auto hr = bridge::CreateSharedDx11Twin(gui_device.Get(), device.Get(), size[0], size[1],
              DXGI_FORMAT_R16G16B16A16_FLOAT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS,
              surface->shared_image.GetAddressOf(), surface->image.GetAddressOf(), &surface->shared_handle);
          if (FAILED(hr)) return false;
          surface->shared_device = gui_device;
        } else {
          const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
          const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
              .Width = size[0], .Height = size[1], .DepthOrArraySize = 1, .MipLevels = 1,
              .Format = DXGI_FORMAT_R16G16B16A16_FLOAT, .SampleDesc = {1, 0},
              .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
          if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE,
                                              &desc, target_rest, nullptr, IID_PPV_ARGS(&surface->image)))) return false;
        }
        surface->size = size;
      }
      // An inaccessible optional sampled plane is absent in the view, not a
      // reason to discard the other independently usable SDK binding.
      const auto readable = [](NativePlaneDx12& plane) {
        if (!plane.resource) return;
        const auto desc = plane.resource->GetDesc();
        if (plane.format == DXGI_FORMAT_UNKNOWN || desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D
            || desc.SampleDesc.Count != 1 || desc.DepthOrArraySize != 1
            || plane.mip >= desc.MipLevels || (desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE)) plane = {};
      };
      readable(source.depth); readable(source.motion); readable(source.current);
      in.mode = request.mode;
      in.opacity = request.opacity;
      in.width = size[0];
      in.height = size[1];
      in.output_encoding = Encoding::SDR;
      source.target = surface->image.Get();
      source.target_format = DXGI_FORMAT_R16G16B16A16_FLOAT;

      // Picture comparison uses only adjacent accepted bases of the same
      // consumer and actual color region. The ordered queue can consume its
      // preceding private copy; readers on another queue require its proof.
      in.history = false;
      const char* history_status = WantsHistory(request) ? "no_current_picture" : nullptr;
      if (WantsHistory(request) && source.current.resource && in.current.width && in.current.height) {
        const std::array color_size{in.current.width, in.current.height};
        const auto prev = last_.lock();
        if (!prev || prev == surface) history_status = "no_previous_capture";
        else if (prev->request.generation != request.generation) history_status = "request_changed";
        else if (prev->details.context != details.context || prev->details.epoch != details.epoch) history_status = "source_changed";
        else if (details.sequence && (!prev->details.sequence || details.sequence != prev->details.sequence + 1u)) history_status = "not_consecutive";
        else if (details.reset) history_status = "reset";
        else if (!prev->history_valid) history_status = "previous_copy_unavailable";
        else if (prev->history_size != color_size || prev->history_format != source.current.format) history_status = "picture_layout_changed";
        else {
          const bool completed = !ordered_history && prev->ready && prev->ready(0);
          const bool queue_ordered = !ordered_history && !completed && history_queue_fence && prev->ordered_read
              && prev->ordered_read(reinterpret_cast<uintptr_t>(history_queue_fence));
          history_status = ordered_history ? "owner_ordered" : completed ? "completed"
              : queue_ordered ? "queue_ordered" : "previous_not_ready";
          if (ordered_history || completed || queue_ordered) {
            surface->previous = prev;
            source.previous = {prev->history.Get(), prev->history_format};
            in.previous = {.x = 0, .y = 0, .width = color_size[0], .height = color_size[1]};
            in.history = true;
          }
        }
        const auto desc = source.current.resource->GetDesc();
        if (desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.SampleDesc.Count == 1
            && desc.Width >= uint64_t(in.current.x) + in.current.width && desc.Height >= uint64_t(in.current.y) + in.current.height) {
          const bool recreate = surface->history_size != color_size || surface->history_format != source.current.format
              || !surface->history;
          if (recreate) {
            auto copy = desc;
            copy.Width = color_size[0]; copy.Height = color_size[1];
            copy.DepthOrArraySize = 1; copy.MipLevels = 1; copy.Flags = D3D12_RESOURCE_FLAG_NONE;
            const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
            surface->history.Reset();
            if (SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &copy, DIAGNOSTIC_READ,
                                                           nullptr, IID_PPV_ARGS(&surface->history)))) {
              surface->history_size = color_size;
              surface->history_format = source.current.format;
            }
          }
          if (surface->history) {
            const auto src = source.current.resource;
            DiagnosticBarrier(commands, src, states[2], D3D12_RESOURCE_STATE_COPY_SOURCE);
            DiagnosticBarrier(commands, surface->history.Get(), DIAGNOSTIC_READ, D3D12_RESOURCE_STATE_COPY_DEST);
            const D3D12_TEXTURE_COPY_LOCATION dest{.pResource = surface->history.Get(),
                .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
            const D3D12_TEXTURE_COPY_LOCATION input{.pResource = src, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
                .SubresourceIndex = source.current.mip};
            const D3D12_BOX rect{in.current.x, in.current.y, 0, in.current.x + in.current.width, in.current.y + in.current.height, 1};
            commands->CopyTextureRegion(&dest, 0, 0, 0, &input, &rect);
            DiagnosticBarrier(commands, surface->history.Get(), D3D12_RESOURCE_STATE_COPY_DEST, DIAGNOSTIC_READ);
            DiagnosticBarrier(commands, src, D3D12_RESOURCE_STATE_COPY_SOURCE, states[2]);
            surface->history_valid = true;
          }
        }
      }
      if (!WantsHistory(request)) source.current = {};
      if (request.mode != Mode::DEPTH && request.mode != Mode::ALL) source.depth = {};
      if (request.mode == Mode::DEPTH) source.motion = {};
      const std::array planes{source.depth.resource, source.motion.resource, source.current.resource};
      bool drawn = false;
      {
        struct Restore {
          ID3D12GraphicsCommandList* commands;
          std::array<ID3D12Resource*, 3> planes;
          const std::array<D3D12_RESOURCE_STATES, 3>& states;
          ID3D12Resource* image;
          D3D12_RESOURCE_STATES target_rest;
          std::array<bool, 3> changed{};
          ~Restore() {
            DiagnosticBarrier(commands, image, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, target_rest);
            for (size_t i = 0; i < planes.size(); ++i) {
              if (changed[i]) DiagnosticBarrier(commands, planes[i], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, states[i]);
            }
          }
        } restore{commands, planes, states, surface->image.Get(), target_rest};
        for (size_t i = 0; i < planes.size(); ++i) {
          if (planes[i] && (states[i] & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) == 0
              && std::find(planes.begin(), planes.begin() + i, planes[i]) == planes.begin() + i) {
            DiagnosticBarrier(commands, planes[i], states[i], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            restore.changed[i] = true;
          }
        }
        DiagnosticBarrier(commands, surface->image.Get(), target_rest, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        drawn = surface->renderer.Record(commands, in, source, 0);
      }
      last_ = surface;
      if (drawn) {
        auto preview = std::make_shared<Preview>(Preview{.details = details, .request = request,
            .width = size[0], .height = size[1], .resource = reinterpret_cast<uintptr_t>(surface->image.Get()),
            .shared_handle = reinterpret_cast<uintptr_t>(surface->shared_handle), .lease = surface, .ready = surface->ready,
            .history_status = history_status, .history_copied = surface->history_valid});
        if (deferred) *deferred = std::move(preview);
        else PublishPreview(std::move(preview));
      }
      return drawn;
    } catch (...) {
      // A diagnostic failure is not a model/scene failure.
      return false;
    }
  }

 private:
  std::vector<std::shared_ptr<SurfaceDx12>> pool_;
  std::weak_ptr<SurfaceDx12> last_;
};

struct SurfaceDx11 {
  RendererDx11 renderer;
  ComPtr<ID3D11Texture2D> image, history;
  ComPtr<ID3D11UnorderedAccessView> output;
  ComPtr<ID3D11ShaderResourceView> history_view;
  std::shared_ptr<SurfaceDx11> previous;
  Retired retired;
  Ready ready;
  Details details;
  Request request;
  std::array<uint32_t, 2> size{}, history_size{};
  DXGI_FORMAT history_format = DXGI_FORMAT_UNKNOWN;
  bool history_valid = false;
  ComPtr<ID3D12Device> final_device;
  ComPtr<ID3D12Resource> shared_twin;
  HANDLE shared_handle = nullptr;
  ~SurfaceDx11() { if (shared_handle) CloseHandle(shared_handle); }
};

class CaptureDx11 {
 public:
  // Called while the accepted SR/NR frame's actual private context is live.
  // The caller provides its existing immediate fence, not another flush.
  bool Record(ID3D11DeviceContext* context, Details details, Inputs in,
              ID3D11Resource* depth, ID3D11Resource* motion, ID3D11Resource* color,
              ID3D11Fence* fence, uint64_t completion) noexcept {
    const auto request = GetRequest();
    if (request.mode == Mode::OFF || request.consumer != details.consumer) return false;
    try {
      StampDetails(details);
      ComPtr<ID3D11Device> device;
      context->GetDevice(&device);
      if (!device) return false;
      const auto size = PreviewExtent(details.render_width ? details.render_width : details.output_width,
                                      details.render_height ? details.render_height : details.output_height);
      if (!size[0] || !size[1]) return false;
      auto surface = AcquireSurface(pool_);
      if (!surface) return false;
      const ComPtr<ID3D11Fence> signal(fence);
      surface->ready = [signal, completion](uintptr_t) {
        if (!signal || !completion) return false;
        const auto value = signal->GetCompletedValue();
        return value != UINT64_MAX && value >= completion;
      };
      surface->retired = [signal, completion] {
        return signal && completion && signal->GetCompletedValue() >= completion;
      };
      surface->details = details; surface->request = request; surface->previous.reset();
      surface->history_valid = false;
      const auto final_device = ReadFinalGuiDevice();
      if (!surface->image || !surface->output || surface->size != size || surface->final_device.Get() != final_device.Get()) {
        surface->output.Reset(); surface->image.Reset();
        surface->shared_twin.Reset(); surface->final_device.Reset();
        if (surface->shared_handle) CloseHandle(std::exchange(surface->shared_handle, nullptr));
        const D3D11_TEXTURE2D_DESC desc{.Width = size[0], .Height = size[1], .MipLevels = 1, .ArraySize = 1,
            .Format = DXGI_FORMAT_R16G16B16A16_FLOAT, .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_DEFAULT,
            .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE};
        if (final_device) {
          bridge::CreateSharedDx11Twin(device.Get(), final_device.Get(), size[0], size[1],
              desc.Format, desc.BindFlags, surface->image.GetAddressOf(), surface->shared_twin.GetAddressOf(),
              &surface->shared_handle);
        }
        surface->final_device = final_device;
        if (!surface->image && FAILED(device->CreateTexture2D(&desc, nullptr, &surface->image))) return false;
        if (FAILED(device->CreateUnorderedAccessView(surface->image.Get(), nullptr, &surface->output))) return false;
        surface->size = size;
      }
      const auto view = [&](ID3D11Resource* resource, bool is_depth) {
        ComPtr<ID3D11ShaderResourceView> result;
        if (!resource) return result;
        ComPtr<ID3D11Texture2D> texture;
        if (FAILED(resource->QueryInterface(IID_PPV_ARGS(&texture)))) return result;
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        if (desc.SampleDesc.Count != 1 || desc.ArraySize != 1 || !(desc.BindFlags & D3D11_BIND_SHADER_RESOURCE)) return result;
        const auto format = FloatView(desc.Format, is_depth);
        if (format == DXGI_FORMAT_UNKNOWN) return result;
        const D3D11_SHADER_RESOURCE_VIEW_DESC srv{.Format = format,
            .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, .Texture2D = {0, 1}};
        device->CreateShaderResourceView(texture.Get(), &srv, &result);
        return result;
      };
      const auto dv = (request.mode == Mode::DEPTH || request.mode == Mode::ALL) ? view(depth, true) : ComPtr<ID3D11ShaderResourceView>{};
      const auto mv = (request.mode != Mode::DEPTH) ? view(motion, false) : ComPtr<ID3D11ShaderResourceView>{};
      const auto cv = WantsHistory(request) ? view(color, false) : ComPtr<ID3D11ShaderResourceView>{};
      // Store these exact resolved views until the corresponding queue fence.
      // The D3D11 command stream retains its referenced SRVs independently.
      NativeBindingsDx11 bindings{.depth = dv.Get(), .motion = mv.Get(), .current = cv.Get(), .target = surface->output.Get()};
      in.mode = request.mode; in.opacity = request.opacity; in.width = size[0]; in.height = size[1];
      in.output_encoding = Encoding::SDR; in.history = false;
      if (cv && color && in.current.width && in.current.height) {
        ComPtr<ID3D11Texture2D> texture;
        if (SUCCEEDED(color->QueryInterface(IID_PPV_ARGS(&texture)))) {
          D3D11_TEXTURE2D_DESC desc{};
          texture->GetDesc(&desc);
          const std::array color_size{in.current.width, in.current.height};
          const auto format = FloatView(desc.Format);
          const auto prev = last_.lock();
          if (prev && prev != surface && prev->request.generation == request.generation
              && prev->details.context == details.context && prev->details.epoch == details.epoch && !details.reset
              && (!details.sequence || (prev->details.sequence && prev->details.sequence + 1u == details.sequence))
              && prev->history_valid && prev->history_view && prev->history_size == color_size && prev->history_format == format) {
            surface->previous = prev;
            bindings.previous = prev->history_view.Get();
            in.previous = {.width = color_size[0], .height = color_size[1]};
            in.history = true;
          }
          const bool current_in_range = desc.Width >= uint64_t(in.current.x) + in.current.width
              && desc.Height >= uint64_t(in.current.y) + in.current.height;
          if (current_in_range && (!surface->history_view || surface->history_size != color_size || surface->history_format != format)) {
            surface->history_view.Reset(); surface->history.Reset();
            desc.Width = color_size[0]; desc.Height = color_size[1]; desc.MipLevels = 1; desc.ArraySize = 1;
            desc.Usage = D3D11_USAGE_DEFAULT; desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            desc.CPUAccessFlags = 0; desc.MiscFlags = 0;
            if (SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &surface->history))) {
              surface->history_view = view(surface->history.Get(), false);
              surface->history_size = color_size; surface->history_format = format;
            }
          }
          if (current_in_range && surface->history_view) {
            const D3D11_BOX box{in.current.x, in.current.y, 0, in.current.x + in.current.width, in.current.y + in.current.height, 1};
            context->CopySubresourceRegion(surface->history.Get(), 0, 0, 0, 0, color, 0, &box);
            surface->history_valid = true;
          }
        }
      }
      const bool drawn = surface->renderer.Record(context, in, bindings);
      last_ = surface;
      if (drawn) {
        PublishPreview(std::make_shared<Preview>(Preview{.details = details, .request = request,
            .width = size[0], .height = size[1], .resource = reinterpret_cast<uintptr_t>(surface->image.Get()),
            .shared_handle = reinterpret_cast<uintptr_t>(surface->shared_handle),
            .lease = surface, .ready = surface->ready}));
      }
      return drawn;
    } catch (...) {
      return false;
    }
  }

 private:
  std::vector<std::shared_ptr<SurfaceDx11>> pool_;
  std::weak_ptr<SurfaceDx11> last_;
};
} // namespace renodx::addons::dlss5::ui::layer_view
