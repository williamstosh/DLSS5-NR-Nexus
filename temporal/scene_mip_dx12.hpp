/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// Adapted from MFG Unlocker live_d3d12.cpp, ShapeOf, SamplerMade,
// SamplersCopied and WriteSampler. Copyright (c) 2026 Michael Robles (MIT).
#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include "scene_render_controls.hpp"
#include "../third_party/mfg-unlocker/source/native/scene_feed/mip_bias_policy.h"

namespace renodx::addons::dlss5::scene_feed::render::sampler12 {

namespace mip = ::scene_feed::mip_bias;
using Microsoft::WRL::ComPtr;

// ReShade's portable sampler_desc drops CreateSampler2's uint border and
// unnormalized-coordinate flags. Preserve the native descriptor verbatim.
struct Description {
  D3D12_SAMPLER_DESC2 value{};
  bool second = false;

  template <typename T>
  static Description From(const T& desc) noexcept {
    static_assert(offsetof(D3D12_SAMPLER_DESC2, Flags) == sizeof(D3D12_SAMPLER_DESC));
    Description result;
    result.second = sizeof(T) == sizeof(result.value);
    std::memcpy(&result.value, &desc, sizeof(desc));
    return result;
  }

  bool Material() const noexcept {
    const auto& s = value;
    return mip::Classify({uint32_t(s.Filter), uint32_t(s.AddressU), uint32_t(s.AddressV), uint32_t(s.AddressW),
                          uint32_t(s.Flags), s.MipLODBias, s.MinLOD, s.MaxLOD}) == mip::Verdict::eBias;
  }
};

// Root signatures never change. Only the active dynamic ranges need to
// exist in a shadow heap. Holes and unused slots are not sampler inputs.
struct Ranges {
  static constexpr GUID KEY{0x56c96658, 0x0352, 0x4421, {0x82, 0xb1, 0xdf, 0xfd, 0x9d, 0x7b, 0x48, 0x70}};
  struct Range { UINT parameter, offset, count; };
  std::array<Range, D3D12_MAX_ROOT_COST> values;
  UINT count = 0;
  bool direct = false;

  static void Save(ID3D12RootSignature* signature, const D3D12_ROOT_SIGNATURE_DESC1& layout) {
    Ranges ranges{};
    ranges.direct = (layout.Flags & D3D12_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED) != 0;
    for (UINT i = 0; i < layout.NumParameters; ++i) {
      const auto& parameter = layout.pParameters[i];
      if (parameter.ParameterType != D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) continue;
      const auto& table = parameter.DescriptorTable;
      // D3D12 forbids mixing sampler ranges with other heap types.
      if (!table.NumDescriptorRanges || table.pDescriptorRanges[0].RangeType != D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER) continue;
      UINT offset = 0;
      for (UINT j = 0; j < table.NumDescriptorRanges; ++j) {
        const auto& range = table.pDescriptorRanges[j];
        if (ranges.count == ranges.values.size()) return;
        if (range.OffsetInDescriptorsFromTableStart != D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND) {
          offset = range.OffsetInDescriptorsFromTableStart;
        }
        ranges.values[ranges.count++] = {i, offset, range.NumDescriptors};
        offset += range.NumDescriptors;
      }
    }
    if (ranges.count || ranges.direct) signature->SetPrivateData(KEY, sizeof(ranges), &ranges);
  }
};

struct Mirror {
  ComPtr<ID3D12DescriptorHeap> views;
  ComPtr<ID3D12Device11> modern;
  std::weak_ptr<internal::Run> active;
  uint64_t original = 0, gpu = 0;
  SIZE_T cpu = 0;
  UINT count = 0, stride = 0;
  int32_t centi = 0;
  using Slots = std::bitset<D3D12_MAX_SHADER_VISIBLE_SAMPLER_HEAP_SIZE>;
  Slots known, material, dirty;

  void Invalidate(UINT index, bool changed) noexcept {
    known.reset(index);
    material.reset(index);
    dirty[index] = changed;
  }

  uint64_t Translate(uint64_t address) const noexcept {
    return address >= original && address - original < uint64_t(count) * stride
        ? gpu + (address - original) : address;
  }

  template <class Graphics>
  bool Affects(const Ranges& ranges, const Graphics& graphics) const noexcept {
    if (material.none()) return false;
    if (ranges.direct) return known.count() == count;
    bool changed = false;
    for (UINT i = 0; i < ranges.count; ++i) {
      const auto& range = ranges.values[i];
      const auto base = graphics.root_arguments[range.parameter].address;
      if (!base) continue;
      if (base < original || (base - original) / stride >= count) return false;
      const uint64_t start = (base - original) / stride + range.offset;
      const auto end = std::min<uint64_t>(start + range.count, count);
      for (uint64_t index = start; index < end; ++index) {
        if (!known[index]) return false;
        changed |= material[index];
      }
    }
    return changed;
  }

