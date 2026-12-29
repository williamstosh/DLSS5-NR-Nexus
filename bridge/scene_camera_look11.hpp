/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d11_1.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <utility>

#if defined(NR_NEXUS_DEV_CONTROL)
#include <memory>
#include <unordered_map>

#include "../temporal/dev_xefg_stage_timing.hpp"
#endif
#include "scene_camera_vs.hpp"

namespace renodx::addons::dlss5::bridge::camera_vs {

// Adapted from LookAtConstants and ReadLooks in MFG Unlocker 1.8.2
// (Michael Robles, MIT). A previous GPU copy can teach the layout but
// never supplies the pose. Capture the actual constants after Unmap.
struct Sample11 {
  Microsoft::WRL::ComPtr<ID3D11Buffer> values;
  uint32_t width = 0, height = 0;
  policy::CameraForm form = policy::CameraForm::eProduct;
  bool columns = false;
  CameraReply11 reply;

  HRESULT Read(ID3D11DeviceContext* context, SceneProjection& result) const noexcept {
    D3D11_MAPPED_SUBRESOURCE mapped{};
    const auto hr = context->Map(values.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
    if (FAILED(hr)) return hr;
    const auto camera = policy::SceneCameraAt(static_cast<const float*>(mapped.pData), policy::CameraFloats(form), 0,
                                              columns, width, height, form);
    context->Unmap(values.Get(), 0);
    reply.Report(camera.found && !camera.turnOnly);
    if (!camera.found || camera.turnOnly) return S_FALSE;
    std::copy_n(camera.viewProjection, result.world_to_clip.size(), result.world_to_clip.begin());
    return S_OK;
  }
};

class Looks11 {
  template <typename T>
  using ComPtr = Microsoft::WRL::ComPtr<T>;

  struct Look {
    ComPtr<ID3D11Buffer> staging;
    uint32_t bytes = 0;
    Tally::Run run, current;
  };

  std::array<Look, kSlots> looks_;
  uint32_t captured_ = 0, pending_ = 0, age_ = 0;
  uint32_t width_ = 0, height_ = 0;
  Observer::Layout known_;
  ComPtr<ID3D11Buffer> constants_, saved_;
  uint32_t floats_ = 0, saved_floats_ = 0;
  bool drawn_ = false;
  CameraOwners11 schedule_;
  CameraReply11 reply_;
  Observer::Source source_;
  Observer::Layout submitted_;
  uint32_t submitted_floats_ = 0;
  uint32_t epoch_ = 0;
  bool sealed_ = true, searched_ = false, waiting_ = false;

#if defined(NR_NEXUS_DEV_CONTROL)
  struct Window {
    std::unordered_map<uint64_t, bool> resources;
    uint32_t frames = 0, mapped = 0, copies = 0, skipped = 0, recoveries = 0;
    uint64_t bytes = 0;

    void Note(const Tally::Run& run) noexcept {
      try {
        auto& seen = resources[run.resource];
        if (run.mapped && !seen) {
          ++mapped;
          seen = true;
        }
      } catch (const std::bad_alloc&) {
        // The optional trace cannot gate a native copy.
      }
    }
  };
  std::unique_ptr<Window> window_;

