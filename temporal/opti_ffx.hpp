/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <wrl/client.h>

#include <array>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <utility>

#include "../detour_guard.hpp"
#include "../fg_xefg.hpp"
#include "../temporal_backend_api.hpp"
#include "../temporal_fg_api.hpp"

namespace renodx::addons::dlss5::temporal_backend::opti_ffx {
using fg::xefg::SourceTemporalAccess;
using Microsoft::WRL::ComPtr;

namespace internal {
// Public FidelityFX 1.1.4 ABI. The native contract test checks these layouts
// against the pinned headers; no OptiScaler-private object is accessed.
struct Header {
  uint64_t type = 0;
  Header* next = nullptr;
};
struct MemoryUsage {
  uint64_t total = 0, aliasable = 0;
};
struct QueryMemory {
  Header header{.type = 0x20007};
  MemoryUsage* memory = nullptr;
};
using Create = uint32_t (*)(void**, Header*, const void*);
using Destroy = uint32_t (*)(void**, const void*);
using Configure = uint32_t (*)(void**, const Header*);
using Dispatch = uint32_t (*)(void**, const Header*);
using Query = uint32_t (*)(void**, Header*);

inline thread_local uint32_t own_calls = 0;
struct OwnCall {
  OwnCall() { ++own_calls; }
  ~OwnCall() { --own_calls; }
};

struct Slot {
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> commands;
  std::array<ComPtr<ID3D12Resource>, 3> inputs;
  ComPtr<ID3D12Resource> scratch;
  uint64_t consumed = 0;
};
struct Owner {
  std::shared_mutex mutex;
  std::condition_variable_any finished;
  SourceTemporalAccess access;
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12CommandQueue> queue;
  ComPtr<ID3D12Fence> fence;
  std::array<Slot, RING_SIZE> slots;
  void* generator = nullptr;
  uint32_t width = 0, height = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  DXGI_COLOR_SPACE_TYPE color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  bool inverted_depth = true;
  uint64_t sequence = 0, signaled = 0;
  uint32_t next_slot = 0, pending_slot = UINT32_MAX;
  DestroyGeneratorDx12Fn destroy = nullptr;
  bool retired = false;

