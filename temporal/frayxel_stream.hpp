/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <utility>

#include "../third_party/temporal/Frayxel/frayxel_rt_d3d12.h"
#include "frayxel_bgra.hpp"
#include "frayxel_configuration.hpp"
#include "frayxel_ui.hpp"
#include "host_gui_hdr_layer.hpp"
#if defined(NR_NEXUS_DEV_CONTROL)
#include <cstring>

#include "dev_xefg_stage_timing.hpp"
#include "frayxel_hdr_roi.hpp"
#endif
#include "xefg_streamline_provider.hpp"

namespace renodx::addons::dlss5::temporal_backend::frayxel {
using Microsoft::WRL::ComPtr;
namespace sl_output = standalone_xefg::streamline;
using NativeInterface = IUnknown* (*)(IUnknown*) noexcept;

// No present or pacing code belongs here. The first real phase request records
// the entire optical-flow batch on SL's ordered list. Later ordinals consume
// those same images; a new multiplier never advances temporal history twice.
class Stream {
 public:
  enum class InputPath : uint32_t { DIRECT, COPY, TYPED_VIEW };

  static bool CompatibleTypedInputView(DXGI_FORMAT format, D3D12_RESOURCE_FLAGS flags) noexcept {
    return !(flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE)
        && (format == DXGI_FORMAT_R8G8B8A8_TYPELESS || format == DXGI_FORMAT_B8G8R8A8_TYPELESS
            || format == DXGI_FORMAT_R10G10B10A2_TYPELESS || format == DXGI_FORMAT_R16G16B16A16_TYPELESS);
  }

  Stream() = default;
  Stream(const Stream&) = delete;
  Stream& operator=(const Stream&) = delete;
  ~Stream() {
#if defined(NR_NEXUS_DEV_CONTROL)
    if (hdr_roi_owner_) { roi::UnregisterOwner(reinterpret_cast<uintptr_t>(this)); }
#endif
    if (!Drain() && device_ && SUCCEEDED(device_->GetDeviceRemovedReason())) {
      // Device work without a completion token still owns the descriptor
      // heaps, SDK module and images; releasing them here would race the GPU.
      for (auto& slot : slots_) slot.Detach();
      bgra_.Detach();
      ui_composer_.Detach();
      lane_.Detach();
      work_fence_.Detach();
      owner_.Detach();
      device_.Detach();
      return;
    }
    if (handle_) api_.destroy(handle_);
    if (module_) FreeLibrary(module_);
  }

  bool Initialize(ID3D12CommandQueue* queue, const std::filesystem::path& dll, int quality,
                  NativeInterface native = nullptr) noexcept {
    if (!queue || !dll.is_absolute() || quality < 0 || quality > 2 || module_) return false;
    native_ = native;
    owner_ = Native(queue);
    ComPtr<ID3D12Device> exposed;
    if (!owner_ || FAILED(owner_->GetDevice(IID_PPV_ARGS(&exposed)))) return false;
    device_ = Native(exposed.Get());
    if (!device_) return false;
    quality_ = quality;
    module_ = LoadLibraryExW(dll.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module_) return false;
    const auto get = reinterpret_cast<FxRtGetApi12Fn>(GetProcAddress(module_, "fxGetRealtimeApiD3D12"));
    phases_ = reinterpret_cast<FxRtRecordPhases12Fn>(GetProcAddress(module_, "fxRecordPhasesD3D12"));
    const auto get_version = reinterpret_cast<FxGetVersionFn>(GetProcAddress(module_, "fxGetVersion"));
    if (get_version) {
      sdk_version_ = get_version();
    }
    api_.structSize = sizeof(api_);
    FxRtCaps caps{sizeof(caps)};
    if (!get || get(FXRT_ABI_V2, &api_) != FXRT_OK || api_.abiVersion != FXRT_ABI_V2
        || api_.getCaps(owner_.Get(), &caps) != FXRT_OK || !(caps.flags & FXRT_CAP_FLOW)) return false;
    sdk_caps_ = caps.flags;
    if (caps.flags & FXRT_CAP_TYPED_VIEWS) {
      views_ = reinterpret_cast<FxRtRecordViews12Fn>(GetProcAddress(module_, "fxRecordViewsD3D12"));
    }
    // The 0.8.3 Nexus extension used bit 12 before upstream assigned it to Vulkan BGRA output.
    const uint32_t hud_cap = (sdk_version_ == 0x00080003u ? 4096u : FXRT_CAP_NEXUS_HUD_PROTECTION);
    if (caps.flags & hud_cap) {
      set_hud_protection_ = reinterpret_cast<FxRtSetNexusHudProtection12Fn>(GetProcAddress(module_, "fxSetNexusHudProtectionD3D12"));
    }
    capacity_ = std::min<uint32_t>(FX_MAX_OUTPUTS, caps.maxFlowMultiplier ? caps.maxFlowMultiplier - 1 : 0);
    return capacity_ && SUCCEEDED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&work_fence_)));
  }

#if defined(NR_NEXUS_DEV_CONTROL)
  void RegisterStandaloneHdrRoiOwner() noexcept {
    if (!hdr_roi_owner_) { hdr_roi_owner_ = roi::RegisterOwner(reinterpret_cast<uintptr_t>(this)); }
  }
