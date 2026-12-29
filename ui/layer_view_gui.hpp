/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include "layer_view_consumed.hpp"
#include "layer_view_capture_dx.hpp"
#include "layer_view_final_state.hpp"
#include "layer_view_final_vk.hpp"
#include "layer_view_vk_bridge.hpp"
#include "i18n.hpp"
#include <d3d11_1.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <iterator>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace renodx::addons::dlss5::ui::layer_view {

// The game's ReShade command queue is the last writer of the GUI. Keep each
// preview's producer lease and its actual SRV through that queue's subsequent
// finish_present signal, rather than guessing a number of application frames.
inline std::atomic_int details_frame{-1};

struct GuiImportedVk {
  reshade::api::device* device = nullptr;
  reshade::api::resource image{};
  reshade::api::resource_view view{};
  ~GuiImportedVk() {
    if (view.handle) device->destroy_resource_view(view);
    if (image.handle) device->destroy_resource(image);
  }
};
struct GuiRead {
  std::shared_ptr<const Preview> preview;
  std::shared_ptr<GuiImportedVk> vk_imported;
  reshade::api::resource_view view{};
  reshade::api::resource owned_resource{};
  Microsoft::WRL::ComPtr<ID3D11Resource> opened;
  bool owns_view = false;
  bool pending = false;
  uint64_t completion = 0;
};

struct GuiFenceLease {
  reshade::api::device* device = nullptr;
  reshade::api::fence fence{};
  ~GuiFenceLease() { if (fence.handle) device->destroy_fence(fence); }
};
struct GuiSurface {
  reshade::api::device* device = nullptr;
  reshade::api::command_queue* queue = nullptr;
  uint64_t swapchain = 0;
  reshade::api::fence fence{};
  std::shared_ptr<GuiFenceLease> fence_lease;
  uint64_t next_value = 0;
  std::vector<GuiRead> reads;
  const Preview* current = nullptr;
  bool current_stale = false;
  HWND final_vk = nullptr;
  uint64_t published_serial = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
  uint64_t imported_sequence = 0, signaled_sequence = 0, published_sequence = 0;
#endif
};

inline std::mutex gui_mutex;
inline std::unordered_map<reshade::api::effect_runtime*, GuiSurface> gui_surfaces;
inline std::atomic_bool gui_work{false};

inline uintptr_t NativeDevice(reshade::api::device* device) {
  // ReShade exposes native resource identities for these three backends.
  return device ? static_cast<uintptr_t>(device->get_native()) : 0;
}

inline void CollectGui(GuiSurface& surface, bool all = false, const Preview* keep = nullptr) {
  const uint64_t completed = all ? UINT64_MAX : surface.device->get_completed_fence_value(surface.fence);
  std::erase_if(surface.reads, [&](const GuiRead& read) {
    if (!all && (read.preview.get() == keep || read.pending || !read.completion || read.completion > completed)) return false;
    if (read.owns_view) {
      surface.device->destroy_resource_view(read.view);
    }
    if (read.owned_resource.handle) surface.device->destroy_resource(read.owned_resource);
    return true;
  });
}

// The final native writer consumes a private imported image, not a host
// GUI draw. Publish any completed eligible read before recycling it.
inline void PublishCompletedFinalVk(GuiSurface& surface, const Request& request) {
  if (!surface.final_vk || request.mode == Mode::OFF) return;
  const auto complete = surface.device->get_completed_fence_value(surface.fence);
  for (auto it = surface.reads.rbegin(); it != surface.reads.rend(); ++it) {
    if (it->view.handle && !it->pending && it->completion && it->completion <= complete
        && it->preview->request.generation == request.generation) {
      if (it->preview->details.frame_serial <= surface.published_serial) return;
      PublishFinalVkImage(surface.final_vk, std::make_shared<FinalVkImage>(FinalVkImage{
          it->preview, it->vk_imported, surface.fence_lease, NativeDevice(surface.device),
          it->view.handle, surface.fence.handle, it->completion}));
      surface.published_serial = it->preview->details.frame_serial;
#if defined(NR_NEXUS_DEV_CONTROL)
      surface.published_sequence = it->preview->details.sequence;
#endif
      break;
    }
  }
}