  void Write(ID3D12Device* device, UINT index, const Description& source, bool biased) const {
    auto desc = source.value;
    if (biased) desc.MipLODBias = mip::Biased(desc.MipLODBias, centi);
    const D3D12_CPU_DESCRIPTOR_HANDLE destination{cpu + SIZE_T(index) * stride};
    if (source.second) {
      modern->CreateSampler2(&desc, destination);
    } else {
      D3D12_SAMPLER_DESC first;
      std::memcpy(&first, &desc, sizeof(first));
      device->CreateSampler(&first, destination);
    }
  }
};

// A draw using a mirror never outlives the game's original GPU heap.
// Attach the mirrors to that heap, like the host GUI pipeline twin. Neither
// the registry nor the mirrors own a reference back to the original heap.
struct Heap {
  SIZE_T start = 0;
  UINT count = 0, stride = 0;
  uint64_t revision = 0;
  std::map<SIZE_T, Description> slots;
  std::vector<std::shared_ptr<Mirror>> versions;
};

class Lease final : public IUnknown {
 public:
  std::shared_ptr<Heap> heap;
  explicit Lease(std::shared_ptr<Heap> value) : heap(std::move(value)) {}
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** object) override {
    if (!object) return E_POINTER;
    if (id != __uuidof(IUnknown)) {
      *object = nullptr;
      return E_NOINTERFACE;
    }
    *object = static_cast<IUnknown*>(this);
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
  ULONG STDMETHODCALLTYPE Release() override {
    const ULONG left = --references_;
    if (!left) delete this;
    return left;
  }

 private:
  std::atomic<ULONG> references_{1};
};

class Registry {
  std::mutex mutex_, creation_;
  // CopyDescriptors sources are CPU-only. Shader-visible destination
  // metadata moves from here to its original heap on first binding.
  std::map<SIZE_T, Description> slots_;
  std::map<SIZE_T, std::weak_ptr<Heap>> heaps_;

  std::shared_ptr<Heap> Lookup(SIZE_T handle) {
    const auto found = heaps_.upper_bound(handle);
    if (found == heaps_.begin()) return {};
    auto heap = std::prev(found)->second.lock();
    if (!heap || handle - heap->start >= SIZE_T(heap->count) * heap->stride) return {};
    return heap;
  }

 public:
  bool available = false;

  // During OFF only retire previously registered destinations actually
  // overwritten by this operation. Never inspect the source or rescan.
  void Forget(SIZE_T first, SIZE_T bytes = 1) {
    if (!available) return;
    std::lock_guard lock(mutex_);
    const auto heap = Lookup(first);
    auto& slots = heap ? heap->slots : slots_;
    for (auto at = slots.lower_bound(first); at != slots.end() && at->first - first < bytes;) {
      if (heap) {
        ++heap->revision;
        const auto index = UINT((at->first - heap->start) / heap->stride);
        for (const auto& mirror : heap->versions) mirror->Invalidate(index, false);
      }
      at = slots.erase(at);
    }
  }

