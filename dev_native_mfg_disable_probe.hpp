/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#if defined(NR_NEXUS_DEV_CONTROL)
#include <include/reshade.hpp>
#include <d3d12.h>
#include <TraceLoggingProvider.h>
#include <wrl/client.h>
#pragma comment(lib, "dxguid.lib")

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <vector>

#include "temporal/dev_xefg_stage_timing.hpp"

namespace renodx::addons::dlss5::native_mfg_disable_probe {
namespace timing = temporal_backend::xefg_stage_timing;

inline bool Selected() noexcept {
  TRACELOGGING_DEFINE_PROVIDER_STORAGE(provider, "NRNexusNativeMfgDisableObservation",
      (0xd8ef271f, 0x103e, 0x49d7, 0x92, 0x42, 0x6e, 0xaf, 0x3d, 0x38, 0xab, 0xc0));
  struct Registration {
    Registration() noexcept { TraceLoggingRegister(&provider); }
    ~Registration() { TraceLoggingUnregister(&provider); }
  };
  static const Registration registration;
  return timing::Enabled() && TraceLoggingProviderEnabled(&provider, 5, 0);
}

// Recording identities alone do not prove GPU contents.
struct Copy {
  uint64_t serial;
  uint64_t source;
  uint64_t list;
  uint64_t offset;
};
struct Destination {
  reshade::api::device* device;
  Copy last_recorded;
  Microsoft::WRL::ComPtr<ID3D12Fence> fence;
  uint64_t fence_value = 0;
  bool list_current = true;
};
inline std::atomic_bool armed = false;
inline std::shared_mutex ledger_mutex;
// The private buffer has the same GPU lifetime bound as its source: the side
// copy immediately precedes the application's read from that source. Never
// recycle a slot, even if a list escapes our submit hooks or is replayed.
inline constexpr uint32_t SNAPSHOT_CAPACITY = 65536;
struct Source {
  ID3D12Device* device = nullptr;
  Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
  const volatile uint8_t* bytes = nullptr;
  uint32_t next_slot = 0;
};
struct Snapshot {
  Copy copy;
  uint64_t destination;
  uint32_t slot;
  bool submitted = false;
  bool recording_closed = false;
  uint64_t queue = 0;
  Microsoft::WRL::ComPtr<ID3D12Fence> fence;
  uint64_t signal = 0;
};
inline std::unordered_map<uint64_t, Source> sources;
inline std::unordered_map<uint64_t, Snapshot> snapshots;
inline std::unordered_map<uint64_t, Destination> destinations;
inline uint64_t next_serial = 0;

// Called under the ledger lock on later events, never waits or maps SL memory.
// Closed means Reset/destroy (no further replay), not ID3D12CommandList::Close.
inline void PollLocked() {
  std::erase_if(snapshots, [](const auto& entry) {
    const auto& sample = entry.second;
    if (!sample.recording_closed || !sample.fence || sample.signal == 0) return false;
    const auto completed = sample.fence->GetCompletedValue();
    if (completed == UINT64_MAX) return true;
    if (completed < sample.signal) return false;
    const auto src = sources.find(sample.copy.source);
    if (src == sources.end()) return true;
    const uint8_t byte = src->second.bytes[sample.slot];
    TraceLoggingWrite(timing::Provider(), "NativeMfgDisableSnapshot", TraceLoggingLevel(5),
        TraceLoggingUInt64(sample.copy.serial, "CopySerial"), TraceLoggingUInt64(sample.copy.source, "Source"),
        TraceLoggingUInt64(sample.destination, "Destination"), TraceLoggingUInt64(sample.copy.list, "CommandList"),
        TraceLoggingUInt32(sample.slot, "Slot"), TraceLoggingUInt64(sample.queue, "Queue"),
        TraceLoggingPointer(sample.fence.Get(), "Fence"), TraceLoggingUInt64(sample.signal, "SignalValue"),
        TraceLoggingUInt64(completed, "CompletedBeforeRead"), TraceLoggingUInt64(timing::Qpc(), "SampleQpc"),
        TraceLoggingUInt8(byte, "GpuByte"));
    return true;
  });
}

inline void Bind(ID3D12Resource* resource) {
  if (resource == nullptr || !Selected()) return;
  const auto id = reinterpret_cast<uint64_t>(resource);
  {
    const std::unique_lock lock(ledger_mutex);
    PollLocked();
    if (sources.contains(id)) return;
  }
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  if (FAILED(resource->GetDevice(IID_PPV_ARGS(&device)))) return;
  Source state{.device = device.Get()};
  D3D12_HEAP_PROPERTIES heap{};
  if (resource->GetDesc().Dimension == D3D12_RESOURCE_DIMENSION_BUFFER
      && SUCCEEDED(resource->GetHeapProperties(&heap, nullptr))) {
    heap = {.Type = D3D12_HEAP_TYPE_READBACK, .CreationNodeMask = heap.CreationNodeMask,
            .VisibleNodeMask = heap.VisibleNodeMask};
    const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = SNAPSHOT_CAPACITY,
        .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0},
        .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    if (SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&state.buffer)))) {
      const D3D12_RANGE read_range{0, SNAPSHOT_CAPACITY};
      void* data = nullptr;
      if (SUCCEEDED(state.buffer->Map(0, &read_range, &data))) state.bytes = static_cast<const uint8_t*>(data);
    }
  }
  const std::unique_lock lock(ledger_mutex);
  sources.try_emplace(id, std::move(state));
  armed.store(true, std::memory_order_release);
}

