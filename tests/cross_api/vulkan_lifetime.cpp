/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

#include <windows.h>
#include <reshade.hpp>

#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>

#include "../../bridge/vulkan.hpp"

namespace {
using namespace renodx::addons::dlss5::bridge;
using namespace reshade::api;
using Microsoft::WRL::ComPtr;

// This add-on runs only inside the single-window Vulkan test fixture. Its
// renderer destroys and recreates the swapchain while keeping one VkDevice.
constexpr uint64_t INITIAL_VALUE = 1ull << 34;
constexpr GUID MARKER_ID{0x15759b9f, 0x29eb, 0x4d33, {0xb1, 0x2b, 0x80, 0xc7, 0x5f, 0x21, 0x30, 0x5f}};
std::atomic_uint live_devices{0}, live_resources{0};
uint32_t generation = 0;
ID3D12Device* cached = nullptr;

void Check(bool success, const char* reason) {
  if (success) return;
  std::fprintf(stderr, "Vulkan lifetime failed: %s\n", reason);
  std::fflush(stderr);
  ExitProcess(1);
}

// COM refcounts returned by Release are diagnostic hints. A private interface
// receives the object's final release even when other clients retain it.
class Marker final : public IUnknown {
 public:
  explicit Marker(std::atomic_uint& count) : count_(count) { ++count_; }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (id != IID_IUnknown) return E_NOINTERFACE;
    *out = this;
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
  ULONG STDMETHODCALLTYPE Release() override {
    const auto remaining = --refs_;
    if (!remaining) {
      --count_;
      delete this;
    }
    return remaining;
  }

 private:
  std::atomic<ULONG> refs_{1};
  std::atomic_uint& count_;
};

void Observe(ID3D12Object* object, std::atomic_uint& count) {
  auto* marker = new Marker(count);
  Check(SUCCEEDED(object->SetPrivateDataInterface(MARKER_ID, marker)), "SetPrivateDataInterface");
  marker->Release();
}

struct Cell {
  ComPtr<ID3D12Resource> texture;
  ComPtr<ID3D12Fence> ready;
  CaptureSlot slot{};

  ~Cell() {
    if (slot.texture_handle) CloseHandle(slot.texture_handle);
    if (slot.ready_handle) CloseHandle(slot.ready_handle);
  }

  void Create(ID3D12Device* owner, uint32_t width, uint32_t height, DXGI_FORMAT format, uint32_t index) {
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        .Width = width, .Height = height, .DepthOrArraySize = 1, .MipLevels = 1, .Format = format, .SampleDesc = {1, 0}};
    Check(SUCCEEDED(owner->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &desc,
        D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&texture))), "shared texture");
    Check(SUCCEEDED(owner->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&ready))), "shared fence");
    Check(SUCCEEDED(owner->CreateSharedHandle(texture.Get(), nullptr, GENERIC_ALL, nullptr, &slot.texture_handle))
              && SUCCEEDED(owner->CreateSharedHandle(ready.Get(), nullptr, GENERIC_ALL, nullptr, &slot.ready_handle)),
          "shared NT handles");
    Observe(texture.Get(), live_resources);
    Observe(ready.Get(), live_resources);
    slot.texture = texture.Get();
    slot.ready = ready.Get();
    slot.generation = generation;
    slot.index = index;
    slot.value = INITIAL_VALUE;
  }
};

struct Ring {
  std::array<Cell, SLOT_COUNT> cells;
  LUID luid{};
  uint32_t published = 0;
  uint32_t cancelled = 0;
  VulkanSource source;

  bool Acquire12(ID3D12Device* owner, uint32_t width, uint32_t height, DXGI_FORMAT format, CaptureSlot* result) {
    if (!cached) {
      cached = owner;
      Observe(owner, live_devices);
    }
    const auto adapter = owner->GetAdapterLuid();
    Check(owner == cached && live_devices == 1 && !std::memcmp(&adapter, &luid, sizeof(luid)), "export device changed");
    Check(generation == 1 ? width == 480 && height == 320 : width == 528 && height == 296, "wrong dimensions");
    const auto index = published % SLOT_COUNT;
    auto& cell = cells[index];
    if (!cell.texture) {
      cell.Create(owner, width, height, format, index);
    } else {
      Check(cell.ready->GetCompletedValue() == cell.slot.value, "slot still busy");
    }
    ++cell.slot.value;
    *result = cell.slot;
    return true;
  }