  void Trace(bool alone) noexcept {
    namespace timing = temporal_backend::xefg_stage_timing;
    if (!timing::Enabled()) {
      window_.reset();
      return;
    }
    if (!window_) {
      try {
        window_ = std::make_unique<Window>();
      } catch (const std::bad_alloc&) {
        // Both the window and the map's initial buckets can allocate.
      }
      return;
    }
    auto& w = *window_;
    const auto& owners = schedule_.owners;
    if (alone && !owners.Alone()) ++w.recoveries;
    if (++w.frames < 61 && alone == owners.Alone()) return;
    TraceLoggingWrite(timing::Provider(), "SceneCameraOwners11", TraceLoggingLevel(5),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(this), "Observer"),
        TraceLoggingUInt32(w.frames, "WindowFrames"), TraceLoggingUInt32(static_cast<uint32_t>(w.resources.size()), "Resources"),
        TraceLoggingUInt32(w.mapped, "MappedResources"), TraceLoggingUInt32(w.copies, "GpuCopies"),
        TraceLoggingUInt64(w.bytes, "GpuBytes"), TraceLoggingUInt32(w.skipped, "Skipped"),
        TraceLoggingUInt32(schedule_.bytes, "KnownBytes"), TraceLoggingUInt32(owners.Count(), "Owners"),
        TraceLoggingBool(owners.Alone(), "Alone"), TraceLoggingUInt32(schedule_.misses, "Misses"),
        TraceLoggingBool(schedule_.turn != 0, "Turns"), TraceLoggingUInt32(w.recoveries, "Recoveries"));
    w.resources.clear();
    w.frames = w.mapped = w.copies = w.skipped = w.recoveries = 0;
    w.bytes = 0;
  }
#endif