inline bool CreateGuiRead(GuiSurface& surface, std::shared_ptr<const Preview> preview, GuiRead* read) {
  read->preview = std::move(preview);
  const auto& frame = *read->preview;
  auto* device = surface.device;
  if (frame.view && frame.details.device == NativeDevice(device)) {
    if (!surface.final_vk || device->get_api() != reshade::api::device_api::vulkan) {
      read->view = {frame.view};
      return true;
    }
    // A game command list can replay the diagnostic producer. Its current
    // proof grants same-queue reads, not immutability on the SDK queue.
    // Copy only the existing thumbnail to a private read-only snapshot.
    namespace api = reshade::api;
    auto imported = std::make_shared<GuiImportedVk>();
    imported->device = device;
    const api::resource_desc desc{frame.width, frame.height, 1, 1, api::format::r16g16b16a16_float, 1,
        api::memory_heap::gpu_only, api::resource_usage::copy_dest | api::resource_usage::shader_resource};
    if (!device->create_resource(desc, nullptr, api::resource_usage::undefined, &imported->image)
        || !device->create_resource_view(imported->image, api::resource_usage::shader_resource,
             api::resource_view_desc(desc.texture.format), &imported->view)) return false;
    auto* list = surface.queue->get_immediate_command_list();
    if (!list) return false;
    const api::resource source{frame.resource};
    list->barrier(source, api::resource_usage::shader_resource, api::resource_usage::copy_source);
    list->barrier(imported->image, api::resource_usage::undefined, api::resource_usage::copy_dest);
    list->copy_texture_region(source, 0, nullptr, imported->image, 0, nullptr);
    list->barrier(source, api::resource_usage::copy_source, api::resource_usage::shader_resource);
    list->barrier(imported->image, api::resource_usage::copy_dest, api::resource_usage::shader_resource);
    surface.queue->flush_immediate_command_list();
    read->view = imported->view;
    read->vk_imported = std::move(imported);
    return true;
  }
  uint64_t resource = frame.resource;
  if (frame.details.device != NativeDevice(device)) {
    if (device->get_api() == reshade::api::device_api::vulkan && frame.vk_import) {
      // Vulkan receives an explicit copy through the producer's existing
      // cross-API transport. The GUI owns the target image and its view.
      auto imported = std::make_shared<GuiImportedVk>();
      imported->device = device;
      if (!frame.vk_import(device, surface.queue, &imported->image, &imported->view)
          || !imported->image.handle || !imported->view.handle) return false;
      // Retain the exact imported diagnostic image through both real readers.
      read->view = imported->view;
      read->vk_imported = std::move(imported);
      return true;
    }
    if (device->get_api() != reshade::api::device_api::d3d11 || !frame.shared_handle) return false;
    auto* native = reinterpret_cast<ID3D11Device*>(device->get_native());
    Microsoft::WRL::ComPtr<ID3D11Device1> device1;
    if (FAILED(native->QueryInterface(IID_PPV_ARGS(&device1)))
        || FAILED(device1->OpenSharedResource1(reinterpret_cast<HANDLE>(frame.shared_handle),
                                               IID_PPV_ARGS(&read->opened)))) return false;
    resource = reinterpret_cast<uintptr_t>(read->opened.Get());
  }
  read->owns_view = device->create_resource_view({resource}, reshade::api::resource_usage::shader_resource,
      reshade::api::resource_view_desc(reshade::api::format::r16g16b16a16_float), &read->view);
  return read->owns_view && read->view.handle != 0;
}

// A shown preview carries the exact Details published with its immutable GPU lease.
// The session-wide latest receipt can belong to a different output or context.
inline HWND FinalWindowForGui(reshade::api::effect_runtime* runtime) {
  if (!runtime || !runtime->get_device()) return nullptr;
  const auto api = runtime->get_device()->get_api();
  if (api == reshade::api::device_api::vulkan) return static_cast<HWND>(runtime->get_hwnd());
  if (api != reshade::api::device_api::d3d11 && api != reshade::api::device_api::d3d12) return nullptr;
  auto* chain = reinterpret_cast<IDXGISwapChain*>(runtime->get_native());
  Microsoft::WRL::ComPtr<IDXGISwapChain1> chain1;
  HWND window = nullptr;
  if (chain && SUCCEEDED(chain->QueryInterface(IID_PPV_ARGS(&chain1)))) chain1->GetHwnd(&window);
  return window;
}