  void Cancel12(const CaptureSlot&) { ++cancelled; }
  bool Publish12(const CaptureSlot& slot) {
    const auto& expected = cells[published % SLOT_COUNT].slot;
    Check(slot.generation == generation && slot.index == expected.index && slot.value == expected.value
              && slot.texture == expected.texture && slot.ready == expected.ready, "invalid receipt");
    ++published;
    return true;
  }
};

std::unique_ptr<Ring> ring;

void Present(command_queue* queue, swapchain* chain, const rect*, const rect*, uint32_t, const rect*) {
  auto* api = queue->get_device();
  if (api->get_api() != device_api::vulkan) return;
  if (!ring) {
    ++generation;
    ring = std::make_unique<Ring>();
    Check(api->get_property(device_properties::adapter_luid, &ring->luid), "missing Vulkan adapter LUID");
  }
  Check(ring->source.Present(queue, chain, ring.get()), "Present");
}

void Finish(command_queue* queue, swapchain* chain) {
  if (queue->get_device()->get_api() != device_api::vulkan) return;
  Check(ring && ring->source.FinishPresent(queue, chain, ring.get()), "FinishPresent");
  const auto route = ring->source.GetRoute();
  Check(route == VulkanSource::Route::D3D12_FENCE || route == VulkanSource::Route::LOCAL_FENCE, "unexpected route");
  std::printf("published generation=%u frame=%u route=%s\n", generation, ring->published,
              route == VulkanSource::Route::D3D12_FENCE ? "semaphore" : "local");
}

void Destroy(swapchain* chain, bool) {
  if (chain->get_device()->get_api() != device_api::vulkan) return;
  Check(ring && !ring->cancelled && ring->published == 6 && live_resources == 2 * SLOT_COUNT, "incomplete generation");
  ring->source.Reset();
  for (const auto& cell : ring->cells) {
    Check(cell.slot.value == INITIAL_VALUE + 2 && cell.ready->GetCompletedValue() == cell.slot.value, "tail fence");
  }
  ring.reset();
  Check(live_resources == 0 && live_devices == 1, "resources retained or device lost during resize");
  std::printf("retired generation=%u resources=0 devices=1\n", generation);
  std::fflush(stdout);
}

void DestroyDevice(device* api) {
  if (api->get_api() != device_api::vulkan) return;
  Check(!ring && generation == 2 && live_devices == 1, "invalid destroy_device order");
  VulkanSource::DestroyDevice(api);
  Check(live_devices == 0, "export device survived destroy_device (requires independent D3D12 devices)");
  cached = nullptr;
  std::puts("destroy_device devices=0");
}
}  // namespace

extern "C" __declspec(dllexport) bool AddonInit(HMODULE module, HMODULE host) {
  if (!reshade::register_addon(module, host)) return false;
  reshade::register_event<reshade::addon_event::init_device>(VulkanSource::InitDevice);
  reshade::register_event<reshade::addon_event::destroy_device>(DestroyDevice);
  reshade::register_event<reshade::addon_event::present>(Present);
  reshade::register_event<reshade::addon_event::finish_present>(Finish);
  reshade::register_event<reshade::addon_event::destroy_swapchain>(Destroy);
  return true;
}

extern "C" __declspec(dllexport) void AddonUninit(HMODULE module, HMODULE host) {
  reshade::unregister_event<reshade::addon_event::destroy_swapchain>(Destroy);
  reshade::unregister_event<reshade::addon_event::finish_present>(Finish);
  reshade::unregister_event<reshade::addon_event::present>(Present);
  reshade::unregister_event<reshade::addon_event::destroy_device>(DestroyDevice);
  reshade::unregister_event<reshade::addon_event::init_device>(VulkanSource::InitDevice);
  Check(!ring && !cached && !live_devices && !live_resources && generation == 2, "objects retained on unload");
  reshade::unregister_addon(module, host);
  std::puts("PASS Vulkan lifetime");
  std::fflush(stdout);
}
