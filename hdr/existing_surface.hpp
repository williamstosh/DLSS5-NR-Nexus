/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Included in the add-on internal namespace after the ordinary Present owner.
namespace hdr_output::existing_surface {

// A ReShade effect may establish SDR on a game's already existing FP16
// scRGB surface. Only this narrow final-color turn borrows that surface; no
// additional presenter, resize, color-space change, or per-generated-frame work.
struct Surface {
  struct Slot {
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> commands;
    uint64_t fence_value = 0;
  };
  std::mutex mutex;
  reshade::api::effect_runtime* runtime = nullptr;
  uint64_t runtime_generation = 0;
  uintptr_t native_swapchain = 0;
  uint64_t output_generation = 0;
  reshade::api::command_queue* host_queue = nullptr;
  ComPtr<IDXGISwapChain4> chain;
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12CommandQueue> queue;
  std::vector<uint64_t> verified_buffers;
  uint32_t width = 0, height = 0;
  ComPtr<ID3D12Fence> fence;
  ComPtr<ID3D12Resource> copy;
  std::unique_ptr<Output> output;
  std::array<Slot, 3> slots;
  uint64_t submitted = 0;
  uint64_t attempt = 0;
  uint32_t ordinal = 0;
  bool pending = false;
  bool broken = false;
  bool retired = false;
  bool reported = false;
};
inline std::atomic_uint32_t live_count{0};
inline std::mutex surfaces_mutex;
inline std::unordered_map<reshade::api::swapchain*, std::shared_ptr<Surface>> surfaces;

inline void Unpublish(const Surface& surface) {
  auto& status = hdr::published;
  std::unique_lock lock(status.mutex);
  if (surface.output && status.owner == surface.output.get()) {
    status.owner = nullptr;
    status.latest = {};
  }
}

inline void Finish(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain) {
  if (!live_count.load(std::memory_order_acquire)) return;
  std::shared_ptr<Surface> surface;
  {
    std::scoped_lock lock(surfaces_mutex);
    const auto it = surfaces.find(swapchain);
    if (it == surfaces.end()) return;
    surface = it->second;
  }
  std::scoped_lock lock(surface->mutex);
  if (surface->retired || !surface->output) return;
  const bool pending = std::exchange(surface->pending, false);
  // ReShade finish_present excludes device removal/retry, but the actual
  // pinned DXGI wrapper still invokes it for other HRESULTs. Verify the real
  // original-chain ordinal; this is an acceptance receipt, not a scanout time.
  UINT after = 0;
  auto* native = swapchain != nullptr ? reinterpret_cast<IDXGISwapChain*>(swapchain->get_native()) : nullptr;
  if (pending && native && reinterpret_cast<uintptr_t>(native) == surface->native_swapchain
      && queue == surface->host_queue
      && SUCCEEDED(native->GetLastPresentCount(&after)) && hdr::external::NextPresentOrdinal(surface->ordinal, after)) {
    surface->output->Presented(S_OK);
    if (!surface->reported) {
      surface->reported = true;
      std::ostringstream message;
      message << "HDR existing FP16 DX12 accepted owner=0x" << std::hex << surface->native_swapchain << std::dec
              << " ordinal_before=" << surface->ordinal << " ordinal_after=" << after
              << " producer_fence=" << surface->submitted << " evidence=dxgi_ordinal";
      Log(reshade::log::level::info, message.str());
    }
    return;
  }
  if (pending) surface->output->Presented(S_FALSE);
  Unpublish(*surface);
}

inline void Retire(reshade::api::swapchain* swapchain, reshade::api::effect_runtime* runtime = nullptr) {
  std::vector<std::shared_ptr<Surface>> retired;
  {
    std::scoped_lock lock(surfaces_mutex);
    std::erase_if(surfaces, [&](const auto& entry) {
      if (entry.first != swapchain && (!runtime || entry.second->runtime != runtime)) return false;
      retired.push_back(entry.second);
      live_count.fetch_sub(1, std::memory_order_release);
      return true;
    });
  }
  // ReShade's DXGI on_reset has already drained this exact graphics queue
  // in reset_effect_runtime/destroy_effects before destroy_swapchain.
  for (const auto& surface : retired) {
    std::scoped_lock lock(surface->mutex);
    surface->retired = true;
    Unpublish(*surface);
    if (surface->output) surface->output->RetireBuffers();
  }
}

inline void Record(reshade::api::effect_runtime* runtime, reshade::api::command_list* commands,
                   reshade::api::resource_view rtv) {
  if (!hdr::Requested() || !runtime || !commands || !rtv.handle || shutting_down.load(std::memory_order_acquire)) return;
  if (runtime->get_device() == nullptr || runtime->get_device()->get_api() != reshade::api::device_api::d3d12) return;
  const auto source = hdr::external::Target(runtime, commands, rtv);
  if (!source.resource || !hdr::external::CompletedSdr(runtime, source, commands)) return;
  auto* host_queue = runtime->get_command_queue();
  if (!host_queue || host_queue->get_immediate_command_list() != commands || host_queue->get_device() != runtime->get_device()) return;
  // This is not the effect runtime of an unrelated/manual target. Require
  // the original ordinary Present, full region and current backbuffer.
  reshade::api::swapchain* chain = nullptr;
  fg::xefg::OrdinaryPresentAttempt attempt;
  for (auto it = ordinary_present_event_attempts.rbegin(); it != ordinary_present_event_attempts.rend(); ++it) {
    auto* candidate = reinterpret_cast<reshade::api::swapchain*>(it->owner);
    if (candidate->get_native() == runtime->get_native() && candidate->get_device() == runtime->get_device()
        && candidate->get_hwnd() == source.window && candidate->get_current_back_buffer().handle == source.resource) {
      chain = candidate;
      attempt = *it;
      break;
    }
  }
  if (!chain || chain->get_color_space() != reshade::api::color_space::scrgb) return;
  output_framerate::OutputIdentity identity;
  {
    RuntimeLock lock(runtime_mutex);
    const auto found = ordinary_present_attempts.find(chain);
    if (found == ordinary_present_attempts.end() || found->second.attempt != attempt || !found->second.pre_effects_full_color
        || found->second.sdk_owner || found->second.sdk_call || found->second.event_access.context
        || found->second.producer_conflict) return;
    identity = found->second.output;
  }
  if (!identity || OtherFgOwnsTemporalOutput(identity)) return;
  std::shared_ptr<Surface> surface;
  {
    std::scoped_lock lock(surfaces_mutex);
    const auto it = surfaces.find(chain);
    if (it != surfaces.end()) surface = it->second;
  }
  if (!surface) {
    // Discover the actual DXGI/native graphics objects once for this owner.
    // Even an inactive monitor keeps a probe entry: the existing low-frequency
    // BrightnessProbe detects HDR enable or a monitor move without render-thread
    // CreateDXGIFactory/QueryDisplayBrightness on every final effect callback.
    const auto match = present_fx::FindRuntime(host_queue, chain);
    if (match.runtime != runtime || !match.generation) return;
    auto* native_chain = reinterpret_cast<IUnknown*>(chain->get_native());
    ComPtr<IDXGISwapChain4> chain4;
    if (!native_chain || FAILED(native_chain->QueryInterface(IID_PPV_ARGS(&chain4))) || hdr_output::Attached(chain4.Get())) return;
    {
      std::shared_lock lock(temporal_backend::client::modules.mutex);
      const auto& module = temporal_backend::client::modules.current;
      if (module && module->owns_frontend12 && module->owns_frontend12(chain4.Get())) return;
    }
    DXGI_SWAP_CHAIN_DESC1 chain_desc{};
    if (FAILED(chain4->GetDesc1(&chain_desc)) || !chain_desc.BufferCount
        || chain_desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT || chain_desc.SampleDesc.Count != 1
        || (chain_desc.Flags & (DXGI_SWAP_CHAIN_FLAG_HW_PROTECTED | DXGI_SWAP_CHAIN_FLAG_RESTRICTED_CONTENT))) return;
    const auto buffer_index = chain->get_current_back_buffer_index();
    ComPtr<ID3D12Resource> backbuffer;
    if (buffer_index != runtime->get_current_back_buffer_index() || buffer_index >= chain_desc.BufferCount
        || FAILED(chain4->GetBuffer(buffer_index, IID_PPV_ARGS(&backbuffer)))
        || !renodx::utils::directx::SameNativeObject(backbuffer.Get(), reinterpret_cast<IUnknown*>(source.resource))) return;
    const auto desc = backbuffer->GetDesc();
    if (desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT || desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D
        || !desc.Width || desc.Width > UINT32_MAX || !desc.Height || desc.DepthOrArraySize != 1 || desc.MipLevels != 1
        || desc.SampleDesc.Count != 1 || !(desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)) return;
    auto* native_queue = reinterpret_cast<ID3D12CommandQueue*>(host_queue->get_native());
    renodx::utils::directx::NativeFromReShadeProxy(&native_queue);
    ComPtr<ID3D12Device> device, resource_device;
    if (!native_queue || native_queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT
        || FAILED(native_queue->GetDevice(IID_PPV_ARGS(&device))) || FAILED(backbuffer->GetDevice(IID_PPV_ARGS(&resource_device)))
        || !renodx::utils::directx::SameNativeObject(device.Get(), resource_device.Get()) || !fg::PinRuntimeCallback()) return;
    auto candidate = std::make_shared<Surface>();
    candidate->runtime = runtime;
    candidate->runtime_generation = match.generation;
    candidate->native_swapchain = runtime->get_native();
    candidate->output_generation = identity.generation;
    candidate->host_queue = host_queue;
    // get_native() is ReShade's underlying DXGI object, not its proxy. This
    // reference is released on reset before the game's ResizeBuffers.
    candidate->chain = std::move(chain4);
    candidate->device = device;
    candidate->queue = native_queue;
    candidate->width = static_cast<uint32_t>(desc.Width);
    candidate->height = desc.Height;
    candidate->verified_buffers.resize(chain_desc.BufferCount);
    candidate->verified_buffers[buffer_index] = source.resource;
    candidate->output = std::make_unique<Output>(device.Get(), sr::Api::DX12, TargetFor(hdr::Encoding::SCRGB),
                                                 static_cast<HWND>(source.window), hdr::DisplayBrightness{}, true);
    std::scoped_lock lock(surfaces_mutex);
    const auto [it, inserted] = surfaces.emplace(chain, candidate);
    if (inserted) live_count.fetch_add(1, std::memory_order_release);
    surface = it->second;
  }
  std::scoped_lock lock(surface->mutex);
  if (surface->retired || surface->broken || surface->runtime != runtime || !present_fx::IsCurrent(runtime, surface->runtime_generation)
      || surface->native_swapchain != runtime->get_native() || surface->host_queue != host_queue
      || surface->output_generation != identity.generation || surface->attempt == attempt.serial) return;
  const auto buffer_index = chain->get_current_back_buffer_index();
  if (buffer_index != runtime->get_current_back_buffer_index() || buffer_index >= surface->verified_buffers.size()) return;
  if (surface->verified_buffers[buffer_index] != source.resource) {
    // Verify every actual buffer identity once, never retain the buffer beyond
    // the callback; the game's swapchain owns it until its reset/drain.
    ComPtr<ID3D12Resource> buffer;
    if (FAILED(surface->chain->GetBuffer(buffer_index, IID_PPV_ARGS(&buffer)))
        || !renodx::utils::directx::SameNativeObject(buffer.Get(), reinterpret_cast<IUnknown*>(source.resource))) return;
    const auto desc = buffer->GetDesc();
    if (desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT || desc.Width != surface->width || desc.Height != surface->height
        || !(desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)) return;
    surface->verified_buffers[buffer_index] = source.resource;
  }
  if (!surface->output->ObserveDisplay(surface->chain.Get(), identity.generation).hdr_active) return;
  auto* device = surface->device.Get();
  auto* native_queue = surface->queue.Get();
  auto* backbuffer = reinterpret_cast<ID3D12Resource*>(source.resource);
  if (!surface->fence) {
    if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&surface->fence)))
        || FAILED(temporal_backend::AllocateVideoColor(device, {surface->width, surface->height}, DXGI_FORMAT_R16G16B16A16_FLOAT,
                                                     &surface->copy, D3D12_RESOURCE_FLAG_NONE)) || FAILED(surface->output->Initialize())) {
      surface->broken = true;
      return;
    }
  }
  UINT ordinal = 0;
  if (FAILED(surface->chain->GetLastPresentCount(&ordinal))) {
    surface->broken = true;
    return;
  }
  if (surface->pending) {
    surface->output->Presented(S_FALSE);
    surface->pending = false;
  }
  const auto completed = surface->fence->GetCompletedValue();
  if (completed == UINT64_MAX) return;
  const auto slot_it = std::find_if(surface->slots.begin(), surface->slots.end(),
      [completed](const auto& slot) { return slot.fence_value <= completed; });
  if (slot_it == surface->slots.end()) return; // Never wait on the presentation thread.
  auto& slot = *slot_it;
  if (!slot.allocator) {
    if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator)))) return;
  }
  if (!slot.commands) {
    if (FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(), nullptr,
                                         IID_PPV_ARGS(&slot.commands)))) return;
  } else if (FAILED(slot.allocator->Reset()) || FAILED(slot.commands->Reset(slot.allocator.Get(), nullptr))) {
    surface->broken = true;
    return;
  }
  // The borrowed backbuffer has ReShade's open RTV state. Record against
  // PRESENT/COMMON on a private list, then hand the same RTV state back.
  // ReShade's graphics queue ordering (the same native queue) owns both lists.
  temporal_backend::CopyVideoColor(slot.commands.Get(), backbuffer, surface->copy.Get());
  temporal_backend::HdrEdit edit;
  const auto encoded = surface->output->Record({.application = surface->chain.Get(),
      .application_color = reinterpret_cast<IUnknown*>(source.resource), .queue = native_queue,
      .commands = slot.commands.Get(), .input = surface->copy.Get(), .output = backbuffer,
      .color_space = DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709, .buffer_generation = identity.generation,
      .application_attempt = attempt.serial, .slot = static_cast<uint32_t>(slot_it - surface->slots.begin())}, &edit);
  const auto closed = slot.commands->Close();
  surface->attempt = attempt.serial;
  if (FAILED(encoded) || FAILED(closed)) {
    if (FAILED(closed)) surface->broken = true;
    return;
  }
  const reshade::api::resource resource{source.resource};
  commands->barrier(resource, reshade::api::resource_usage::render_target, reshade::api::resource_usage::present);
  struct RestoreTarget {
    reshade::api::command_list* commands;
    reshade::api::resource resource;
    ~RestoreTarget() { commands->barrier(resource, reshade::api::resource_usage::present, reshade::api::resource_usage::render_target); }
  } restore{commands, resource};
  host_queue->flush_immediate_command_list();
  ID3D12CommandList* lists[]{slot.commands.Get()};
  native_queue->ExecuteCommandLists(1, lists);
  const auto value = ++surface->submitted;
  if (FAILED(native_queue->Signal(surface->fence.Get(), value))) {
    surface->broken = true;
    surface->output->Submitted(nullptr, 0);
  } else {
    slot.fence_value = value;
    surface->ordinal = ordinal;
    surface->pending = true;
    surface->output->Submitted(surface->fence.Get(), value);
  }
}

}  // namespace hdr_output::existing_surface