inline bool OnCopy(reshade::api::command_list* cmd, reshade::api::resource source, uint64_t source_offset,
                   reshade::api::resource dest, uint64_t dest_offset, uint64_t size) {
  // Only associate a copy containing the actual flag byte at source offset zero.
  static thread_local bool copying_snapshot = false;
  if (copying_snapshot || size == 0 || !armed.load(std::memory_order_acquire) || !Selected()) return false;
  auto* device = cmd->get_device();
  if (device->get_api() != reshade::api::device_api::d3d12) return false;
  Copy copy{};
  Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
  uint32_t slot = 0;
  {
    const std::unique_lock lock(ledger_mutex);
    const auto src = sources.find(source.handle);
    if (source_offset != 0 || dest_offset != 0 || src == sources.end()) {
      // A foreign overwrite may supersede our source. Never label a later Map as that copy.
      const auto prev = destinations.find(dest.handle);
      if (prev != destinations.end() && dest_offset <= prev->second.last_recorded.offset
          && prev->second.last_recorded.offset - dest_offset < size) destinations.erase(prev);
      return false;
    }
    copy = {++next_serial, source.handle, cmd->get_native(), dest_offset};
    destinations.insert_or_assign(dest.handle, Destination{device, copy});
    if (size == 1 && src->second.bytes && src->second.next_slot < SNAPSHOT_CAPACITY) {
      slot = src->second.next_slot++;
      snapshots.emplace(copy.serial, Snapshot{.copy = copy, .destination = dest.handle, .slot = slot});
      buffer = src->second.buffer;
    }
  }
  if (buffer) {
    // Source is already copy-readable. Leave both application resources untouched.
    struct Restore { bool& value; ~Restore() { value = false; } } restore{copying_snapshot};
    copying_snapshot = true;
    cmd->copy_buffer_region(source, 0, reshade::api::resource{reinterpret_cast<uint64_t>(buffer.Get())}, slot, 1);
  }
  TraceLoggingWrite(timing::Provider(), "NativeMfgDisableCopy", TraceLoggingLevel(5),
      TraceLoggingUInt64(copy.serial, "CopySerial"), TraceLoggingUInt64(copy.list, "CommandList"),
      TraceLoggingUInt64(copy.source, "Source"), TraceLoggingUInt64(dest.handle, "Destination"),
      TraceLoggingUInt64(dest_offset, "DestinationOffset"), TraceLoggingUInt64(size, "Bytes"),
      TraceLoggingBool(buffer.Get() != nullptr, "SnapshotRecorded"));
  return false;
}