inline std::optional<Details> CurrentGuiInput(reshade::api::effect_runtime* runtime, const Request& request) {
  if (!runtime || request.mode == Mode::OFF) return {};
  if (const auto window = FinalWindowForGui(runtime); window && HasFinalWindow(window))
    return FinalGuiInput(window, request);
  std::lock_guard lock(gui_mutex);
  const auto entry = gui_surfaces.find(runtime);
  if (entry == gui_surfaces.end() || !entry->second.current) return {};
  const auto* current = entry->second.current;
  if (current->request.generation != request.generation || current->details.consumer != request.consumer) return {};
  return current->details;
}

inline void DrawGui(reshade::api::effect_runtime* runtime, bool menu_visible = false,
                    ImVec2 menu_pos = {}, ImVec2 menu_size = {}) {
  const auto request = GetRequest();
  if (request.mode == Mode::OFF) {
    if (const auto window = FinalWindowForGui(runtime); window) {
      PublishFinalVkImage(window, {});
      PublishFinalDx12Image(window, {});
      if (runtime && runtime->get_device()->get_api() == reshade::api::device_api::vulkan)
        PrepareVkDx12Thumbnail(window, runtime->get_device(), runtime->get_command_queue(), request);
    }
    SetDx11GuiDevice(runtime, nullptr);
    final_gui_window.store(nullptr, std::memory_order_release);
    display.store(Display::OFF, std::memory_order_relaxed);
    return;
  }
  if (!runtime) return;
  auto* device = runtime->get_device();
  auto* queue = runtime->get_command_queue();
  if (!device || !queue) {
    display.store(Display::NO_VIEW, std::memory_order_relaxed);
    return;
  }
  const auto native = NativeDevice(device);
  SetDx11GuiDevice(runtime, device->get_api() == reshade::api::device_api::d3d11
      ? reinterpret_cast<ID3D11Device*>(native) : nullptr);
  // An independent final writer already composites after FG. Do not add
  // diagnostic pixels to the ordinary host GUI/B/UI producer in this case.
  HWND final_vk = nullptr;
  if (const auto window = FinalWindowForGui(runtime); window) {
    std::array<float, 4> preserve{};
    const auto extent = ImGui::GetIO().DisplaySize;
    if (menu_visible && extent.x > 0.f && extent.y > 0.f) {
      const auto unit = [](float x) { return std::clamp(x, 0.f, 1.f); };
      preserve = {unit(menu_pos.x / extent.x), unit(menu_pos.y / extent.y),
                  unit((menu_pos.x + menu_size.x) / extent.x), unit((menu_pos.y + menu_size.y) / extent.y)};
    }
    if (UpdateFinalWindow(window, preserve)) {
      if (device->get_api() == reshade::api::device_api::vulkan && HasFinalVkWindow(window)) {
        final_vk = window;
      } else {
        if (device->get_api() == reshade::api::device_api::vulkan)
          PrepareVkDx12Thumbnail(window, device, queue, request);
        if (gui_work.load(std::memory_order_acquire)) {
          std::lock_guard lock(gui_mutex);
          if (auto entry = gui_surfaces.find(runtime); entry != gui_surfaces.end()) entry->second.current = nullptr;
        }
        return;
      }
    }
  }
  if (!final_vk) final_gui_window.store(nullptr, std::memory_order_release);
  auto preview = ReadPreview(request.consumer, native, queue->get_native());
  if (final_vk) {
    // The private physical queue needs real visibility of the host preview.
    // Native VK SRVs need no copy; cross-API sources use the existing import.
    // Both publish the same actual host queue completion before physical read.
    if (gui_work.load(std::memory_order_acquire)) {
      std::lock_guard lock(gui_mutex);
      if (auto entry = gui_surfaces.find(runtime); entry != gui_surfaces.end()) {
        auto& surface = entry->second;
        surface.final_vk = final_vk;
        PublishCompletedFinalVk(surface, request);
      }
    }
    if (!preview) return;
  }
  if (!preview && device->get_api() == reshade::api::device_api::d3d11) {
    // A D3D12 NR/SR/FG producer can use the native D3D11 GUI.
    // Its diagnostic output, not any game texture, owns the explicit NT handle.
    auto shared = ReadPreview(request.consumer, 0, queue->get_native());
    if (shared && shared->shared_handle) preview = std::move(shared);

  }
  if (!preview) {
    // No image is drawn on this output now; retain GPU leases until their fence,
    // but do not describe a previous image as the currently selected view.
    if (gui_work.load(std::memory_order_acquire)) {
      std::lock_guard lock(gui_mutex);
      if (auto entry = gui_surfaces.find(runtime); entry != gui_surfaces.end()) {
        entry->second.current = nullptr;
      }
    }
    display.store(Display::WAITING, std::memory_order_relaxed);
    return;
  }
  const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
  // The last real accepted frame is still useful in a paused or very
  // slow game. Its age is drawn with the image rather than mislabeling it
  // as a current model evaluation.
  const bool stale = preview->details.observed_ns && now - preview->details.observed_ns > 250'000'000LL;
  std::lock_guard lock(gui_mutex);
  auto& surface = gui_surfaces[runtime];
  if (!surface.fence.handle) {
    surface.device = device;
    surface.queue = queue;
    surface.swapchain = runtime->get_native();
    surface.fence_lease = std::make_shared<GuiFenceLease>();
    surface.fence_lease->device = device;
    if (!device->create_fence(0, reshade::api::fence_flags{}, &surface.fence_lease->fence)) {
      gui_surfaces.erase(runtime);
      display.store(Display::NO_FENCE, std::memory_order_relaxed);
      return;
    }
    surface.fence = surface.fence_lease->fence;
    gui_work.store(true, std::memory_order_release);
  }
  // Creating another surface is never a substitute for the current owner's
  // GPU completion. A runtime is recreated when its native swapchain changes.
  if (surface.device != device || surface.queue != queue) return;
  surface.final_vk = final_vk;
  CollectGui(surface, false, preview.get());
  auto read = std::ranges::find_if(surface.reads, [&](const auto& frame) { return frame.preview == preview; });
  if (read == surface.reads.end()) {
    GuiRead next;
    if (!CreateGuiRead(surface, std::move(preview), &next)) {
      surface.current = nullptr;
      display.store(Display::NO_VIEW, std::memory_order_relaxed);
      return;
    }
    if (final_vk) {
      // Both native snapshot and cross-API imports already flushed their
      // actual host copy. Its fence belongs here, not to unrelated GUI draws.
      next.pending = true;
#if defined(NR_NEXUS_DEV_CONTROL)
      surface.imported_sequence = next.preview->details.sequence;
#endif
      const auto value = ++surface.next_value;
      if (queue->signal(surface.fence, value)) {
        next.completion = value;
        next.pending = false;
#if defined(NR_NEXUS_DEV_CONTROL)
        surface.signaled_sequence = next.preview->details.sequence;
#endif
      }
    }
    surface.reads.push_back(std::move(next));
    read = std::prev(surface.reads.end());
  }
  if (final_vk) {
    surface.current = read->preview.get();
    surface.current_stale = stale;
    return;
  }
  const auto display_size = ImGui::GetIO().DisplaySize;
  if (display_size.x <= 0.f || display_size.y <= 0.f) return;
  gui_work.store(true, std::memory_order_release);
  surface.current = read->preview.get();
  surface.current_stale = stale;
  read->pending = true;
  auto* draw = ImGui::GetBackgroundDrawList(nullptr);
  // This draw is performed with the ordinary ReShade GUI after the model and
  // presentation color work. It never writes its diagnostic texture back.
  const ImU32 tint = request.mode == Mode::ALL
      ? IM_COL32(255, 255, 255, static_cast<int>(request.opacity * 255.f + .5f)) : IM_COL32_WHITE;
  draw->AddImage(ImTextureRef(static_cast<ImTextureID>(read->view.handle)), ImVec2(0.f, 0.f),
      display_size,
      ImVec2(0.f,0.f), ImVec2(1.f,1.f), tint);
  if (stale || read->preview->details.nr_pass) {
    std::string label;
    if (read->preview->details.nr_pass) {
      label = std::string("NR · ") + Tr("Pass") + " " + std::to_string(read->preview->details.nr_pass);
    }
    if (stale) {
      if (!label.empty()) label += " · ";
      label += Tr("Last accepted input is stale");
    }
    const ImVec2 text = ImGui::CalcTextSize(label.c_str());
    const float pad = ImGui::GetFontSize() * .4f;
    const ImVec2 at(pad, pad);
    draw->AddRectFilled(at, ImVec2(at.x + text.x + pad * 2.f, at.y + text.y + pad * 2.f),
                        IM_COL32(15, 17, 20, 225), pad);
    draw->AddText(ImVec2(at.x + pad, at.y + pad), stale ? IM_COL32(255, 220, 165, 255) : IM_COL32(230, 236, 244, 255), label.c_str());
  }
}