  ~Owner() {
    if (fence != nullptr && signaled != 0 && fence->GetCompletedValue() < signaled) {
      if (const HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
          event != nullptr) {
        if (SUCCEEDED(fence->SetEventOnCompletion(signaled, event))) {
          WaitForSingleObject(event, INFINITE);
        }
        CloseHandle(event);
      }
    }
    if (generator != nullptr && destroy != nullptr) {
      const fg::xefg::ScopedSourceTemporalSdkCall sdk_call(access);
      const OwnCall scope;
      destroy(generator);
    }
  }
};
struct State {
  std::shared_mutex mutex;
  HMODULE backend = nullptr, library = nullptr;
  std::wstring path;
  CreateGeneratorDx12Fn create = nullptr;
  RecordGeneratorDx12Fn record = nullptr;
  DestroyGeneratorDx12Fn destroy = nullptr;
  Query query = nullptr;
  std::array<void*, 4> real{};
  std::array<detour_guard::Record, 4> hooks{};
  std::shared_ptr<Owner> owner;
  void* native_context = nullptr;
  void* estimated_context = nullptr;
  bool installed = false, stopped = false;
};
inline State state;
// Public FFX calls can synchronously call another public entry point. Keep
// native takeover and our create/record/destroy in that same reentrant order.
inline std::recursive_mutex calls;

inline void RetireOwner(uintptr_t source_owner) noexcept {
  try {
    const std::lock_guard operation(calls);
    std::shared_ptr<Owner> removed;
    {
      std::shared_lock lock(state.mutex);
      if (state.owner == nullptr || (source_owner != 0 && state.owner->access.source_owner != source_owner))
        return;
      removed = state.owner;
    }
    std::unique_lock lock(removed->mutex);
    removed->retired = true;
    removed->finished.wait(lock,
                           [&] { return removed->pending_slot == UINT32_MAX; });
    lock.unlock();
    {
      std::unique_lock state_lock(state.mutex);
      if (state.owner == removed) {
        state.owner.reset();
      }
    }
    removed.reset();
  } catch (...) {
  }
}

inline uint32_t ObserveCreate(void** context, Header* description,
                              const void* allocation) {
  const std::lock_guard operation(calls);
  const bool native =
      own_calls == 0 && description != nullptr && description->type == 0x20001;
  if (native) {
    RetireOwner(0);
  }
  const auto result =
      reinterpret_cast<Create>(state.real[0])(context, description, allocation);
  if (native && result == 0 && context != nullptr) {
    std::unique_lock lock(state.mutex);
    state.native_context = *context;
  } else if (own_calls != 0 && description != nullptr && description->type == 0x20001 && result == 0 && context != nullptr) {
    std::unique_lock lock(state.mutex);
    state.estimated_context = *context;
  }
  return result;
}
inline uint32_t ObserveDestroy(void** context, const void* allocation) {
  const std::lock_guard operation(calls);
  const auto handle = (context != nullptr ? *context : nullptr);
  bool native = false;
  {
    std::shared_lock lock(state.mutex);
    native =
        own_calls == 0 && handle != nullptr && (handle == state.native_context || handle == state.estimated_context);
  }
  if (native) {
    RetireOwner(0);
  }
  const auto result =
      reinterpret_cast<Destroy>(state.real[1])(context, allocation);
  if (result == 0) {
    std::unique_lock lock(state.mutex);
    if (native && state.native_context == handle) {
      state.native_context = nullptr;
    }
    if (state.estimated_context == handle) {
      state.estimated_context = nullptr;
    }
  }
  return result;
}
inline uint32_t ObserveConfigure(void** context, const Header* description) {
  const std::lock_guard operation(calls);
  if (own_calls == 0 && description != nullptr && description->type == 0x20002) {
    RetireOwner(0);
    std::unique_lock lock(state.mutex);
    state.native_context = (context != nullptr ? *context : nullptr);
  }
  return reinterpret_cast<Configure>(state.real[2])(context, description);
}
inline uint32_t ObserveDispatch(void** context, const Header* description) {
  const std::lock_guard operation(calls);
  if (own_calls == 0 && description != nullptr && (description->type == 0x20004 || description->type == 0x2000c)) {
    RetireOwner(0);
    std::unique_lock lock(state.mutex);
    state.native_context = (context != nullptr ? *context : nullptr);
  }
  return reinterpret_cast<Dispatch>(state.real[3])(context, description);
}

inline HMODULE OptiTarget(void* address) noexcept {
  for (uint32_t hop = 0; address != nullptr && hop < 12; ++hop) {
    HMODULE image = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(address), &image);
    const auto resource =
        (image != nullptr
             ? FindResourceW(image, MAKEINTRESOURCEW(1), MAKEINTRESOURCEW(16))
             : nullptr);
    if (resource != nullptr) {
      const auto loaded = LoadResource(image, resource);
      const auto* text = static_cast<const wchar_t*>(LockResource(loaded));
      const auto size = SizeofResource(image, resource) / sizeof(wchar_t);
      constexpr wchar_t name[] = L"OptiScaler";
      for (uint32_t index = 0;
           text != nullptr && index + std::size(name) <= size; ++index) {
        if (std::memcmp(text + index, name, sizeof(name) - sizeof(wchar_t)) == 0)
          return image;
      }
    }
    std::array<uint8_t, 6> bytes{};
    if (!detour_guard::ReadCode(address, bytes.data(), bytes.size()))
      return nullptr;
    int32_t displacement = 0;
    std::memcpy(&displacement, bytes.data() + (bytes[0] == 0xe9 ? 1 : 2),
                sizeof(displacement));
    if (bytes[0] == 0xe9) {
      address = static_cast<uint8_t*>(address) + 5 + displacement;
    } else if (bytes[0] == 0xff && bytes[1] == 0x25) {
      void* target = nullptr;
      if (!detour_guard::ReadCode(static_cast<uint8_t*>(address) + 6 + displacement,
                                  &target, sizeof(target)))
        return nullptr;
      address = target;
    } else if (bytes[0] == 0xeb) {
      address =
          static_cast<uint8_t*>(address) + 2 + static_cast<int8_t>(bytes[1]);
    } else {
      return nullptr;
    }
  }
  return nullptr;
}
}  // namespace internal