// Take the last recorded destination/copy ID before the application's real submit so that a
// command-list reset or re-record following the forward cannot attach a fence to a later copy.
struct SubmitCopy { uint64_t destination, copy; };
inline std::vector<SubmitCopy> BeforeSubmit(UINT count, ID3D12CommandList* const* lists) {
  std::vector<SubmitCopy> copies;
  if (!armed.load(std::memory_order_acquire)) return copies;
  const bool selected = Selected();
  const std::unique_lock lock(ledger_mutex);
  // Track previously recorded slots even while the provider is temporarily disabled.
  for (auto it = snapshots.begin(); it != snapshots.end();) {
    auto& sample = it->second;
    if (sample.recording_closed) { ++it; continue; }
    bool replay = false;
    for (UINT i = 0; i < count; ++i) {
      if (sample.copy.list != reinterpret_cast<uint64_t>(lists[i])) continue;
      if (sample.submitted) { replay = true; break; }
      sample.submitted = true;
      copies.push_back({sample.destination, sample.copy.serial});
    }
    if (replay) it = snapshots.erase(it);
    else ++it;
  }
  if (!selected) return copies;
  for (auto& [dest, entry] : destinations) {
    if (!entry.list_current) continue;
    for (UINT i = 0; i < count; ++i) {
      if (entry.last_recorded.list != reinterpret_cast<uint64_t>(lists[i])) continue;
      if (std::none_of(copies.begin(), copies.end(), [&](const auto& item) { return item.copy == entry.last_recorded.serial; })) {
        copies.push_back({dest, entry.last_recorded.serial});
      }
      entry.fence.Reset();
      entry.fence_value = 0;
      break;
    }
  }
  return copies;
}

inline void AfterSubmit(const std::vector<SubmitCopy>& copies, ID3D12CommandQueue* queue,
                        ID3D12Fence* fence, uint64_t value) {
  if (copies.empty()) return;
  for (const auto item : copies) {
    {
      const std::unique_lock lock(ledger_mutex);
      if (const auto sample = snapshots.find(item.copy); sample != snapshots.end()) {
        if (fence && value != 0) {
          sample->second.queue = reinterpret_cast<uint64_t>(queue);
          sample->second.fence = fence;
          sample->second.signal = value;
        } else {
          // Lose only this observation, never recycle its GPU address.
          snapshots.erase(sample);
        }
      }
      const auto it = destinations.find(item.destination);
      if (it != destinations.end() && it->second.last_recorded.serial == item.copy) {
        it->second.fence = fence;
        it->second.fence_value = value;
      }
    }
    TraceLoggingWrite(timing::Provider(), "NativeMfgDisableSubmit", TraceLoggingLevel(5),
        TraceLoggingUInt64(item.copy, "CopySerial"), TraceLoggingPointer(queue, "Queue"),
        TraceLoggingPointer(fence, "Fence"), TraceLoggingUInt64(value, "SignalValue"));
  }
}

// Covers a native SL command list that did not pass through a ReShade copy callback.
inline bool IsNamedReadback(reshade::api::resource resource) noexcept {
  auto* native = reinterpret_cast<ID3D12Resource*>(resource.handle);
  constexpr char name[] = "buf.disable-interpolation-readback";
  constexpr wchar_t wide[] = L"buf.disable-interpolation-readback";
  char text[sizeof(name)]{};
  UINT bytes = sizeof(text);
  if (SUCCEEDED(native->GetPrivateData(WKPDID_D3DDebugObjectName, &bytes, text))
      && bytes >= sizeof(name) - 1 && std::memcmp(text, name, sizeof(name)) == 0) return true;
  wchar_t wtext[sizeof(wide) / sizeof(wchar_t)]{};
  bytes = sizeof(wtext);
  return SUCCEEDED(native->GetPrivateData(WKPDID_D3DDebugObjectNameW, &bytes, wtext))
      && bytes >= sizeof(wide) - sizeof(wchar_t) && std::memcmp(wtext, wide, sizeof(wide)) == 0;
}

