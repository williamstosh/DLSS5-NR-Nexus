/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <utility>

#include "../scene_feed.hpp"
#include "../temporal_backend_api.hpp"
#include "scene_depth_dx12.hpp"
#include "standalone_camera_source.hpp"
#include "standalone_source_frame.hpp"

namespace renodx::addons::dlss5::scene_feed::dx12 {

namespace camera = temporal_backend::standalone_camera_source;

// A borrowed DSV must already have a legal plane-zero SRV. Typed DSVs
// and resources denying shader access stay on the private copy path.
inline bool BorrowableDepth(const D3D12_RESOURCE_DESC& desc, uint32_t width, uint32_t height) {
  return desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.Width == width && desc.Height == height
      && desc.DepthOrArraySize == 1 && desc.MipLevels == 1 && desc.SampleDesc.Count == 1 && !desc.SampleDesc.Quality
      && desc.Layout == D3D12_TEXTURE_LAYOUT_UNKNOWN && (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)
      && !(desc.Flags & (D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE | D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS
                         | D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER))
      && DepthSnapshotFormat(desc.Format) != DXGI_FORMAT_UNKNOWN
      && temporal_backend::dx12::NativeDepthSrvFormat(desc) == ::scene_feed::live_policy::DepthReadFormat(desc.Format);
}

// The guide slot retains the private packet or the actual depth owner until
// its own fence retires. A borrowed view never invents a copy receipt.
struct FrameDepth {
  camera::DepthSource source;
  DepthRead read;
  temporal_backend::StandaloneSourceFrame frame;
  std::shared_ptr<native_guide_queue::GuideFrontend> borrowed;
  uint64_t configuration_id = 0, scene_generation = 0;

  explicit operator bool() const noexcept { return borrowed || read; }

  bool Current() const noexcept {
    return borrowed ? borrowed->current.load(std::memory_order_acquire)
                          && scene_feed::Enabled() && scene_generation == scene_feed::Generation()
                    : read.Current();
  }

  std::shared_ptr<native_guide_queue::GuideFrontend> Owner() const {
    return borrowed ? borrowed : read ? read.packet->frontend_owner.lock() : nullptr;
  }

  ID3D12Resource* Input() const {
    return borrowed ? static_cast<ID3D12Resource*>(source.surface.depth_owner.get()) : read ? read.packet->depth.Get() : nullptr;
  }

  std::shared_ptr<ID3D12Resource> Retain() const {
    return borrowed ? std::shared_ptr<ID3D12Resource>(source.surface.depth_owner, Input())
                    : std::shared_ptr<ID3D12Resource>(read.packet, Input());
  }

  ID3D12Resource* ResolveInput(ID3D12CommandQueue* queue, ID3D12Resource* original, uint64_t configuration) const {
    if (!borrowed) return read.Resolve(queue, original, configuration);
    return Current() && configuration_id == configuration && source.source.queue == reinterpret_cast<uintptr_t>(queue)
        && original == Input() ? original : nullptr;
  }

  ID3D12Resource* Resolve(ID3D12CommandQueue* queue, ID3D12Resource* color, uint64_t configuration,
                          const temporal_backend::StandaloneSourceFrame& current) const {
    const auto owner = Owner();
    if (!Current() || !owner || !color || !frame.Matches(current.frontend, current.application_color, current.buffer_generation,
                                         current.application_attempt, current.source_epoch, current.source_sequence)
        || !current.complete_scene || owner->frontend != frame.frontend || owner->generation != frame.buffer_generation
        || source.frame.epoch != frame.source_epoch || source.frame.sequence != frame.source_sequence
        || reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(color)) != current.application_color
        || !source.MatchesColor(color)) return nullptr;
    const auto desc = color->GetDesc();
    if (desc.Width != source.width || desc.Height != source.height || desc.DepthOrArraySize != 1
        || desc.SampleDesc.Count != 1) return nullptr;
    return ResolveInput(queue, reinterpret_cast<ID3D12Resource*>(source.surface.depth_resource), configuration);
  }
};

// One optional request per application frame. The observer only holds a weak
// link; Close must never look up swap chains or acquire the Present lock.
struct DepthRequest {
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
  std::shared_ptr<native_guide_queue::GuideFrontend> frontend;
  std::shared_ptr<DepthPool> pool;
  uint64_t configuration = 0;
  const uint64_t scene_generation = scene_feed::Generation();

#if defined(NR_NEXUS_DEV_CONTROL)
  std::atomic_bool seal_seen{false};