// Device-time setup, outside the rendering path. A changed player INI is never
// used to manufacture readiness: the loaded public FFX input must answer it.
inline bool Configure(HMODULE backend, const wchar_t* library_path) noexcept {
  using namespace internal;
  try {
    const std::lock_guard operation(calls);
    std::unique_lock lock(state.mutex);
    if (state.installed) {
      state.stopped = false;
      return true;
    }
    if (backend == nullptr || library_path == nullptr || !std::filesystem::path(library_path).is_absolute())
      return false;
    const auto library = LoadLibraryExW(library_path, nullptr,
                                        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (library == nullptr)
      return false;
    const std::array<const char*, 4> names{
        "ffxCreateContext", "ffxDestroyContext", "ffxConfigure", "ffxDispatch"};
    HMODULE opti = nullptr;
    for (size_t index = 0; index < names.size(); ++index) {
      state.real[index] =
          reinterpret_cast<void*>(GetProcAddress(library, names[index]));
      const auto target = OptiTarget(state.real[index]);
      if (target == nullptr || (opti != nullptr && target != opti)) {
        FreeLibrary(library);
        return false;
      }
      opti = target;
    }
    state.query = reinterpret_cast<Query>(GetProcAddress(library, "ffxQuery"));
    state.create = reinterpret_cast<CreateGeneratorDx12Fn>(
        GetProcAddress(backend, "NexusTemporalCreateGeneratorDx12"));
    state.record = reinterpret_cast<RecordGeneratorDx12Fn>(
        GetProcAddress(backend, "NexusTemporalRecordGeneratorDx12"));
    state.destroy = reinterpret_cast<DestroyGeneratorDx12Fn>(
        GetProcAddress(backend, "NexusTemporalDestroyGeneratorDx12"));
    if (state.query == nullptr || OptiTarget(reinterpret_cast<void*>(state.query)) != opti || state.create == nullptr || state.record == nullptr || state.destroy == nullptr) {
      FreeLibrary(library);
      return false;
    }
    HMODULE pinned = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            reinterpret_cast<LPCWSTR>(&ObserveCreate),
                            &pinned)
        || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                               reinterpret_cast<LPCWSTR>(state.create), &pinned)) {
      FreeLibrary(library);
      return false;
    }
    const std::array<void*, 4> detours{
        reinterpret_cast<void*>(&ObserveCreate),
        reinterpret_cast<void*>(&ObserveDestroy),
        reinterpret_cast<void*>(&ObserveConfigure),
        reinterpret_cast<void*>(&ObserveDispatch)};
    std::array<detour_guard::Hook, 4> hooks;
    for (size_t index = 0; index < hooks.size(); ++index) {
      hooks[index] = {.name = "Temporal public FFX owner",
                      .real = &state.real[index],
                      .detour = detours[index],
                      .record = &state.hooks[index]};
    }
    size_t failed = 0;
    const auto count = detour_guard::AttachAll(hooks, &failed);
    state.installed = count == hooks.size();
    state.stopped = !state.installed;
    state.library = library;
    state.path = library_path;
    state.backend = backend;
    return state.installed;
  } catch (...) {
    return false;
  }
}

inline bool UsesPublicFfxInput() noexcept {
  using namespace internal;
  Query query = nullptr;
  {
    std::shared_lock lock(state.mutex);
    if (!state.installed || state.stopped)
      return false;
    query = state.query;
  }
  MemoryUsage memory;
  QueryMemory description{.memory = &memory};
  // This public null-context reply is provided by the supported OptiScaler
  // FFX input, independently of whether it has created a frame generator.
  return query(nullptr, &description.header) == 0 && memory.total == 32768 && memory.aliasable == 32768;
}

inline bool Ready(const SourceTemporalAccess& access) noexcept {
  {
    std::shared_lock lock(internal::state.mutex);
    if (internal::state.native_context != nullptr || access.native_guides || access.queue == nullptr
        || !access.output || access.context == 0 || access.source_owner == 0)
      return false;
  }
  return UsesPublicFfxInput();
}