  // Several clear-time snapshots can precede Present. Settle only the
  // final selection, once the prior pose has had its normal chance to map.
  void Advance(const Observer& observer) noexcept {
#if defined(NR_NEXUS_DEV_CONTROL)
    const bool alone = schedule_.owners.Alone();
#endif
    if (searched_) {
      if (waiting_) {
        const auto found = reply_.Apply(schedule_, source_);
        if (found.has_value()) {
          const Tally::Run run{.bytes = source_.bytes, .bound = submitted_floats_};
          if (*found) {
            observer.Located(submitted_, run, true);
          } else {
            // This frame had no usable pose. Reopen layout discovery
            // without declaring a missing camera to be a contradiction.
            known_ = {};
            if (auto* item = observer.Position(submitted_.slot, run)) {
              item->retry = true;
            }
          }
        }
      } else {
        schedule_.Frame(source_);
      }
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    Trace(alone);
#endif
    sealed_ = searched_ = waiting_ = false;
    source_ = {};
  }

  // A VS can stay bound across Present and across a period without
  // demand. Snapshot bindings once, then follow descriptor updates.
  static void ReadBindings(ID3D11DeviceContext* context, Observer& buffers) noexcept {
    ID3D11Buffer* bound[kSlots]{};
    UINT first[kSlots]{}, count[kSlots]{};
    ComPtr<ID3D11DeviceContext1> ranged;
    if (SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&ranged)))) {
      ranged->VSGetConstantBuffers1(0, kSlots, bound, first, count);
    } else {
      context->VSGetConstantBuffers(0, kSlots, bound);
    }
    api::buffer_range ranges[kSlots]{};
    for (UINT i = 0; i < kSlots; ++i) {
      ComPtr<ID3D11Buffer> buffer;
      buffer.Attach(bound[i]);
      if (!buffer) continue;
      const api::resource cb{reinterpret_cast<uintptr_t>(buffer.Get())};
      if (!buffers.Known(cb)) {
        D3D11_BUFFER_DESC desc{};
        buffer->GetDesc(&desc);
        buffers.Init(cb, {desc.ByteWidth, api::memory_heap::gpu_only, api::resource_usage::constant_buffer}, nullptr);
      }
      ranges[i] = {cb, uint64_t{first[i]} * 16, ranged ? uint64_t{count[i]} * 16 : UINT64_MAX};
    }
    buffers.Bind({.binding = 0, .count = kSlots, .type = api::descriptor_type::constant_buffer, .descriptors = ranges});
  }

  void Learn(ID3D11DeviceContext* context, const Observer& observer) noexcept {
    if (!pending_ || ++age_ < 2) return;
    // Same asynchronous window as ReadLooks. Retain one pending batch
    // without copying the other draws again while the GPU is busy.
    Tally view{.width = width_, .height = height_};
    uint32_t late = 0;
    const auto matched = observer.Pick(view, [&](uint32_t index, const auto& accept) {
      const auto mask = 1u << index;
      if (!(pending_ & mask) || (late & mask)) return false;
      auto& look = looks_[index];
      D3D11_MAPPED_SUBRESOURCE mapped{};
      const auto hr = context->Map(look.staging.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
      if (FAILED(hr)) {
        if (hr == DXGI_ERROR_WAS_STILL_DRAWING) late |= mask;
        return false;
      }
      auto run = look.run;
      run.first = 0;
      run.count = look.bytes / 4;
      const bool found = accept(run, static_cast<const float*>(mapped.pData));
      context->Unmap(look.staging.Get(), 0);
      return found;
    });
    if (matched) {
      known_ = observer.Learned();
      // A completed layout search ends sparse probing. Only a fresh
      // pose from this draw can teach the buffer's identity.
      schedule_.turn = 0;
    }
    pending_ = matched || age_ >= 12 ? 0 : late;
  }

  bool Prepare(ID3D11DeviceContext* context, UINT count) noexcept {
    if (constants_ && floats_ == count) return true;
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    const D3D11_BUFFER_DESC desc{.ByteWidth = count * 4, .Usage = D3D11_USAGE_STAGING, .CPUAccessFlags = D3D11_CPU_ACCESS_READ};
    if (FAILED(device->CreateBuffer(&desc, nullptr, &constants_))) return false;
    floats_ = count;
    return true;
  }

  void Record(ID3D11DeviceContext* context, const Observer& observer, uint32_t index, Tally::Run run) noexcept {
    if (pending_ || (known_.slot != kSlots && known_.slot != index)) return;
    // As in ReadSceneCamera's lookedFrame, count an actual search even
    // when a later split or discard prevents Finish. A sparse turn can
    // legitimately skip every buffer, but still has to advance.
    searched_ = true;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (window_) window_->Note(run);
#endif
    if (!schedule_.Wants(run)) {
#if defined(NR_NEXUS_DEV_CONTROL)
      if (window_) ++window_->skipped;
#endif
      return;
    }
    auto& look = looks_[index];
    // Match the CPU observer's longest run. A first object may use the
    // scene slot before a later discard supplies the main camera.
    if (captured_ & (1u << index)) {
      const auto same = [&](const Tally::Run& other) {
        return other.resource == run.resource && other.written == run.written && other.first == run.first
            && other.count == run.count;
      };
      if (same(look.run)) {
        ++look.run.draws;
        return;
      }
      if (same(look.current)) run.draws += look.current.draws;
      look.current = run;
      if (run.draws <= look.run.draws) return;
    } else {
      look.current = {};
    }
    ComPtr<ID3D11Buffer> source;
    context->VSGetConstantBuffers(index, 1, &source);
    if (!source || reinterpret_cast<uintptr_t>(source.Get()) != run.resource) return;
    D3D11_BUFFER_DESC desc{};
    source->GetDesc(&desc);
    if (run.first > desc.ByteWidth / 4 || run.count > desc.ByteWidth / 4 - run.first) return;

    uint32_t first = run.first;
    uint32_t count = (std::min)(run.count, ::scene_feed::ConstantCopies::kMostFloats);
    ID3D11Buffer* target = nullptr;
    auto layout = known_;
    if (layout.bytes && (layout.bytes != run.bytes || layout.bound != run.bound)) layout = {};
    if (layout.slot == kSlots) {
      const auto hint = observer.Preferred(index, run, true);
      if (hint.slot == index && hint.offset + policy::CameraFloats(hint.form) <= count
          && Prepare(context, policy::CameraFloats(hint.form))) {
        layout = hint;
      }
    }
    if (layout.slot == index) {
      const auto needed = policy::CameraFloats(layout.form);
      if (layout.offset > count || needed > count - layout.offset || !Prepare(context, needed)) return;
      first += layout.offset;
      count = needed;
      target = constants_.Get();
    } else {
      if (!look.staging || look.bytes != count * 4) {
        ComPtr<ID3D11Device> device;
        context->GetDevice(&device);
        const D3D11_BUFFER_DESC copy{.ByteWidth = count * 4, .Usage = D3D11_USAGE_STAGING, .CPUAccessFlags = D3D11_CPU_ACCESS_READ};
        ComPtr<ID3D11Buffer> staging;
        if (FAILED(device->CreateBuffer(&copy, nullptr, &staging))) return;
        look.staging = std::move(staging);
        look.bytes = copy.ByteWidth;
      }
      target = look.staging.Get();
    }
    known_ = layout;
    drawn_ = known_.slot == index;
    look.run = run;
    ComPtr<ID3D11Predicate> predicate;
    BOOL expected = FALSE;
    context->GetPredication(&predicate, &expected);
    if (predicate) context->SetPredication(nullptr, FALSE);
    if (count * 4 == desc.ByteWidth) {
      context->CopyResource(target, source.Get());
    } else {
      const D3D11_BOX range{first * 4, 0, 0, (first + count) * 4, 1, 1};
      context->CopySubresourceRegion(target, 0, 0, 0, 0, source.Get(), 0, &range);
    }
    if (predicate) context->SetPredication(predicate.Get(), expected);
    captured_ |= 1u << index;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (window_) {
      ++window_->copies;
      window_->bytes += count * sizeof(float);
    }
#endif
  }

 public:
  void Abandon() noexcept {
    for (auto& look : looks_) look.staging.Detach();
    constants_.Detach();
    saved_.Detach();
  }

  void Relearn() noexcept { known_ = {}; }

  void Seal() noexcept { sealed_ = true; }

  void Begin() noexcept {
    drawn_ = false;
    captured_ = 0;
  }

  void Draw(ID3D11DeviceContext* context, Observer& observer, Tally& tally,
            uint32_t width, uint32_t height) noexcept {
    if (epoch_ != observer.Epoch()) {
      epoch_ = observer.Epoch();
      known_ = {};
      pending_ = 0;
      schedule_ = {};
      searched_ = false;
      Begin();
    }
    if (sealed_) Advance(observer);
    if (observer.NeedBindings()) ReadBindings(context, observer);
    if (!tally.width) {
      Learn(context, observer);
      Begin();
    }
    observer.Draw(tally, width, height, [&](uint32_t slot, const Tally::Run& run) {
      Record(context, observer, slot, run);
    });
  }

  // An early temporal reader may have sampled the pose before the
  // depth was cleared. Retain its buffer across draws of the next segment.
  void Preserve(const Sample11& sample) noexcept {
    if (!sample.values || sample.values != constants_) return;
    std::swap(saved_, constants_);
    std::swap(saved_floats_, floats_);
  }

  Sample11 Finish(const Observer& observer, uint32_t width, uint32_t height, bool cpu,
                  bool pre_clear = false) noexcept {
    if (sealed_) return {};
    waiting_ = false;
    source_ = {};
    if (cpu) {
      searched_ = true;
      source_ = observer.Selected();
      known_ = observer.Learned();
      pending_ = 0;
      return {};
    }
    if (drawn_ && known_.slot < kSlots) {
      const auto& run = looks_[known_.slot].run;
      source_ = {static_cast<uintptr_t>(run.resource), run.bytes};
      submitted_ = known_;
      submitted_floats_ = run.bound;
      waiting_ = true;
      reply_.Issue();
      Sample11 sample{constants_, width, height, known_.form, known_.columns, reply_};
      if (pre_clear) Preserve(sample);
      return sample;
    }
    if (!pending_ && captured_) {
      pending_ = captured_;
      age_ = 0;
      width_ = width;
      height_ = height;
    }
    known_ = {};
    return {};
  }

#if defined(NR_NEXUS_DEV_CONTROL)
  void Describe(Tally::Evidence& evidence) const noexcept {
    evidence.gpu_slots = captured_;
    evidence.pending_slots = pending_;
    if (drawn_ && !evidence.selected) {
      evidence.slot = known_.slot;
      evidence.offset = known_.offset;
    }
  }
#endif
};

}  // namespace renodx::addons::dlss5::bridge::camera_vs