inline void FinishGui(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain) {
  if (!gui_work.load(std::memory_order_acquire) || !queue || !swapchain) return;
  std::lock_guard lock(gui_mutex);
  for (auto entry = gui_surfaces.begin(); entry != gui_surfaces.end();) {
    auto& surface = entry->second;
    if (surface.queue == queue && surface.swapchain == swapchain->get_native()) {
      if (std::ranges::any_of(surface.reads, [](const auto& read) { return read.pending; })) {
        const auto value = ++surface.next_value;
        if (queue->signal(surface.fence, value)) {
          for (auto& read : surface.reads) {
            if (read.pending) {
              read.completion = value;
              read.pending = false;
#if defined(NR_NEXUS_DEV_CONTROL)
              if (surface.final_vk) surface.signaled_sequence = read.preview->details.sequence;
#endif
            }
          }
          if (!surface.final_vk) {
            display.store(surface.current_stale ? Display::STALE : Display::SHOWN, std::memory_order_relaxed);
          }
        } else {
          // The caller does not know that a submitted GPU read has finished.
          // Keep its lease and recover on the next real submission/teardown.
          display.store(Display::NO_FENCE, std::memory_order_relaxed);
        }
      }
      const auto request = GetRequest();
      const auto preserve = std::ranges::find_if(surface.reads, [&](const GuiRead& read) {
        return read.preview.get() == surface.current && read.preview->request.generation == request.generation
            && request.mode != Mode::OFF;
      });
      surface.current = preserve == surface.reads.end() ? nullptr : preserve->preview.get();
      // On a busy GPU the previous copy may finish after DrawGui inspected
      // it but before this retirement. Publish before removing that read.
      PublishCompletedFinalVk(surface, request);
      CollectGui(surface, false, surface.current);
      if (surface.reads.empty() && request.mode == Mode::OFF) {
        entry = gui_surfaces.erase(entry);
        continue;
      }
    }
    ++entry;
  }
  gui_work.store(!gui_surfaces.empty(), std::memory_order_release);
}

inline void DestroyGui(reshade::api::effect_runtime* runtime) {
  if (const auto window = FinalWindowForGui(runtime); window) {
    PublishFinalVkImage(window, {});
    PublishFinalDx12Image(window, {});
  }
  ForgetDx11GuiDevice(runtime);
  if (!gui_work.load(std::memory_order_acquire)) return;
  std::lock_guard lock(gui_mutex);
  const auto it = gui_surfaces.find(runtime);
  if (it == gui_surfaces.end()) return;
  auto& surface = it->second;
  // This is the actual owner shutdown, not a per-frame stall.
  surface.queue->wait_idle();
  CollectGui(surface, true);
  gui_surfaces.erase(it);
  gui_work.store(!gui_surfaces.empty(), std::memory_order_release);
}

}  // namespace renodx::addons::dlss5::ui::layer_view