inline void Retire(uintptr_t source_owner) noexcept {
  internal::RetireOwner(source_owner);
}

inline WindowResult Submit(const SourceTemporalAccess& access,
                           const WindowFrameDx12& frame) noexcept {
  using namespace internal;
  const std::lock_guard operation(calls);
  const fg::xefg::ScopedSourceTemporalSdkCall sdk_call(access);
  if (!frame.enabled) {
    RetireOwner(access.source_owner);
    return WindowResult::DISABLED;
  }
  if (!Ready(access) || frame.final_color == nullptr || frame.motion == nullptr || frame.depth == nullptr)
    return WindowResult::INVALID_INPUT;
  try {
    const auto color = frame.final_color->GetDesc();
    std::shared_ptr<Owner> owner;
    {
      std::shared_lock lock(state.mutex);
      owner = state.owner;
    }
    if (owner != nullptr && (owner->access.source_owner != access.source_owner || owner->access.source_generation != access.source_generation || owner->access.output != access.output || owner->access.context != access.context || owner->width != color.Width || owner->height != color.Height || owner->format != color.Format || owner->color_space != frame.color_space || owner->inverted_depth != frame.inverted_depth)) {
      RetireOwner(0);
      owner.reset();
    }
    if (owner == nullptr) {
      owner = std::make_shared<Owner>();
      owner->access = access;
      owner->access.swapchain = nullptr;
      owner->queue = access.queue;
      owner->destroy = state.destroy;
      owner->width = static_cast<uint32_t>(color.Width);
      owner->height = color.Height;
      owner->format = color.Format;
      owner->color_space = frame.color_space;
      owner->inverted_depth = frame.inverted_depth;
      if (FAILED(owner->queue->GetDevice(IID_PPV_ARGS(&owner->device))) || FAILED(owner->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&owner->fence))))
        return WindowResult::FAILED;
      const OwnCall scope;
      const CreateGeneratorDx12 information{
          .device = owner->device.Get(),
          .width = static_cast<uint32_t>(color.Width),
          .height = color.Height,
          .format = color.Format,
          .color_space = frame.color_space,
          .inverted_depth = frame.inverted_depth,
          .library_path = state.path.c_str()};
      if (state.create(&information, &owner->generator) != WindowResult::READY)
        return WindowResult::FAILED;
      std::unique_lock lock(state.mutex);
      if (state.native_context != nullptr || state.owner != nullptr)
        return WindowResult::INVALID_INPUT;
      state.owner = owner;
    }
    std::unique_lock lock(owner->mutex);
    if (owner->retired || owner->pending_slot != UINT32_MAX)
      return WindowResult::INVALID_INPUT;
    auto& slot = owner->slots[owner->next_slot];
    if (slot.consumed != 0 && owner->fence->GetCompletedValue() < slot.consumed)
      return WindowResult::DISABLED;
    bool submitted = false;
    const auto abandon = [&](Owner*) {
      if (!submitted) {
        lock.unlock();
        RetireOwner(access.source_owner);
      }
    };
    const std::unique_ptr<Owner, decltype(abandon)> settle(owner.get(), abandon);
    const std::array<ID3D12Resource*, 3> sources{frame.final_color,
                                                 frame.motion, frame.depth};
    const std::array<D3D12_RESOURCE_STATES, 3> states{
        frame.color_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
    if (slot.allocator == nullptr) {
      if (FAILED(owner->device->CreateCommandAllocator(
              D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator)))
          || FAILED(owner->device->CreateCommandList(
              0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(), nullptr,
              IID_PPV_ARGS(&slot.commands)))
          || FAILED(slot.commands->Close()))
        return WindowResult::FAILED;
    }
    if (FAILED(slot.allocator->Reset()) || FAILED(slot.commands->Reset(slot.allocator.Get(), nullptr)))
      return WindowResult::FAILED;
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    for (size_t index = 0; index < sources.size(); ++index) {
      auto description = sources[index]->GetDesc();
      description.Flags = D3D12_RESOURCE_FLAG_NONE;
      const auto previous =
          (slot.inputs[index] != nullptr ? slot.inputs[index]->GetDesc()
                                         : D3D12_RESOURCE_DESC{});
      if (slot.inputs[index] == nullptr || description.Width != previous.Width || description.Height != previous.Height || description.Format != previous.Format) {
        slot.inputs[index].Reset();
        if (FAILED(owner->device->CreateCommittedResource(
                &heap, D3D12_HEAP_FLAG_NONE, &description,
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
                IID_PPV_ARGS(&slot.inputs[index]))))
          return WindowResult::FAILED;
      }
      std::array<D3D12_RESOURCE_BARRIER, 2> barriers{};
      barriers[0] = {
          .Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
          .Transition = {.pResource = sources[index],
                         .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                         .StateBefore = states[index],
                         .StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE}};
      barriers[1] = {
          .Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
          .Transition = {.pResource = slot.inputs[index].Get(),
                         .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                         .StateBefore =
                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                         .StateAfter = D3D12_RESOURCE_STATE_COPY_DEST}};
      slot.commands->ResourceBarrier(2, barriers.data());
      slot.commands->CopyResource(slot.inputs[index].Get(), sources[index]);
      for (auto& barrier : barriers)
        std::swap(barrier.Transition.StateBefore,
                  barrier.Transition.StateAfter);
      slot.commands->ResourceBarrier(2, barriers.data());
    }
    if (slot.scratch == nullptr) {
      auto description = frame.final_color->GetDesc();
      description.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
      if (FAILED(owner->device->CreateCommittedResource(
              &heap, D3D12_HEAP_FLAG_NONE, &description,
              D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
              IID_PPV_ARGS(&slot.scratch))))
        return WindowResult::FAILED;
    }
    auto input = frame;
    input.final_color = slot.inputs[0].Get();
    input.color_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    input.motion = slot.inputs[1].Get();
    input.depth = slot.inputs[2].Get();
    const OwnCall scope;
    const GeneratorFrameDx12 generation{.commands = slot.commands.Get(),
                                        .input = &input,
                                        .output = slot.scratch.Get(),
                                        .backend_sequence = owner->sequence + 1,
                                        .reset = frame.discontinuity};
    const auto result = state.record(owner->generator, &generation);
    if (result != WindowResult::READY && result != WindowResult::WARMING)
      return result;
    if (FAILED(slot.commands->Close()) || (frame.producer_fence != nullptr && FAILED(owner->queue->Wait(frame.producer_fence, frame.producer_value))))
      return WindowResult::FAILED;
    ID3D12CommandList* commands[]{slot.commands.Get()};
    owner->queue->ExecuteCommandLists(1, commands);
    ++owner->sequence;
    owner->pending_slot = owner->next_slot;
    owner->next_slot = (owner->next_slot + 1) % RING_SIZE;
    submitted = true;
    return result;
  } catch (...) {
    return WindowResult::FAILED;
  }
}