  // Called by the Present owner after Confirm, which moves the read on success.
  void ReadDiagnostics(camera::ArmedDepthDiagnostics& audit, bool confirmed, bool borrowed = false) const {
    audit.borrowed = borrowed;
    audit.registered = ready_.load(std::memory_order_acquire);
    audit.seal = seal_seen.load(std::memory_order_relaxed);
    audit.forwarded = (confirmed && !borrowed) || (audit.registered && result_.read.packet
        && result_.read.packet->forwarded_with_receipt.load(std::memory_order_acquire));
    audit.confirmed = confirmed;
  }
#endif

  void Seal(ID3D12GraphicsCommandList* list, const camera::DepthSource& source, uint64_t current) {
#if defined(NR_NEXUS_DEV_CONTROL)
    seal_seen.store(true, std::memory_order_relaxed);
#endif
    if (!scene_feed::Enabled() || scene_generation != scene_feed::Generation()
        || configuration != current || !frontend || !queue || !pool || source.producer != reinterpret_cast<uintptr_t>(list)
        || source.request.lock().get() != this || source.surface.depth_owner.get() == nullptr
        || reinterpret_cast<uintptr_t>(source.surface.depth_owner.get()) != source.surface.depth_resource) return;
    // CloseDepth grants at most one producer for this token.
    auto read = RegisterDepthRead(list, queue.Get(), frontend, static_cast<ID3D12Resource*>(source.surface.depth_owner.get()),
                                  source.state, source.token, configuration, *pool, scene_generation);
    if (!read) return;
#if defined(NR_NEXUS_DEV_CONTROL)
    depth_diagnostics::registered.fetch_add(1, std::memory_order_relaxed);
    if (read.packet->reused_resources) depth_diagnostics::reused.fetch_add(1, std::memory_order_relaxed);
#endif
    result_.source = source;
    result_.read = std::move(read);
    ready_.store(true, std::memory_order_release);
  }

  FrameDepth Confirm(const camera::FrameView& view, uint64_t generation, ID3D12Resource* color,
                     const temporal_backend::StandaloneSourceFrame& frame, uint64_t current) {
    if (current != configuration || !scene_feed::Enabled() || scene_generation != scene_feed::Generation()) return {};
    if (!ready_.load(std::memory_order_acquire) || !result_.Current()
        || !camera::observer.ConfirmDepth(result_.source, view, generation, reinterpret_cast<uintptr_t>(color))) {
      if (!frontend || !queue || !color || !view.surface.depth_owner) return {};
      const auto source = camera::observer.BorrowDepth(view, generation, reinterpret_cast<uintptr_t>(color));
      auto* depth = static_cast<ID3D12Resource*>(view.surface.depth_owner.get());
      if (!source || source->request.lock().get() != this || !BorrowableDepth(depth->GetDesc(), source->width, source->height)
          || queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT) return {};
      Microsoft::WRL::ComPtr<ID3D12Device> device, depth_device;
      if (FAILED(queue->GetDevice(IID_PPV_ARGS(&device))) || device->GetNodeCount() != 1
          || FAILED(depth->GetDevice(IID_PPV_ARGS(&depth_device)))
          || !renodx::utils::directx::SameNativeObject(device.Get(), depth_device.Get())) return {};
      FrameDepth direct{.source = *source, .frame = frame, .borrowed = frontend,
                        .configuration_id = configuration, .scene_generation = scene_generation};
      if (!direct.Resolve(queue.Get(), color, current, frame)) return {};
#if defined(NR_NEXUS_DEV_CONTROL)
      depth_diagnostics::confirmed.fetch_add(1, std::memory_order_relaxed);
#endif
      return direct;
    }
    result_.frame = frame;
    if (!result_.Resolve(queue.Get(), color, current, frame) || !result_.read.HasSceneContent()) return {};
#if defined(NR_NEXUS_DEV_CONTROL)
    depth_diagnostics::confirmed.fetch_add(1, std::memory_order_relaxed);
#endif
    return std::move(result_);
  }

 private:
  FrameDepth result_;
  std::atomic_bool ready_{false};
};

}  // namespace renodx::addons::dlss5::scene_feed::dx12