#endif
  uint32_t Capacity() const noexcept { return capacity_; }
  uint32_t SdkVersion() const noexcept { return sdk_version_; }
  uint32_t SdkCaps() const noexcept { return sdk_caps_; }
  bool SupportsTypedViews() const noexcept { return views_ != nullptr; }
  bool SupportsAdditionalHudProtection() const noexcept { return set_hud_protection_ != nullptr; }
  bool AdditionalHudProtectionActive() const noexcept { return additional_hud_applied_; }
  InputPath LastInputPath() const noexcept { return input_path_; }
  uint64_t ImageBytes() const noexcept { return handle_ ? api_.imageBytes(handle_) : 0; }
  bool Recorded() const noexcept { return active_ && active_->recorded; }
  bool ValidGroup() const noexcept {
    return active_ && active_->count && active_->recorded && active_->valid == ((1u << active_->count) - 1);
  }
  void Invalidate() noexcept { previous_epoch_ = previous_real_ordinal_ = previous_id_ = 0; }
  bool Begin(uint64_t epoch, uint64_t seq, uint64_t time_ns, DXGI_COLOR_SPACE_TYPE space,
             bool reset, bool nonblocking = false, uint64_t real_ordinal = 0,
             bool additional_hud_protection = DEFAULT_HUD_PROTECTION) noexcept {
    if (!capacity_ || active_ || !seq || !epoch || !Collect()) return false;
    const auto free = [&]() -> Slot* {
      for (uint32_t i = 0; i < slots_.size(); ++i) {
        auto& s = slots_[(next_ + i) % slots_.size()];
        if (!s.reader && !s.recorded) return &s;
      }
      return nullptr;
    };
    auto* slot = free();
    if (!slot && !nonblocking) {
      const auto& oldest = slots_[next_];
      if (!Wait(oldest.reader.Get(), oldest.value) || !Collect()) return false;
      slot = free();
    }
    if (!slot) return false;
    active_ = slot;
    additional_hud_requested_ = additional_hud_protection;
    next_ = (static_cast<uint32_t>(slot - slots_.data()) + 1) % slots_.size();
    slot->count = slot->valid = 0;
    slot->attempted = false;
    slot->ui_target_encoding = 0;
    slot->ui_scene.Reset();
    slot->ui_layer.Reset();
    input_path_ = InputPath::DIRECT;
    epoch_ = epoch;
    seq_ = seq;
    real_ordinal_ = real_ordinal ? real_ordinal : seq;
    const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                         std::chrono::steady_clock::now().time_since_epoch())
                         .count();
    timestamp_ = time_ns ? time_ns : static_cast<uint64_t>(now);
    space_ = space;
    reset_ = reset || epoch != previous_epoch_ || real_ordinal_ != previous_real_ordinal_ + 1 || !previous_id_;
    return true;
  }

  // The complete B remains Streamline's actual backbuffer. A source-matched
  // independent UI layer lets this producer interpolate the clean scene and
  // compose the real current UI after each generated phase.
  bool SetUiLayer(ID3D12Resource* complete, ID3D12Resource* scene, ID3D12Resource* layer,
                  D3D12_RESOURCE_STATES state, bool premultiplied) noexcept {
    if (!active_ || active_->attempted) return false;
    complete = Native(complete);
    scene = Native(scene);
    layer = Native(layer);
    if (!complete || !scene || !layer || complete == scene || scene == layer || complete == layer) return false;
    const auto base = complete->GetDesc(), clean = scene->GetDesc(), ui = layer->GetDesc();
    const auto full = [&base](const D3D12_RESOURCE_DESC& desc) {
      return desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.Width == base.Width && desc.Height == base.Height
             && desc.DepthOrArraySize == 1 && desc.MipLevels == 1 && desc.SampleDesc.Count == 1;
    };
    const auto ui_format = Typed(ui.Format);
    if (!full(clean) || !full(ui) || Typed(base.Format) != Typed(clean.Format)
        || (ui.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE)
        || (ui_format != DXGI_FORMAT_R16G16B16A16_FLOAT && ui_format != DXGI_FORMAT_R8G8B8A8_UNORM
            && ui_format != DXGI_FORMAT_B8G8R8A8_UNORM && ui_format != DXGI_FORMAT_R10G10B10A2_UNORM)) return false;
    uint32_t encoding = 0;
    if (ui_format == DXGI_FORMAT_R16G16B16A16_FLOAT && IsLinearHdrHostGui(layer)) {
      if (!premultiplied) return false;
      if (space_ == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 && Typed(clean.Format) == DXGI_FORMAT_R10G10B10A2_UNORM) {
        encoding = 1;
      } else if (space_ == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 && Typed(clean.Format) == DXGI_FORMAT_R16G16B16A16_FLOAT) {
        encoding = 2;
      } else {
        return false;
      }
    }
    active_->ui_target_encoding = encoding;
    active_->ui_scene = scene;
    active_->ui_layer = layer;
    active_->ui_state = state;
    active_->ui_premultiplied = premultiplied;
    return true;
  }

  sl_output::PhaseOutput Acquire(const sl_output::PhaseRequest& request) noexcept {
    if (!active_ || !request.list || !request.base || !request.output || !request.index
        || request.index > request.count || request.count > capacity_) return {};
    auto* list = Native(request.list);
    auto* base = Native(request.base);
    if (!list || !base) return {};
    if (!active_->attempted) {
      reset_ |= request.reset || (previous_id_ && previous_ui_domain_ != active_->UiDomain());
      if (active_->ui_scene) {
        base = active_->ui_scene.Get();
      }
      const auto desc = base->GetDesc();
      if (!Configure(list->GetType(), space_)) return {};
      constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      if (active_->ui_scene) {
        Barrier(list, base, active_->ui_state, read);
      }
      const bool recorded = Record(list, base, desc, request.reset ? 0 : request.count);
      if (active_->ui_scene) {
        Barrier(list, base, read, active_->ui_state);
      }
      if (!recorded) return {};
    }
    const auto bit = 1u << (request.index - 1);
    if (request.reset || request.count != active_->count || !(active_->valid & bit)) return {};
    auto& image = active_->images[request.index - 1];
    if (active_->bgra) {
      // BGRA textures do not have portable typed UAV stores. Write pixels
      // in display byte order, then let the provider copy the padded rows.
      return bgra_.Pack(device_.Get(), list, *active_, request.index - 1, image.Get(), active_->ui_layer.Get(),
                        active_->ui_layer ? Typed(active_->ui_layer->GetDesc().Format) : DXGI_FORMAT_R16G16B16A16_FLOAT,
                        active_->ui_state, active_->ui_premultiplied);
    }
    if (active_->ui_layer) {
      auto* output = Native(request.output);
      if (!output || !ui_composer_.Compose(device_.Get(), list, active_->ui_descriptors, request.index - 1,
                                          image.Get(), active_->ui_layer.Get(), Typed(active_->ui_layer->GetDesc().Format),
                                          active_->ui_state, active_->ui_premultiplied, active_->ui_target_encoding,
                                          output, Typed(output->GetDesc().Format))) return {};
      return {.image = request.output, .state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
    }
    return {.image = image.Get(), .state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
  }

  // If native Dynamic selects only a real frame it may issue no Evaluate at
  // all. In that case record a zero-output history update for this same B,
  // ordered between the prior SL read and the next app present using fences.
  bool TrackBase(ID3D12Resource* image, D3D12_RESOURCE_STATES state) noexcept {
    if (!active_ || active_->attempted || !image) return false;
    image = Native(image);
    if (!image || !Configure(handle_ ? kind_ : owner_->GetDesc().Type, space_)) return false;
    auto& s = *active_;
    if (s.allocator && s.allocator_type != kind_) {
      s.commands.Reset();
      s.allocator.Reset();
    }
    if (!s.allocator) {
      if (FAILED(device_->CreateCommandAllocator(kind_, IID_PPV_ARGS(&s.allocator)))
          || FAILED(device_->CreateCommandList(0, kind_, s.allocator.Get(), nullptr, IID_PPV_ARGS(&s.commands)))
          || FAILED(s.commands->Close())) return false;
      s.allocator_type = kind_;
    }
    if (FAILED(s.allocator->Reset()) || FAILED(s.commands->Reset(s.allocator.Get(), nullptr))) return false;
    const bool separate = lane_.Get() != owner_.Get();
    // Cross-queue handoff of render-target/present states is only valid on
    // the direct queue. Stage the ordered copy there when its state is not
    // legal on a compute list.
    const bool needs_direct_copy = separate && state != D3D12_RESOURCE_STATE_COMMON
                                   && state != D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    auto* input = image;
    constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    if (needs_direct_copy) {
      if (!StageOnOwner(s, image, state, &input)) {
        s.commands->Close();
        return false;
      }
    } else {
      Barrier(s.commands.Get(), image, state, read);
    }
    uint64_t owner_copy_value = 0;
    const auto cancel = [&]() noexcept {
      CancelUnsubmitted();
      if (needs_direct_copy) {
        // StageOnOwner has already submitted the copy, even if the SDK list
        // was rejected. Its own queue tail, not the preceding SL input fence,
        // protects the source, the copy and its direct allocator.
        if (!owner_copy_value) {
          if (FAILED(owner_->Signal(work_fence_.Get(), ++work_value_))) {
            unsealed_ = true;
            return false;
          }
          owner_copy_value = work_value_;
        }
        s.reader = work_fence_;
        s.value = owner_copy_value;
        // This copy alone did not run the SDK. Keep the last SDK reader
        // unchanged so a later history update still waits for that work.
        active_ = nullptr;
        Invalidate();
      }
      return false;
    };
    reset_ |= previous_id_ && previous_ui_domain_ != s.UiDomain();
    const bool staged = Record(s.commands.Get(), input, input->GetDesc(), 0);
    if (!needs_direct_copy) Barrier(s.commands.Get(), image, read, state);
    if (FAILED(s.commands->Close()) || !staged) return cancel();
    if (separate) {
      if (FAILED(owner_->Signal(work_fence_.Get(), ++work_value_))) {
        CancelUnsubmitted();
        if (needs_direct_copy) unsealed_ = true;
        return false;
      }
      owner_copy_value = work_value_;
      if (FAILED(lane_->Wait(work_fence_.Get(), owner_copy_value))) return cancel();
    }
    if (last_reader_ && FAILED(lane_->Wait(last_reader_.Get(), last_value_))) return cancel();
    ID3D12CommandList* lists[]{s.commands.Get()};
    lane_->ExecuteCommandLists(1, lists);
    if (FAILED(lane_->Signal(work_fence_.Get(), ++work_value_))) {
      unsealed_ = true;
      return false;
    }
    if (!End(work_fence_.Get(), work_value_, true)) return false;
    return !separate || SUCCEEDED(owner_->Wait(work_fence_.Get(), work_value_));
  }

  // Called only after the owner proves the SDK recording was discarded,
  // no borrowed list can replay, and buffers read by any submitted sibling
  // are GPU-idle. No fence can retire a command list that never executed.
  bool DiscardUnsubmitted() noexcept {
    if (!active_ || unsealed_) return false;
    CancelUnsubmitted();
    active_->auxiliary = false;
#if defined(NR_NEXUS_DEV_CONTROL)
    active_->timing_pending = false;
    active_->hdr_roi.Clear();
#endif
    active_->retained.Reset();
    active_->ui_scene.Reset();
    active_->ui_layer.Reset();
    active_ = nullptr;
    Invalidate();
    return true;
  }

  bool End(ID3D12Fence* submitted, uint64_t value, bool accepted, std::shared_ptr<void> hold = {},
           bool (*retirement_ready)(void*) noexcept = nullptr) noexcept {
    if (!active_) return true;
    auto& s = *active_;
    // A locally submitted copy or compute batch whose own Signal failed
    // cannot be covered by the earlier fence supplied by the SL caller.
    if (unsealed_ && s.owner_source) return false;
    if (!s.recorded && !s.auxiliary) {
      s.ui_scene.Reset();
      s.ui_layer.Reset();
      active_ = nullptr;
      Invalidate();
      return true;
    }
    if (!submitted || !value) {
      unsealed_ = true;
      Invalidate();
      return false;
    }
    const auto index = static_cast<uint32_t>(&s - slots_.data());
    if (s.recorded && api_.submitted(handle_, index, submitted, value) != FXRT_OK) {
      unsealed_ = true;
      Invalidate();
      return false;
    }
    s.hold = std::move(hold);
    s.retirement_ready = retirement_ready;
    s.reader = submitted;
    s.value = value;
#if defined(NR_NEXUS_DEV_CONTROL)
    s.timing_accepted = accepted;
    s.hdr_roi.accepted = accepted && s.recorded && s.count == roi::PHASES && s.valid == 3;
#endif
    last_reader_ = submitted;
    last_value_ = value;
    if (accepted && s.recorded) {
      previous_epoch_ = epoch_;
      previous_real_ordinal_ = real_ordinal_;
      previous_id_ = id_;
      previous_ui_domain_ = s.UiDomain();
    } else
      Invalidate();
    active_ = nullptr;
    unsealed_ = false;
    return true;
  }

  // The app continues presenting B while an incomplete SL binding is
  // quarantined. Do not stall the render queue or reuse its borrowed slots.
  bool InputsRetired() noexcept {
    return !unsealed_ && !active_ && Collect()
        && std::none_of(slots_.begin(), slots_.end(), [](const Slot& s) { return s.reader != nullptr; });
  }

  bool Drain() noexcept {
    if (unsealed_ || Recorded()) return false;
    for (const auto& slot : slots_)
      if (!Wait(slot.reader.Get(), slot.value)) return false;
    return Collect() && std::none_of(slots_.begin(), slots_.end(), [](const Slot& s) { return s.reader != nullptr; });
  }

 private:
  struct Slot : BgraSlot {
    std::array<ComPtr<ID3D12Resource>, FX_MAX_OUTPUTS> images;
    ComPtr<ID3D12Resource> typed, owner_copy, retained, owner_source, ui_scene, ui_layer;
    ComPtr<ID3D12DescriptorHeap> ui_descriptors;
    D3D12_RESOURCE_STATES ui_state = D3D12_RESOURCE_STATE_COMMON;
    uint32_t ui_target_encoding = 0;
    bool ui_premultiplied = true;
    int UiDomain() const noexcept { return ui_layer ? static_cast<int>(ui_target_encoding) : -1; }
    std::shared_ptr<void> hold;
    bool (*retirement_ready)(void*) noexcept = nullptr;
    ComPtr<ID3D12CommandAllocator> allocator, base_allocator;
    ComPtr<ID3D12GraphicsCommandList> commands, base_commands;
    ComPtr<ID3D12Fence> reader;
    uint64_t value = 0;
    D3D12_COMMAND_LIST_TYPE allocator_type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    uint32_t count = 0, valid = 0;
    bool bgra = false, attempted = false, recorded = false, auxiliary = false;
#if defined(NR_NEXUS_DEV_CONTROL)
    roi::Capture hdr_roi;
    ComPtr<ID3D12QueryHeap> timing_queries;
    ComPtr<ID3D12Resource> timing_readback;
    uint64_t timing_epoch = 0, timing_sequence = 0, timing_frame_id = 0;
    uint64_t timing_record_qpc = 0, timing_frequency = 0;
    uint32_t timing_width = 0, timing_height = 0, timing_format = 0;
    bool timing_pending = false, timing_accepted = false;
#endif
    void Detach() noexcept {
      for (auto& image : images) image.Detach();
      typed.Detach();
      owner_copy.Detach();
      retained.Detach();
      owner_source.Detach();
      ui_scene.Detach();
      ui_layer.Detach();
      ui_descriptors.Detach();
      allocator.Detach();
      base_allocator.Detach();
      commands.Detach();
      base_commands.Detach();
      reader.Detach();
#if defined(NR_NEXUS_DEV_CONTROL)
      hdr_roi.Detach();
      timing_queries.Detach();
      timing_readback.Detach();
#endif
      BgraSlot::Detach();
    }
  };
  template <class T>
  T* Native(T* object) const noexcept { return object && native_ ? static_cast<T*>(native_(object)) : object; }
  static bool Wait(ID3D12Fence* f, uint64_t value) noexcept {
    if (!f) return value == 0;
    const uint64_t completed = f->GetCompletedValue();
    return completed != UINT64_MAX && (completed >= value || SUCCEEDED(f->SetEventOnCompletion(value, nullptr)));
  }
  bool Collect() noexcept {
    for (uint32_t i = 0; i < slots_.size(); ++i) {
      auto& s = slots_[i];
      if (!s.reader) continue;
      if (s.retirement_ready && !s.retirement_ready(s.hold.get())) continue;
      const auto completed = s.reader->GetCompletedValue();
      if (completed == UINT64_MAX) return false;
      if (completed < s.value) continue;
      const int result = s.recorded ? api_.retire(handle_, i) : FXRT_OK;
      if (result == FXRT_NOT_READY) continue;
      if (result != FXRT_OK) return false;
#if defined(NR_NEXUS_DEV_CONTROL)
      // No polling or waiting for diagnostic queries: this slot's actual
      // SDK/list fence and, for borrowed lists, retirement witness are complete.
      if (s.timing_pending && xefg_stage_timing::Enabled()) {
        constexpr D3D12_RANGE range{0, 2 * sizeof(uint64_t)};
        void* data = nullptr;
        if (SUCCEEDED(s.timing_readback->Map(0, &range, &data))) {
          std::array<uint64_t, 2> ticks{};
          std::memcpy(ticks.data(), data, range.End);
          constexpr D3D12_RANGE no_writes{0, 0};
          s.timing_readback->Unmap(0, &no_writes);
          if (ticks[0] != 0 && ticks[1] > ticks[0]) {
            TraceLoggingWrite(xefg_stage_timing::Provider(), "FrayxelGpuBatch", TraceLoggingLevel(5),
                TraceLoggingPointer(this, "Producer"),
                TraceLoggingUInt64(s.timing_epoch, "Epoch"),
                TraceLoggingUInt64(s.timing_sequence, "Sequence"),
                TraceLoggingUInt64(s.timing_frame_id, "FrameId"),
                TraceLoggingUInt64(s.timing_record_qpc, "RecordQpc"),
                TraceLoggingUInt64(ticks[0], "GpuBegin"),
                TraceLoggingUInt64(ticks[1], "GpuEnd"),
                TraceLoggingUInt64(s.timing_frequency, "Frequency"),
                TraceLoggingUInt64(s.value, "FenceValue"),
                TraceLoggingUInt32(s.count, "RequestedPhases"),
                TraceLoggingUInt32(s.valid, "ValidMask"),
                TraceLoggingUInt32(s.timing_accepted ? 1u : 0u, "Accepted"),
                TraceLoggingUInt32(static_cast<uint32_t>(quality_), "Quality"),
                TraceLoggingUInt32(s.timing_width, "Width"),
                TraceLoggingUInt32(s.timing_height, "Height"),
                TraceLoggingUInt32(s.timing_format, "Format"),
                TraceLoggingUInt32(static_cast<uint32_t>(kind_), "QueueType"),
                TraceLoggingString("sdk_lane_same_device_type", "FrequencySource"));
          }
        }
      }
      s.hdr_roi.Retire(s.value);
      s.timing_pending = false;
#endif
      s.reader.Reset();
      s.retained.Reset();
      s.owner_source.Reset();
      s.ui_scene.Reset();
      s.ui_layer.Reset();
      s.value = 0;
      s.recorded = s.auxiliary = false;
      s.hold.reset();
      s.retirement_ready = nullptr;
    }
    return true;
  }
  bool ApplyAdditionalHudProtection() noexcept {
    // Older source variants did not expose the optional extension. Their
    // original behavior remains unchanged; the current SDK applies this
    // once per real group, independently of genuine separate UI composition.
    if (!set_hud_protection_ || additional_hud_applied_ == additional_hud_requested_) return true;
    const auto result = set_hud_protection_(handle_, additional_hud_requested_ ? 1u : 0u);
    if (result == FXRT_OK) {
      additional_hud_applied_ = additional_hud_requested_;
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    // A rejected edit stops Configure before a source batch can be recorded.
    if (xefg_stage_timing::Enabled()) {
      TraceLoggingWrite(xefg_stage_timing::Provider(), "FrayxelHudApply", TraceLoggingLevel(5),
          TraceLoggingPointer(this, "Producer"), TraceLoggingUInt64(epoch_, "Epoch"),
          TraceLoggingUInt64(seq_, "Sequence"), TraceLoggingBool(additional_hud_requested_, "HudRequested"),
          TraceLoggingBool(additional_hud_applied_, "HudApplied"), TraceLoggingInt32(result, "SdkResult"));
    }
#endif
    return result == FXRT_OK;
  }

  bool Configure(D3D12_COMMAND_LIST_TYPE type, DXGI_COLOR_SPACE_TYPE space) noexcept {
    if (type != D3D12_COMMAND_LIST_TYPE_DIRECT && type != D3D12_COMMAND_LIST_TYPE_COMPUTE) return false;
    if (handle_ && kind_ == type && stream_space_ == space) return ApplyAdditionalHudProtection();
    if (handle_) {
      if (!Drain()) return false;
      api_.destroy(handle_);
      handle_ = nullptr;
      Invalidate();
      reset_ = true;
    }
    // The SDK queries device, command-list class and timestamp frequency
    // from this queue; it does not execute any phase lists. SL owns those.
    // A like-typed local lane submits history-only updates if SL skips 1x.
    if (owner_->GetDesc().Type == type)
      lane_ = owner_;
    else if (!lane_ || lane_->GetDesc().Type != type) {
      const D3D12_COMMAND_QUEUE_DESC desc{.Type = type};
      if (FAILED(device_->CreateCommandQueue(&desc, IID_PPV_ARGS(&lane_)))) return false;
    }
    uint32_t options = quality_ == 2 ? FXRT_HALF_FLOW : 0;
    if (space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020)
      options |= FXRT_HDR10_PQ;
    else if (space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709)
      options |= FXRT_SCRGB;
    else if (space != DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709)
      return false;
    const uint32_t variant = quality_ == 2 ? FXRT_PERFORMANCE : quality_ == 1 ? FXRT_BALANCED
                                                                              : FXRT_STANDARD;
    const FxRtConfig config{sizeof(config), FXRT_FLOW, variant, 0, nullptr, options, FX_LUMA_FLOAT16};
    if (api_.create(lane_.Get(), &config, 0, &handle_) != FXRT_OK || !handle_) return false;
    // Creating the SDK stream restores its own extension default (on).
    // ApplyAdditionalHudProtection synchronizes it with the Nexus preference before recording.
    additional_hud_applied_ = true;
    verified_format_ = DXGI_FORMAT_UNKNOWN;
#if defined(NR_NEXUS_DEV_CONTROL)
    timing_frequency_ = 0;
#endif
#if defined(NR_NEXUS_DEV_CONTROL)
    traced_device_failure_ = false;
#endif
    stream_space_ = space;
    kind_ = type;
    return ApplyAdditionalHudProtection();
  }

  bool StageOnOwner(Slot& s, ID3D12Resource* image, D3D12_RESOURCE_STATES state,
                    ID3D12Resource** input) noexcept {
    const auto desc = image->GetDesc();
    if (!Texture(device_.Get(), s.owner_copy, desc.Width, desc.Height, Typed(desc.Format),
                 D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)) return false;
    if (!s.base_allocator && (FAILED(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&s.base_allocator))) || FAILED(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, s.base_allocator.Get(), nullptr, IID_PPV_ARGS(&s.base_commands))) || FAILED(s.base_commands->Close()))) return false;
    if (FAILED(s.base_allocator->Reset()) || FAILED(s.base_commands->Reset(s.base_allocator.Get(), nullptr))) return false;
    CopyInput(s.base_commands.Get(), image, state, s.owner_copy.Get());
    if (FAILED(s.base_commands->Close())) return false;
    ID3D12CommandList* lists[]{s.base_commands.Get()};
    owner_->ExecuteCommandLists(1, lists);
    s.owner_source = image;
    s.auxiliary = true;
    *input = s.owner_copy.Get();
    return true;
  }
  static DXGI_FORMAT Typed(DXGI_FORMAT format) noexcept {
    switch (format) {
      case DXGI_FORMAT_R8G8B8A8_TYPELESS:
      case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:   return DXGI_FORMAT_R8G8B8A8_UNORM;
      case DXGI_FORMAT_B8G8R8A8_TYPELESS:
      case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:   return DXGI_FORMAT_B8G8R8A8_UNORM;
      case DXGI_FORMAT_R10G10B10A2_TYPELESS:  return DXGI_FORMAT_R10G10B10A2_UNORM;
      case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
      default:                                return format;
    }
  }
  static bool Texture(ID3D12Device* device, ComPtr<ID3D12Resource>& image, UINT64 w, UINT h, DXGI_FORMAT fmt,
                      D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES initial) noexcept {
    if (image) {
      const auto d = image->GetDesc();
      if (d.Width == w && d.Height == h && d.Format == fmt && d.Flags == flags) return true;
    }
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT, .CreationNodeMask = 1, .VisibleNodeMask = 1};
    const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = w, .Height = h, .DepthOrArraySize = 1, .MipLevels = 1, .Format = fmt, .SampleDesc = {1, 0}, .Flags = flags};
    return SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, initial, nullptr, IID_PPV_ARGS(&image)));
  }
  static void CopyInput(ID3D12GraphicsCommandList* list, ID3D12Resource* from, D3D12_RESOURCE_STATES state,
                        ID3D12Resource* to) noexcept {
    constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    Barrier(list, from, state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    Barrier(list, to, read, D3D12_RESOURCE_STATE_COPY_DEST);
    list->CopyResource(to, from);
    Barrier(list, to, D3D12_RESOURCE_STATE_COPY_DEST, read);
    Barrier(list, from, D3D12_RESOURCE_STATE_COPY_SOURCE, state);
  }

  bool Record(ID3D12GraphicsCommandList* list, ID3D12Resource* base, const D3D12_RESOURCE_DESC& desc, uint32_t count) noexcept {
    auto& s = *active_;
    s.attempted = true;
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.DepthOrArraySize != 1
        || desc.MipLevels != 1 || desc.SampleDesc.Count != 1 || count > capacity_) return false;
    const auto fmt = Typed(desc.Format);
    const auto output_format = fmt == DXGI_FORMAT_B8G8R8A8_UNORM ? DXGI_FORMAT_R8G8B8A8_UNORM : fmt;
    if (fmt != verified_format_) {
      uint32_t input_flags = 0, output_flags = 0;
      if (api_.queryFormat(handle_, fmt, &input_flags) != FXRT_OK || !(input_flags & FX_FORMAT_INPUT)
          || api_.queryFormat(handle_, output_format, &output_flags) != FXRT_OK) return false;
      typed_output_supported_ = (output_flags & FX_FORMAT_OUTPUT) != 0;
      verified_format_ = fmt;
    }
    if (count && !typed_output_supported_) return false;
    const auto index = static_cast<uint32_t>(&s - slots_.data());
    FxRtInput12 input{.structSize = sizeof(input), .flags = reset_ ? FXRT_RESET_BEFORE : 0u, .multiplier = count ? count + 1 : 2u, .outputMask = count ? (1u << count) - 1 : 0, .frameId = ++serial_, .timestampNs = timestamp_, .slot = index, .commands = list, .current = base};
    for (uint32_t i = 0; i < count; ++i) {
      if (!Texture(device_.Get(), s.images[i], desc.Width, desc.Height, output_format,
                   D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS)) return false;
      input.outputs[i] = s.images[i].Get();
    }
    // An explicit compatible UNORM/FLOAT view avoids the per-frame format
    // copy only for typeless resources. Typed SRGB and DENY_SHADER_RESOURCE
    // cannot be rebound this way, even on the new SDK.
    const bool explicit_view = views_ && CompatibleTypedInputView(desc.Format, desc.Flags);
    if (explicit_view) {
      input_path_ = InputPath::TYPED_VIEW;
    } else if (fmt != desc.Format || (desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE)) {
      input_path_ = InputPath::COPY;
      if (!Texture(device_.Get(), s.typed, desc.Width, desc.Height, fmt, D3D12_RESOURCE_FLAG_NONE,
                   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)) return false;
      CopyInput(list, base, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, s.typed.Get());
      s.retained = base;
      s.auxiliary = true;
      input.current = s.typed.Get();
    }
    FxRtResult result{sizeof(result)};
#if defined(NR_NEXUS_DEV_CONTROL)
    const bool trace_enabled = xefg_stage_timing::Enabled();
    bool timestamped = false;
    if (trace_enabled && count && !reset_) {
      // The actual evaluation list is borrowed from SL. Use the same device
      // and list-type queue supplied to the SDK for timestamp conversion.
      // Do not treat this lane's clock correlation as the hidden SL queue's.
      if (!timing_frequency_ && FAILED(lane_->GetTimestampFrequency(&timing_frequency_))) {
        timing_frequency_ = 0;
      }
      if (timing_frequency_ && !s.timing_queries) {
        constexpr D3D12_QUERY_HEAP_DESC queries{.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP, .Count = 2};
        device_->CreateQueryHeap(&queries, IID_PPV_ARGS(&s.timing_queries));
      }
      if (timing_frequency_ && s.timing_queries && !s.timing_readback) {
        constexpr D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_READBACK};
        constexpr D3D12_RESOURCE_DESC readback{
            .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = 2 * sizeof(uint64_t), .Height = 1,
            .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {.Count = 1},
            .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
        device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &readback, D3D12_RESOURCE_STATE_COPY_DEST,
                                         nullptr, IID_PPV_ARGS(&s.timing_readback));
      }
      if (timing_frequency_ && s.timing_queries && s.timing_readback) {
        s.timing_record_qpc = xefg_stage_timing::Qpc();
        list->EndQuery(s.timing_queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0);
        timestamped = true;
        // Even an unsuccessful SDK record may leave the first timestamp
        // referenced by the borrowed list, so keep the slot until retirement.
        s.auxiliary = true;
      }
    }