inline void Finish(const SourceTemporalAccess& access,
                   HRESULT status) noexcept {
  using namespace internal;
  std::shared_ptr<Owner> owner;
  {
    std::shared_lock lock(state.mutex);
    owner = state.owner;
  }
  if (owner == nullptr || owner->access.source_owner != access.source_owner)
    return;
  std::unique_lock lock(owner->mutex);
  if (owner->pending_slot == UINT32_MAX)
    return;
  const uint64_t value = owner->signaled + 1;
  if (SUCCEEDED(owner->queue->Signal(owner->fence.Get(), value))) {
    owner->signaled = value;
    owner->slots[owner->pending_slot].consumed = value;
  } else {
    owner->retired = true;
  }
  owner->pending_slot = UINT32_MAX;
  owner->finished.notify_all();
  if (FAILED(status)) {
    owner->retired = true;
  }
  lock.unlock();
  if (status == S_OK) {
    fg::xefg::ObserveSourceTemporalStatus(access);
  }
}

inline void Stop() noexcept {
  using namespace internal;
  const std::lock_guard operation(calls);
  RetireOwner(0);
  std::unique_lock lock(state.mutex);
  state.stopped = true;
  // The pinned public observers keep forwarding and tracking native ownership.
  // ReShade may register again after rebuilding; no duplicate detours are
  // added.
}
}  // namespace renodx::addons::dlss5::temporal_backend::opti_ffx