inline void OnMap(reshade::api::device* device, reshade::api::resource resource, uint64_t offset,
                  uint64_t size, reshade::api::map_access access, void** data) {
  if (!armed.load(std::memory_order_acquire) || !Selected() || data == nullptr || *data == nullptr
      || (access != reshade::api::map_access::read_only && access != reshade::api::map_access::read_write)
      || device->get_api() != reshade::api::device_api::d3d12) return;
  Destination observation{};
  {
    const std::shared_lock lock(ledger_mutex);
    const auto it = destinations.find(resource.handle);
    if (it != destinations.end() && it->second.device == device) observation = it->second;
  }
  const auto& copy = observation.last_recorded;
  // D3D12 Map returns the start of the subresource, regardless of its CPU read range.
  if (offset != 0 || size == 0 || (copy.serial == 0 && !IsNamedReadback(resource))) return;
  const auto completed = (observation.fence ? observation.fence->GetCompletedValue() : 0);
  const auto qpc = timing::Qpc();
  const uint8_t value = *static_cast<const volatile uint8_t*>(*data);
  TraceLoggingWrite(timing::Provider(), "NativeMfgDisableMap", TraceLoggingLevel(5),
      TraceLoggingUInt64(copy.serial, "LastRecordedCopy"), TraceLoggingUInt64(copy.source, "Source"),
      TraceLoggingUInt64(resource.handle, "Destination"), TraceLoggingUInt64(copy.offset, "FlagOffset"),
      TraceLoggingPointer(observation.fence.Get(), "Fence"), TraceLoggingUInt64(observation.fence_value, "SignalValue"),
      TraceLoggingUInt64(completed, "CompletedBeforeRead"), TraceLoggingUInt64(qpc, "SampleQpc"),
      TraceLoggingUInt8(value, "MappedByte"));
}

inline void ForgetRecording(reshade::api::command_list* cmd) {
  if (!armed.load(std::memory_order_acquire)) return;
  const auto list = cmd->get_native();
  const std::unique_lock lock(ledger_mutex);
  for (auto it = snapshots.begin(); it != snapshots.end();) {
    auto& sample = it->second;
    if (sample.copy.list == list) {
      if (!sample.submitted) { it = snapshots.erase(it); continue; }
      sample.recording_closed = true;
    }
    ++it;
  }
  for (auto& [dest, entry] : destinations) {
    if (entry.last_recorded.list == list) entry.list_current = false;
  }
}

inline void OnDestroy(reshade::api::device*, reshade::api::resource resource) {
  if (!armed.load(std::memory_order_acquire)) return;
  // A COM Release may itself notify ReShade. Drop the buffer outside the lock.
  decltype(sources)::node_type retired;
  const std::unique_lock lock(ledger_mutex);
  if (sources.contains(resource.handle)) {
    PollLocked();
    std::erase_if(snapshots, [&](const auto& e) { return e.second.copy.source == resource.handle; });
    retired = sources.extract(resource.handle);
  }
  destinations.erase(resource.handle);
  std::erase_if(destinations, [&](const auto& e) { return e.second.last_recorded.source == resource.handle; });
  armed.store(!sources.empty(), std::memory_order_release);
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (!armed.load(std::memory_order_acquire) || device->get_api() != reshade::api::device_api::d3d12) return;
  const auto* native = reinterpret_cast<ID3D12Device*>(device->get_native());
  std::vector<decltype(sources)::node_type> retired;
  const std::unique_lock lock(ledger_mutex);
  PollLocked();
  for (auto it = sources.begin(); it != sources.end();) {
    if (it->second.device == native) retired.push_back(sources.extract(it++));
    else ++it;
  }
  std::erase_if(snapshots, [&](const auto& e) { return !sources.contains(e.second.copy.source); });
  std::erase_if(destinations, [&](const auto& e) { return e.second.device == device; });
  armed.store(!sources.empty(), std::memory_order_release);
}
}  // namespace renodx::addons::dlss5::native_mfg_disable_probe
#endif
