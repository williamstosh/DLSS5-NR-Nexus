/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <nvsdk_ngx_defs_dlssg.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <optional>
#include <span>
#include <utility>

#include "../arg_plausibility.hpp"
#include "fg_ui_composition_dx12.hpp"
#include "xefg_streamline_color_tags.hpp"

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::streamline {

// The native evaluator owns the number and timing of the phases. A request
// and its command list live only for the duration of the matching callback.
struct PhaseRequest {
  ID3D12GraphicsCommandList* list = nullptr;
  ID3D12Resource* base = nullptr;
  ID3D12Resource* output = nullptr;
  uint32_t count = 0;
  uint32_t index = 0;
  bool reset = false;
};

struct PhaseOutput {
  // Null declines interpolation. Returning the requested output itself means
  // the model recorded it on the supplied list and restored its UAV state.
  ID3D12Resource* image = nullptr;
  D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
  std::optional<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> footprint{};
};

struct PhaseSource {
  void* context = nullptr;
  PhaseOutput (*acquire)(void*, const PhaseRequest&) noexcept = nullptr;
};

// The producer orders these textures before SL's work and keeps them alive
// through the GPU read, independently of the CPU return from Present.
struct ProviderBatch {
  uint64_t sequence = 0;
  uint32_t interpolations = 0;
  std::array<ID3D12Resource*, 5> images{};
  D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COPY_SOURCE;
  bool reset = false;
  // When supplied, images are already packed CUDA output buffers. The
  // footprint metadata stays live through End; GPU reads retire separately.
  std::span<const D3D12_PLACED_SUBRESOURCE_FOOTPRINT> footprints{};
  PhaseSource phases{};
#if defined(NR_NEXUS_DEV_CONTROL)
  uint64_t epoch = 0;
#endif
};

struct ProviderReceipt {
  uint64_t sequence = 0;
  uint64_t backbuffer_frame_id = 0;
  uint32_t evaluations = 0;
  uint32_t recorded_mask = 0;
  uint32_t base_copies = 0;
  uint32_t disabled = 0;
  uint32_t rejected = 0;
  bool feature_bound = false;
  bool incomplete = false;
  bool callbacks_retired = false;
  uint32_t requested_phases = 0;
  bool rate_changed = false;
  bool packed_output = false;
#if defined(NR_NEXUS_DEV_CONTROL)
  const char* disabled_by = "";
  const char* rejected_by = "";
  uint64_t epoch = 0, binding_generation = 0;
  uint32_t received_mask = 0;
  bool callback_timeout = false;
  struct ColorShape {
    uint64_t width = 0;
    uint32_t height = 0, format = 0, mip_levels = 0, layers = 0, samples = 0;
    uint32_t x = 0, y = 0, rect_width = 0, rect_height = 0;
  };
  std::array<ColorShape, 3> shapes{};
#endif
};

class Provider {
 public:
  Provider() = default;
  Provider(const Provider&) = delete;
  Provider& operator=(const Provider&) = delete;
  ~Provider() { Close(); }

#if defined(NR_NEXUS_DEV_CONTROL)
  struct LateCallback {
    int64_t qpc = 0;
    uint64_t generation = 0, last_epoch = 0, last_sequence = 0;
    DWORD tid = 0;
    bool quarantined = false;
  };

  std::optional<LateCallback> TakeLateCallback() noexcept {
    if (!late_pending_.load(std::memory_order_acquire)) return std::nullopt;
    std::lock_guard lock(binding_.mutex);
    if (!late_pending_.exchange(false, std::memory_order_relaxed)) return std::nullopt;
    return late_;
  }

  bool (*capturing)() noexcept = nullptr;
  void (*phase_probe)(uint64_t, uint64_t, uint32_t, uint32_t, ID3D12GraphicsCommandList*,
                      ID3D12Resource*, ID3D12Resource*) noexcept = nullptr;
#endif

  // Set once before publishing the host. An isolated executable with a
  // single NGX entry point uses the default slot throughout its lifetime.
  void BindCoreSlot(int slot) noexcept {
    if (slot >= 0 && core_slot_ < 0) core_slot_ = slot;
  }

  static bool Recording(int slot, ID3D12GraphicsCommandList* list) noexcept {
    return recording_ != nullptr && recording_->core_slot_ == slot && recording_->SameDevice(list);
  }

  bool Initialize(ID3D12Device* device, const void* (*identify)(IUnknown*) noexcept = nullptr,
                  bool native_inference = false) {
    if (device == nullptr || device_ != nullptr) return false;
    native_inference_ = native_inference;
    if (native_inference_) {
      device_ = device;
      identify_ = identify;
      return true;
    }
    // A default-heap OutputDisableInterpolation is written on the supplied
    // list. Keep both possible values immutable even with several frames in flight.
    constexpr std::array<uint32_t, 2> flags{0, 1};
    constexpr D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_UPLOAD};
    constexpr D3D12_RESOURCE_DESC description{
        .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
        .Width = sizeof(flags),
        .Height = 1,
        .DepthOrArraySize = 1,
        .MipLevels = 1,
        .SampleDesc = {1, 0},
        .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    Microsoft::WRL::ComPtr<ID3D12Resource> upload;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&upload)))) return false;
    void* bytes = nullptr;
    constexpr D3D12_RANGE no_read{};
    if (FAILED(upload->Map(0, &no_read, &bytes))) return false;
    std::memcpy(bytes, flags.data(), sizeof(flags));
    upload->Unmap(0, nullptr);
    disable_flags_ = std::move(upload);
    device_ = device;
    identify_ = identify;
    return true;
  }

  bool NativeInference() const noexcept { return native_inference_; }

  // Only the Nexus host's Present thread can acquire a feature. Streamline
  // can record the corresponding Evaluate on its own DLSS-G worker thread.
  bool Begin(const ProviderBatch& batch) noexcept {
    if (device_ == nullptr || recording_ != nullptr || batch.sequence == 0
        || batch.interpolations > batch.images.size()
        || (batch.phases.acquire && (native_inference_ || !batch.footprints.empty()))
        || (!batch.footprints.empty() && (native_inference_ || batch.footprints.size() != batch.interpolations))) return false;
    if (!batch.reset && !native_inference_ && !batch.phases.acquire) {
      for (uint32_t i = 0; i < batch.interpolations; ++i) {
        if (!SameDevice(batch.images[i])) return false;
      }
    }
    std::lock_guard lock(binding_.mutex);
    if (batch_.sequence != 0 || (binding_.owner == this && binding_.incomplete)) return false;
    batch_ = batch;
    receipt_ = {.sequence = batch.sequence};
    received_mask_ = 0;
    frame_id_.reset();
    recording_ = this;
    return true;
  }

  // SL can return from Present before *any* Evaluate. Its reported frame
  // count includes B even when it has suspended interpolation. It bounds
  // callback retirement, while each Evaluate specifies its own phase.
  ProviderReceipt End(uint32_t presented) noexcept {
    if (recording_ != this) return {};
    std::unique_lock lock(binding_.mutex);
    if (presented == 0 || presented > batch_.images.size() + 1) {
      receipt_.incomplete = true;
    } else {
      const uint32_t expected = presented - 1;
      // A physical count can be smaller than the batch requested by NGX.
      // Once the evaluator gives us its phase count, wait for those distinct
      // callbacks too; the display count alone does not retire their inputs.
      [[maybe_unused]] const bool notified = binding_.changed.wait_for(lock, std::chrono::milliseconds(100), [&] {
        return receipt_.evaluations >= (std::max)(expected, receipt_.requested_phases) || binding_.owner != this;
      });
#if defined(NR_NEXUS_DEV_CONTROL)
      receipt_.callback_timeout = !notified;
#endif
      const auto requested = receipt_.requested_phases;
      receipt_.incomplete = receipt_.evaluations != expected || received_mask_ != ((1u << expected) - 1u)
                            || (expected != 0 && requested != expected);
    }
    // A bounded producer may still be returning its borrowed phase. Do not
    // invalidate the caller's context or reuse a CUDA bank during that call.
    binding_.changed.wait(lock, [this] { return !acquiring_; });
    const auto requested = receipt_.requested_phases;
    receipt_.callbacks_retired = presented != 0 && presented <= batch_.images.size() + 1
        && requested >= presented - 1 && receipt_.rejected == 0
        && receipt_.evaluations == requested && received_mask_ == ((1u << requested) - 1u);
    // BackbufferFrameID is optional and absent on some SL versions. On
    // timeout only a real Release can rule out a stale callback arriving
    // in the middle of the next Present for this handle.
    if (binding_.owner == this) binding_.incomplete = !native_inference_ && receipt_.incomplete && !receipt_.callbacks_retired;
#if defined(NR_NEXUS_DEV_CONTROL)
    receipt_.epoch = batch_.epoch;
    receipt_.received_mask = received_mask_;
    receipt_.binding_generation = binding_.owner == this ? binding_.generation : 0;
#endif
    recording_ = nullptr;
    batch_ = {};
    receipt_.feature_bound = (binding_.owner == this);
    return receipt_;
  }

  // A real NGX Release (not a successful Present or a fence alone) makes
  // it safe to accept callbacks for a replacement feature.
  bool BindingRetired() const noexcept {
    std::lock_guard lock(binding_.mutex);
    return binding_.owner != this;
  }

  // The owner drains GPU use of the immutable upload before Close.
  void Close() noexcept {
    if (recording_ == this) {
      End(0);
    }
    {
      std::unique_lock lock(binding_.mutex);
      binding_.changed.wait(lock, [this] { return !acquiring_; });
      if (binding_.owner == this) {
        binding_.owner = nullptr;
        binding_.handle = nullptr;
      }
    }
    disable_flags_.Reset();
    device_.Reset();
    identify_ = nullptr;
    core_slot_ = -1;
  }

  static bool OnCreate(ID3D12GraphicsCommandList* list, NVSDK_NGX_Feature feature,
                       NVSDK_NGX_Result result, const NVSDK_NGX_Handle* handle, int slot = -1) noexcept {
    if (feature != NVSDK_NGX_Feature_FrameGeneration || NVSDK_NGX_FAILED(result)
        || handle == nullptr || !Recording(slot, list)) return false;
    std::unique_lock lock(binding_.mutex);
    if (binding_.owner != nullptr) return binding_.owner == recording_ && binding_.handle == handle;
    binding_.owner = recording_;
    binding_.incomplete = false;
    ++binding_.generation;
    binding_.handle = handle;
    return true;
  }

  static bool OnRelease(const NVSDK_NGX_Handle* handle, int slot = -1) noexcept {
    if (handle == nullptr || handle != binding_.handle.load(std::memory_order_acquire)) return false;
    std::unique_lock lock(binding_.mutex);
    if (binding_.handle != handle || binding_.owner->core_slot_ != slot) return false;
    binding_.owner = nullptr;
    binding_.handle = nullptr;
    binding_.changed.notify_all();
    return true;
  }

  template <typename Evaluate>
  static std::optional<NVSDK_NGX_Result> TryEvaluate(ID3D12GraphicsCommandList* list,
      const NVSDK_NGX_Handle* handle, const NVSDK_NGX_Parameter* parameters, int slot, Evaluate evaluate) noexcept {
    if (handle == nullptr || handle != binding_.handle.load(std::memory_order_acquire)) return std::nullopt;
    std::unique_lock lock(binding_.mutex);
    if (binding_.handle != handle || binding_.owner->core_slot_ != slot) return std::nullopt;
    auto& provider = *binding_.owner;
    const auto generation = binding_.generation;
    if (provider.acquiring_) {
      const auto sequence = provider.batch_.sequence;
      binding_.changed.wait(lock, [&] {
        return binding_.owner != &provider || binding_.handle != handle || !provider.acquiring_;
      });
      if (binding_.owner != &provider || binding_.handle != handle || binding_.generation != generation
          || provider.batch_.sequence != sequence) {
        return NVSDK_NGX_Result_FAIL_InvalidParameter;
      }
    }
    // A native model never substitutes images or edits the game's parameters.
    // Do not hold the binding lock while entering NGX: Release and Present can
    // execute on other threads. A late result belongs only to its original batch.
    std::optional<NVSDK_NGX_Result> native;
    if (provider.native_inference_) {
      if (!provider.SameDevice(list)) return NVSDK_NGX_Result_FAIL_InvalidParameter;
      const auto sequence = provider.batch_.sequence;
      lock.unlock();
      native = evaluate();
      lock.lock();
      if (binding_.handle != handle || binding_.owner != &provider || binding_.generation != generation || sequence == 0
          || provider.batch_.sequence != sequence) return native;
    }
    if (provider.batch_.sequence == 0) {
#if defined(NR_NEXUS_DEV_CONTROL)
      // A late Evaluate has no active source. Preserve the last closed
      // batch only as context, never as ownership of the new callback.
      if (!provider.late_.qpc) {
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        const bool same_binding = provider.receipt_.binding_generation == generation;
        provider.late_ = {.qpc = now.QuadPart, .generation = generation,
                          .last_epoch = same_binding ? provider.receipt_.epoch : 0,
                          .last_sequence = same_binding ? provider.receipt_.sequence : 0,
                          .tid = GetCurrentThreadId(), .quarantined = binding_.incomplete};
        provider.late_pending_.store(true, std::memory_order_release);
      }
#endif
      return NVSDK_NGX_Result_FAIL_InvalidParameter;
    }
    const auto result = provider.Record(list, parameters, native, &lock);
    lock.unlock();
    binding_.changed.notify_all();
    return native.value_or(result);
  }

  static std::optional<NVSDK_NGX_Result> TryEvaluate(ID3D12GraphicsCommandList* list,
      const NVSDK_NGX_Handle* handle, const NVSDK_NGX_Parameter* parameters, int slot = -1) noexcept {
    return TryEvaluate(list, handle, parameters, slot, [] { return NVSDK_NGX_Result_FAIL_InvalidParameter; });
  }

  // This also runs during NR teardown, when the normal hook validation is
  // suspended. Only inspect a foreign call while a private tag lease exists.
  static std::optional<NVSDK_NGX_Result> Unbound(ID3D12GraphicsCommandList* list,
      const NVSDK_NGX_Parameter* parameters, size_t command_vtable_bytes) noexcept {
    if (parameters && ColorOnlyTags::RejectUnbound([&](auto* motion, auto* depth) {
          if (ClassifyComArgument(list, command_vtable_bytes) == ArgPlausibility::kImplausible) return false;
          // NVSDK_NGX_Parameter has eight Set and eight Get overloads.
          if (ClassifyComArgument(parameters, 16 * sizeof(void*)) == ArgPlausibility::kImplausible) return false;
          return Resource(parameters, NVSDK_NGX_DLSSG_Parameter_MVecs) == motion
              || Resource(parameters, NVSDK_NGX_DLSSG_Parameter_Depth) == depth;
        })) {
      return NVSDK_NGX_Result_FAIL_InvalidParameter;
    }
    return std::nullopt;
  }

 private:
  static ID3D12Resource* Resource(const NVSDK_NGX_Parameter* parameters, const char* key) noexcept {
    ID3D12Resource* texture = nullptr;
    if (NVSDK_NGX_SUCCEED(parameters->Get(key, &texture)) && texture != nullptr) return texture;
    void* pointer = nullptr;
    return NVSDK_NGX_SUCCEED(parameters->Get(key, &pointer)) ? static_cast<ID3D12Resource*>(pointer) : nullptr;
  }

  NVSDK_NGX_Result Record(ID3D12GraphicsCommandList* list, const NVSDK_NGX_Parameter* parameters,
                          std::optional<NVSDK_NGX_Result> native, std::unique_lock<std::mutex>* lock) noexcept {
    auto& receipt = receipt_;
    ++receipt.evaluations;
    const auto reject = [&]([[maybe_unused]] const char* reason) {
#if defined(NR_NEXUS_DEV_CONTROL)
      if (!*receipt.rejected_by) receipt.rejected_by = reason;
#endif
      ++receipt.rejected;
      return NVSDK_NGX_Result_FAIL_InvalidParameter;
    };
    if (parameters == nullptr || !SameDevice(list)) return reject("DeviceOrParameters");
    const auto number = [parameters](const char* key, uint32_t missing = 0) {
      uint32_t value = 0;
      if (NVSDK_NGX_SUCCEED(parameters->Get(key, &value))) return value;
      int signed_value = 0;
      if (NVSDK_NGX_SUCCEED(parameters->Get(key, &signed_value))) return static_cast<uint32_t>(signed_value);
      return missing;
    };

    const auto& batch = batch_;
    const uint32_t count = number(NVSDK_NGX_DLSSG_Parameter_MultiFrameCount, 1);
    const uint32_t index = number(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, (count == 1 ? 1 : 0));
    if (count > batch.images.size() || index == 0 || index > count
        || (receipt.requested_phases != 0 && receipt.requested_phases != count)
        || (received_mask_ & (1u << (index - 1))) != 0) return reject("PhaseIdentity");
    receipt.requested_phases = count;
    receipt.rate_changed = batch.interpolations != 0 && count != batch.interpolations;
    received_mask_ |= 1u << (index - 1);
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto capture = [&] {
      if (capturing && capturing() && phase_probe) {
        auto* base = Resource(parameters, NVSDK_NGX_DLSSG_Parameter_Backbuffer);
        auto* output = Resource(parameters, NVSDK_NGX_DLSSG_Parameter_OutputInterpolated);
        phase_probe(batch.epoch, batch.sequence, count, index, list, SameDevice(base) ? base : nullptr,
                    SameDevice(output) ? output : nullptr);
      }
    };
#endif
    unsigned long long frame_id = 0;
    if (NVSDK_NGX_SUCCEED(parameters->Get(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, &frame_id))) {
      if (frame_id_ && *frame_id_ != frame_id) return reject("FrameIdentity");
      frame_id_ = frame_id;
      receipt.backbuffer_frame_id = frame_id;
    }
    const auto disable_group = [&]([[maybe_unused]] const char* reason) {
#if defined(NR_NEXUS_DEV_CONTROL)
      if (!*receipt.disabled_by) receipt.disabled_by = reason;
#endif
      return true;
    };
    bool disabled = receipt.disabled != 0
                    || (batch.reset && disable_group("SourceReset"))
                    || (batch.interpolations == 0 && disable_group("BaseOnly"))
                    || (number(NVSDK_NGX_DLSSG_Parameter_Reset) != 0 && disable_group("NgxReset"))
                    || (number(NVSDK_NGX_DLSSG_Parameter_NotRenderingGameFrames) != 0 && disable_group("NotRendering"))
                    || (number("DLSSG.EnableInterp", 1) == 0 && disable_group("EnableInterp"));
    if (native) {
      if (NVSDK_NGX_FAILED(*native)) return reject("NativeEvaluate");
      if (disabled) {
        ++receipt.disabled;
      } else {
        receipt.recorded_mask |= 1u << (index - 1);
#if defined(NR_NEXUS_DEV_CONTROL)
        capture();
#endif
      }
      return *native;
    }
    auto* const base = Resource(parameters, NVSDK_NGX_DLSSG_Parameter_Backbuffer);
    auto* const output = Resource(parameters, NVSDK_NGX_DLSSG_Parameter_OutputInterpolated);
    auto* const real = Resource(parameters, NVSDK_NGX_DLSSG_Parameter_OutputReal);
    auto* const disable = Resource(parameters, NVSDK_NGX_DLSSG_Parameter_OutputDisableInterpolation);
    if (base == nullptr || output == nullptr || output == base || output == real) return reject("MissingOrAliasedColor");

    // Nexus owns a full-window swap chain. An unexpected cropped request
    // cannot use full-frame output without modifying the other pixels.
    const auto desc = base->GetDesc();
    const auto family = fg_ui_composition::FormatFamily(desc.Format);
    const auto full_image = [&](ID3D12Resource* texture) {
      const auto other = texture->GetDesc();
      return other.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && other.Width == desc.Width
             && other.Height == desc.Height && other.MipLevels == 1 && other.DepthOrArraySize == 1
             && other.SampleDesc.Count == 1 && fg_ui_composition::FormatFamily(other.Format) == family;
    };
    const auto full_rect = [&](const char* x, const char* y, const char* w, const char* h) {
      const auto width = number(w);
      const auto height = number(h);
      return number(x) == 0 && number(y) == 0
             && ((width == 0 && height == 0) || (width == desc.Width && height == desc.Height));
    };
    const bool copy_real = real != nullptr && real != base;
    if (family == DXGI_FORMAT_UNKNOWN || !full_image(base) || !full_image(output)
        || (copy_real && !full_image(real))
        || !full_rect(NVSDK_NGX_DLSSG_Parameter_InputBackbufferSubrectBaseX,
                     NVSDK_NGX_DLSSG_Parameter_InputBackbufferSubrectBaseY,
                     NVSDK_NGX_DLSSG_Parameter_InputBackbufferSubrectWidth,
                     NVSDK_NGX_DLSSG_Parameter_InputBackbufferSubrectHeight)
        || !full_rect(NVSDK_NGX_DLSSG_Parameter_OutputInterpolatedSubrectBaseX,
                     NVSDK_NGX_DLSSG_Parameter_OutputInterpolatedSubrectBaseY,
                     NVSDK_NGX_DLSSG_Parameter_OutputInterpolatedSubrectWidth,
                     NVSDK_NGX_DLSSG_Parameter_OutputInterpolatedSubrectHeight)
        || (copy_real && !full_rect(NVSDK_NGX_DLSSG_Parameter_OutputRealSubrectBaseX,
                          NVSDK_NGX_DLSSG_Parameter_OutputRealSubrectBaseY,
                          NVSDK_NGX_DLSSG_Parameter_OutputRealSubrectWidth,
                          NVSDK_NGX_DLSSG_Parameter_OutputRealSubrectHeight))) {
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto shape = [&](ID3D12Resource* image, const char* x, const char* y, const char* w, const char* h) {
      if (!image) return ProviderReceipt::ColorShape{};
      const auto size = image->GetDesc();
      return ProviderReceipt::ColorShape{size.Width, size.Height, static_cast<uint32_t>(size.Format),
          size.MipLevels, size.DepthOrArraySize, size.SampleDesc.Count, number(x), number(y), number(w), number(h)};
    };
    if (!receipt.rejected) {
      receipt.shapes = {
          shape(base, NVSDK_NGX_DLSSG_Parameter_InputBackbufferSubrectBaseX,
                NVSDK_NGX_DLSSG_Parameter_InputBackbufferSubrectBaseY, NVSDK_NGX_DLSSG_Parameter_InputBackbufferSubrectWidth,
                NVSDK_NGX_DLSSG_Parameter_InputBackbufferSubrectHeight),
          shape(output, NVSDK_NGX_DLSSG_Parameter_OutputInterpolatedSubrectBaseX,
                NVSDK_NGX_DLSSG_Parameter_OutputInterpolatedSubrectBaseY, NVSDK_NGX_DLSSG_Parameter_OutputInterpolatedSubrectWidth,
                NVSDK_NGX_DLSSG_Parameter_OutputInterpolatedSubrectHeight),
          shape(real, NVSDK_NGX_DLSSG_Parameter_OutputRealSubrectBaseX,
                NVSDK_NGX_DLSSG_Parameter_OutputRealSubrectBaseY, NVSDK_NGX_DLSSG_Parameter_OutputRealSubrectWidth,
                NVSDK_NGX_DLSSG_Parameter_OutputRealSubrectHeight)};
    }
#endif
      return reject("ColorShapeOrRegion");
    }
    if (disable != nullptr) {
      const auto buffer = disable->GetDesc();
      if (buffer.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER || buffer.Width < sizeof(uint32_t)) return reject("DisableBuffer");
      if (!batch.footprints.empty()) {
        for (uint32_t i = 0; i < batch.interpolations; ++i) {
          if (disable == batch.images[i]) return reject("DisableAliasesImage");
        }
      }
    }

    PhaseOutput generated;
    if (batch.phases.acquire) {
      if (!disabled || receipt.evaluations == 1) {
        const auto source = batch.phases;
        const auto generation = binding_.generation;
        acquiring_ = true;
        lock->unlock();
        generated = source.acquire(source.context, {.list = list, .base = base, .output = output,
                                                    .count = count, .index = index, .reset = disabled});
        lock->lock();
        acquiring_ = false;
        if (binding_.owner != this || binding_.generation != generation) return reject("BindingChanged");
      }
      if (!generated.image && !disabled) disabled = disable_group("PhaseUnavailable");
    } else if (receipt.rate_changed) {
      // A new driver override can arrive before its profile is observable.
      // A staged ordinal from a different multiplier is the wrong instant.
      disabled = disable_group("StagedRate");
    } else if (!disabled) {
      generated.image = batch.images[index - 1];
      generated.state = batch.state;
      if (!batch.footprints.empty()) generated.footprint = batch.footprints[index - 1];
    }
    auto* const image = (disabled ? base : generated.image);
    const bool direct = image == output && batch.phases.acquire && !generated.footprint;
    if (!disabled && (image == real || image == base || image == disable
        || (image == output && !direct) || (batch.phases.acquire && !SameDevice(image)))) return reject("GeneratedImageIdentity");
    const auto* packed = (!disabled && generated.footprint ? &*generated.footprint : nullptr);
    const auto valid_generated = [&] {
      if (disabled) return true;
      if (packed == nullptr) return full_image(image);
      const auto buffer = image->GetDesc();
      const auto& layout = packed->Footprint;
      // Only the 32-bit display formats can come straight from VFG. A
      // scRGB output first needs the color conversion on the writer's queue.
      if (buffer.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER || packed->Offset > buffer.Width
          || packed->Offset % D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT != 0
          || layout.Width != desc.Width || layout.Height != desc.Height || layout.Depth != 1
          || (layout.Format != DXGI_FORMAT_R8G8B8A8_UNORM && layout.Format != DXGI_FORMAT_B8G8R8A8_UNORM
              && layout.Format != DXGI_FORMAT_R10G10B10A2_UNORM)
          || fg_ui_composition::FormatFamily(layout.Format) != family) return false;
      const auto row_bytes = desc.Width * 4;
      return layout.RowPitch >= row_bytes && layout.RowPitch % D3D12_TEXTURE_DATA_PITCH_ALIGNMENT == 0
          && uint64_t{layout.RowPitch} * (layout.Height - 1) + row_bytes <= buffer.Width - packed->Offset;
    };
    if (!valid_generated()) return reject("GeneratedImageShape");

    std::array<D3D12_RESOURCE_BARRIER, 4> barriers{};
    UINT used = 0;
    const auto transition = [&](ID3D12Resource* texture, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
      if (before != after) {
        auto& barrier = barriers[used++];
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition = {texture, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
      }
    };
    // SL supplies a non-pixel SRV backbuffer and UAV output textures. Its
    // disable-interpolation buffer is already in COPY_DEST across Evaluate.
    if (copy_real || disabled) {
      transition(base, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
    }
    if (!direct) {
      if (!disabled) transition(image, generated.state, D3D12_RESOURCE_STATE_COPY_SOURCE);
      transition(output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST);
    }
    if (copy_real) {
      transition(real, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST);
    }
    if (used != 0) list->ResourceBarrier(used, barriers.data());
    if (packed != nullptr) {
      receipt.packed_output = true;
      const D3D12_TEXTURE_COPY_LOCATION source{.pResource = image, .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
                                                .PlacedFootprint = *packed};
      const D3D12_TEXTURE_COPY_LOCATION target{.pResource = output, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
                                                .SubresourceIndex = 0};
      list->CopyTextureRegion(&target, 0, 0, 0, &source, nullptr);
    } else if (!direct) {
      list->CopyResource(output, image);
    }
    if (copy_real) {
      list->CopyResource(real, base);
      ++receipt.base_copies;
    }
    if (disable != nullptr) {
      list->CopyBufferRegion(disable, 0, disable_flags_.Get(),
                             (disabled ? sizeof(uint32_t) : 0), sizeof(uint32_t));
    }
    for (UINT i = 0; i < used; ++i) {
      std::swap(barriers[i].Transition.StateBefore, barriers[i].Transition.StateAfter);
    }
    if (used != 0) list->ResourceBarrier(used, barriers.data());
    if (disabled) {
      ++receipt.disabled;
    } else {
      receipt.recorded_mask |= 1u << (index - 1);
#if defined(NR_NEXUS_DEV_CONTROL)
      capture();
#endif
    }
    return NVSDK_NGX_Result_Success;
  }

  bool SameDevice(ID3D12DeviceChild* child) const noexcept {
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    if (child == nullptr || FAILED(child->GetDevice(IID_PPV_ARGS(&device))) || !device) return false;
    if (device.Get() == device_.Get()) return true;
    if (identify_ != nullptr) {
      const auto* identity = identify_(device.Get());
      return identity != nullptr && identity == identify_(device_.Get());
    }
    Microsoft::WRL::ComPtr<IUnknown> actual, expected;
    return SUCCEEDED(device.As(&actual)) && SUCCEEDED(device_.As(&expected)) && actual.Get() == expected.Get();
  }

  // One standalone Streamline session owns the feature. Release can occur
  // outside a Present (e.g. on resize), so its identity outlives the CPU scope.
  struct Binding {
    std::mutex mutex;
    std::condition_variable changed;
    Provider* owner = nullptr;
    uint64_t generation = 0;  // Release/Create can reuse the same NGX handle address.
    bool incomplete = false;
    // An unrelated NGX evaluation need not acquire the ownership lock.
    std::atomic<const NVSDK_NGX_Handle*> handle{nullptr};
  };
  static inline Binding binding_{};
  static inline thread_local Provider* recording_ = nullptr;

  Microsoft::WRL::ComPtr<ID3D12Device> device_;
  Microsoft::WRL::ComPtr<ID3D12Resource> disable_flags_;
  const void* (*identify_)(IUnknown*) noexcept = nullptr;
  bool native_inference_ = false;
  bool acquiring_ = false;
  int core_slot_ = -1;
  ProviderBatch batch_;
  ProviderReceipt receipt_;
#if defined(NR_NEXUS_DEV_CONTROL)
  LateCallback late_;
  std::atomic_bool late_pending_ = false;
#endif
  uint32_t received_mask_ = 0;
  std::optional<uint64_t> frame_id_;
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::streamline