#endif
    int recorded;
    if (!count && (phases_ || explicit_view)) {
      input.multiplier = input.outputMask = 0;
      const FxRtPhases empty{};
      if (explicit_view) {
        recorded = views_(handle_, &input, fmt, output_format, &empty, &result);
      } else {
        recorded = phases_(handle_, &input, &empty, &result);
      }
    } else if (explicit_view) {
      recorded = views_(handle_, &input, fmt, output_format, nullptr, &result);
    } else {
      recorded = api_.record(handle_, &input, &result);
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (trace_enabled) {
      if (recorded < 0 && !traced_device_failure_) {
        // GetDevice may return a different COM face for wrapped commands,
        // their input, and the creation queue, even on the same adapter.
        const auto report = [&](ID3D12DeviceChild* child, const char* role) {
          if (!child) return;
          ComPtr<ID3D12Device> exposed;
          if (FAILED(child->GetDevice(IID_PPV_ARGS(&exposed)))) return;
          ComPtr<IUnknown> identity;
          exposed.As(&identity);
          const auto luid = exposed->GetAdapterLuid();
          TraceLoggingWrite(xefg_stage_timing::Provider(), "FrayxelDeviceFace", TraceLoggingLevel(5),
                            TraceLoggingString(role, "Role"), TraceLoggingPointer(child, "Object"),
                            TraceLoggingPointer(exposed.Get(), "Device"), TraceLoggingPointer(identity.Get(), "IUnknown"),
                            TraceLoggingPointer(Native(exposed.Get()), "Unwrapped"),
                            TraceLoggingUInt32(luid.LowPart, "LuidLow"), TraceLoggingInt32(luid.HighPart, "LuidHigh"));
        };
        report(lane_.Get(), "sdk_queue");
        report(list, "record_list");
        report(input.current, "sdk_input");
        if (count) report(input.outputs[0], "sdk_output");
        traced_device_failure_ = true;
      }
      TraceLoggingWrite(xefg_stage_timing::Provider(), "FrayxelSourceBatch", TraceLoggingLevel(5),
          TraceLoggingPointer(this, "Producer"),
          TraceLoggingUInt64(epoch_, "Epoch"), TraceLoggingUInt64(seq_, "Sequence"),
          TraceLoggingUInt64(input.frameId, "FrameId"), TraceLoggingUInt64(previous_id_, "ExpectedPrevious"),
          TraceLoggingUInt64(result.previousId, "PreviousId"), TraceLoggingUInt64(result.currentId, "CurrentId"),
          TraceLoggingUInt32(count, "RequestedPhases"), TraceLoggingUInt32(result.validMask, "ValidMask"),
          TraceLoggingInt32(recorded, "SdkResult"),
          TraceLoggingString(recorded < 0 && api_.lastError ? api_.lastError() : "", "SdkError"),
          TraceLoggingUInt32(static_cast<uint32_t>(list->GetType()), "ListType"),
          TraceLoggingUInt32(static_cast<uint32_t>(desc.Format), "ResourceFormat"),
          TraceLoggingUInt32(desc.Flags, "ResourceFlags"),
          TraceLoggingUInt32(static_cast<uint32_t>(input_path_), "InputPath"),
          TraceLoggingUInt32(sdk_version_, "SdkVersion"), TraceLoggingUInt32(sdk_caps_, "SdkCaps"),
          TraceLoggingUInt32(static_cast<uint32_t>(quality_), "Quality"),
          TraceLoggingBool(additional_hud_requested_, "HudRequested"),
          TraceLoggingBool(SupportsAdditionalHudProtection(), "HudSupported"),
          // Without both the cap and export, the cached default says nothing about the loaded SDK.
          TraceLoggingInt32(SupportsAdditionalHudProtection() ? static_cast<int32_t>(AdditionalHudProtectionActive()) : -1,
                            "HudApplied"),
          TraceLoggingBool(s.ui_layer != nullptr, "SeparatedUi"),
          TraceLoggingUInt32(s.ui_target_encoding, "UiTargetEncoding"),
          TraceLoggingUInt64(desc.Width, "Width"),
          TraceLoggingUInt32(desc.Height, "Height"), TraceLoggingUInt32(desc.MipLevels, "MipLevels"),
          TraceLoggingUInt32(desc.DepthOrArraySize, "ArraySize"), TraceLoggingUInt32(desc.SampleDesc.Count, "Samples"),
          TraceLoggingBool(reset_, "Reset"),
          TraceLoggingUInt32(index, "Slot"), TraceLoggingUInt32(static_cast<uint32_t>(fmt), "Format"));
    }
#endif
    if (recorded != FXRT_OK && recorded != FXRT_WARMUP && recorded != FXRT_HISTORY_ONLY) return false;
    id_ = input.frameId;
    s.retained = base;
    s.recorded = true;
    s.count = count;
    s.bgra = fmt != output_format;
    s.valid = recorded == FXRT_OK && !reset_ && result.previousId == previous_id_ && result.currentId == id_ ? result.validMask : 0;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (timestamped && s.valid == ((1u << count) - 1)) {
      list->EndQuery(s.timing_queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1);
      list->ResolveQueryData(s.timing_queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, 2,
                             s.timing_readback.Get(), 0);
      s.timing_epoch = epoch_;
      s.timing_sequence = seq_;
      s.timing_frame_id = id_;
      s.timing_frequency = timing_frequency_;
      s.timing_width = static_cast<uint32_t>(desc.Width);
      s.timing_height = desc.Height;
      s.timing_format = static_cast<uint32_t>(fmt);
      s.timing_pending = true;
    }
    if (hdr_roi_owner_ && count == roi::PHASES && s.valid == 3 && roi::armed.load(std::memory_order_acquire)) {
      s.hdr_roi.Record(device_.Get(), list, input.current, s.images[0].Get(), s.images[1].Get(),
                       fmt, space_, reinterpret_cast<uintptr_t>(this), epoch_, seq_, id_, previous_id_);
    }
#endif
    return true;
  }
  void CancelUnsubmitted() noexcept {
    if (!active_ || !active_->recorded) return;
    api_.cancel(handle_, static_cast<uint32_t>(active_ - slots_.data()));
    active_->recorded = false;
    Invalidate();
  }
  NativeInterface native_ = nullptr;
  HMODULE module_ = nullptr;
  FxRtApi12 api_{};
  FxRtRecordPhases12Fn phases_ = nullptr;
  FxRtRecordViews12Fn views_ = nullptr;
  FxRtSetNexusHudProtection12Fn set_hud_protection_ = nullptr;
  bool additional_hud_requested_ = DEFAULT_HUD_PROTECTION, additional_hud_applied_ = true;
  uint32_t sdk_version_ = 0, sdk_caps_ = 0;
  InputPath input_path_ = InputPath::DIRECT;
  FxRtStream12* handle_ = nullptr;
  ComPtr<ID3D12Device> device_;
  ComPtr<ID3D12CommandQueue> owner_, lane_;
  ComPtr<ID3D12Fence> work_fence_, last_reader_;
  BgraPacker bgra_;
  UiComposer ui_composer_;
  int previous_ui_domain_ = -1;
  std::array<Slot, FXRT_SLOT_COUNT> slots_{};
  Slot* active_ = nullptr;
  uint64_t epoch_ = 0, seq_ = 0, timestamp_ = 0, previous_epoch_ = 0, real_ordinal_ = 0, previous_real_ordinal_ = 0, previous_id_ = 0, id_ = 0, serial_ = 0;
  uint64_t work_value_ = 0, last_value_ = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
  uint64_t timing_frequency_ = 0;
#endif
  uint32_t capacity_ = 0, next_ = 0;
  int quality_ = 0;
  DXGI_COLOR_SPACE_TYPE space_ = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, stream_space_ = DXGI_COLOR_SPACE_CUSTOM;
  D3D12_COMMAND_LIST_TYPE kind_ = D3D12_COMMAND_LIST_TYPE_DIRECT;
  DXGI_FORMAT verified_format_ = DXGI_FORMAT_UNKNOWN;
  bool typed_output_supported_ = false;
#if defined(NR_NEXUS_DEV_CONTROL)
  bool traced_device_failure_ = false;
  bool hdr_roi_owner_ = false;
#endif
  bool reset_ = true, unsealed_ = false;
};
}  // namespace renodx::addons::dlss5::temporal_backend::frayxel