  // D3D12 has no sampler GetDesc. Retain its construction data once so a
  // later SR start can reuse static bindings. Defer classification and GPU
  // writes until an actual material draw uses this bias.
  void Record(ID3D12Device* device, SIZE_T destination, std::optional<Description> desc, SIZE_T from = 0) {
    if (!available) return;
    std::vector<std::shared_ptr<Mirror>> updates;
    UINT index = 0;
    bool biased = false;
    {
      std::lock_guard lock(mutex_);
      if (from) {
        if (const auto at = slots_.find(from); at != slots_.end()) desc = at->second;
      }
      const auto heap = Lookup(destination);
      auto& slots = heap ? heap->slots : slots_;
      if (desc) slots.insert_or_assign(destination, *desc);
      else slots.erase(destination);
      if (!heap) return;
      ++heap->revision;
      index = UINT((destination - heap->start) / heap->stride);
      for (const auto& mirror : heap->versions) {
        const auto run = mirror->active.lock();
        if (!run || !run->Active() || mirror->dirty.any()) {
          mirror->Invalidate(index, desc.has_value());
          continue;
        }
        updates.push_back(mirror);
        const bool can_write = desc && (!desc->second || mirror->modern);
        mirror->known[index] = can_write;
        if (can_write) biased = desc->Material();
        mirror->material[index] = can_write && biased;
      }
    }
    // A live GPU table can receive a volatile descriptor after recording.
    // Follow the game's slot write, with its original synchronization.
    for (const auto& update : updates) {
      if (desc && (!desc->second || update->modern)) update->Write(device, index, *desc, biased);
      else if (from) {
        device->CopyDescriptorsSimple(1, {update->cpu + SIZE_T(index) * update->stride}, {from},
                                      D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
      }
    }
  }

  template <class Graphics>
  std::shared_ptr<Mirror> Acquire(ID3D12Device* device, ID3D12DescriptorHeap* original,
                                  const Graphics& graphics, const std::shared_ptr<internal::Run>& run, REFGUID key) {
    if (!available || !run || !run->plan.bias || !graphics.signature) return {};
    const auto bias = run->plan.bias;
    Ranges ranges;
    UINT bytes = sizeof(ranges);
    if (FAILED(graphics.signature->GetPrivateData(Ranges::KEY, &bytes, &ranges)) || bytes != sizeof(ranges)) return {};
    const auto start = original->GetCPUDescriptorHandleForHeapStart().ptr;
    const auto stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
    const auto layout = original->GetDesc();
    std::shared_ptr<Heap> heap;
    std::vector<std::pair<UINT, Description>> initial;
    uint64_t revision;
    std::shared_ptr<Mirror> twin;
    std::unique_lock creation(creation_, std::defer_lock);
    {
      std::unique_lock lock(mutex_);
      if (const auto found = heaps_.find(start); found != heaps_.end()) heap = found->second.lock();
      if (heap) {
        for (const auto& mirror : heap->versions) {
          if (mirror->centi != bias) continue;
          if (mirror->dirty.none()) {
            if (!mirror->Affects(ranges, graphics)) return {};
            mirror->active = run;
            return mirror;
          }
          twin = mirror;
          break;
        }
      }
      // Only the first use of each heap and bias constructs a mirror.
      // Other command lists can keep recording with the game samplers.
      if (!creation.try_lock()) return {};
      if (!heap) {
        lock.unlock();
        heap = std::make_shared<Heap>();
        heap->start = start;
        heap->stride = stride;
        heap->count = layout.NumDescriptors;
        ComPtr<Lease> lease;
        lease.Attach(new Lease(heap));
        if (FAILED(original->SetPrivateDataInterface(key, lease.Get()))) return {};
        lock.lock();
        std::erase_if(heaps_, [](const auto& entry) { return entry.second.expired(); });
        heaps_[start] = heap;
        const SIZE_T size = SIZE_T(layout.NumDescriptors) * stride;
        for (auto at = slots_.lower_bound(start); at != slots_.end() && at->first - start < size;) {
          heap->slots.insert(slots_.extract(at++));
        }
      }
      revision = heap->revision;
      for (const auto& [address, desc] : heap->slots) {
        const UINT index = UINT((address - start) / stride);
        if (!twin || twin->dirty[index]) initial.emplace_back(index, desc);
      }
    }
    if (initial.empty()) return {};
    const bool create = !twin;
    if (create) {
      twin = std::make_shared<Mirror>();
      twin->original = original->GetGPUDescriptorHandleForHeapStart().ptr;
      twin->count = layout.NumDescriptors;
      twin->stride = stride;
      twin->centi = bias;
      device->QueryInterface(IID_PPV_ARGS(&twin->modern));
      if (FAILED(device->CreateDescriptorHeap(&layout, IID_PPV_ARGS(&twin->views)))) return {};
      twin->gpu = twin->views->GetGPUDescriptorHandleForHeapStart().ptr;
      twin->cpu = twin->views->GetCPUDescriptorHandleForHeapStart().ptr;
    }
    Mirror::Slots updated, biased;
    for (const auto& [index, value] : initial) {
      if (value.second && !twin->modern) continue;
      biased[index] = value.Material();
      twin->Write(device, index, value, biased[index]);
      updated.set(index);
    }
    // If the source changed during refresh, its dirty slots stay pending.
    // No queued draw loses its sampler heap on an OFF/ON transition.
    std::lock_guard lock(mutex_);
    if (revision != heap->revision || !run->Active()) return {};
    twin->known |= updated;
    twin->material |= biased;
    twin->dirty.reset();
    if (create) heap->versions.push_back(twin);
    if (!twin->Affects(ranges, graphics)) return {};
    twin->active = run;
    return twin;
  }
};

}  // namespace renodx::addons::dlss5::scene_feed::render::sampler12
