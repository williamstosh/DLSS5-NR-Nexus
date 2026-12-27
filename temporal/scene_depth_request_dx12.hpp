/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <utility>

#include "../scene_feed.hpp"
#include "scene_depth_dx12.hpp"
#include "standalone_camera_source.hpp"
#include "standalone_source_frame.hpp"

namespace renodx::addons::dlss5::scene_feed::dx12 {

namespace camera = temporal_backend::standalone_camera_source;

// The recording owns a copy until its queue receipt retires. The consumer's
// GuideSubmission slot takes a separate reference for the actual GPU read.
struct FrameDepth {
  camera::DepthSource source;
  DepthRead read;
  temporal_backend::StandaloneSourceFrame frame;
  bool Current() const noexcept { return read.Current(); }

  ID3D12Resource* Resolve(ID3D12CommandQueue* queue, ID3D12Resource* color, uint64_t configuration,
                          const temporal_backend::StandaloneSourceFrame& current) const {
    if (!Current() || !read || !color || !frame.Matches(current.frontend, current.application_color, current.buffer_generation,
                                         current.application_attempt, current.source_epoch, current.source_sequence)
        || !current.complete_scene || read.packet->frontend != frame.frontend
        || read.packet->buffer_generation != frame.buffer_generation
        || source.frame.epoch != frame.source_epoch || source.frame.sequence != frame.source_sequence
        || reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(color)) != current.application_color
        || !source.MatchesColor(color)) return nullptr;
    const auto desc = color->GetDesc();
    if (desc.Width != source.width || desc.Height != source.height || desc.DepthOrArraySize != 1
        || desc.SampleDesc.Count != 1) return nullptr;
    return read.Resolve(queue, reinterpret_cast<ID3D12Resource*>(source.surface.depth_resource), configuration);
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
  void ReadDiagnostics(camera::ArmedDepthDiagnostics& audit, bool confirmed) const {
    audit.registered = ready_.load(std::memory_order_acquire);
    audit.seal = seal_seen.load(std::memory_order_relaxed);
    audit.forwarded = confirmed || (audit.registered && result_.read.packet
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
    if (!ready_.load(std::memory_order_acquire) || !result_.Current() || current != configuration
        || !camera::observer.ConfirmDepth(result_.source, view, generation, reinterpret_cast<uintptr_t>(color))) return {};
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
