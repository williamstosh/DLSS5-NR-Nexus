/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include "temporal/frayxel_stream.hpp"

// The game owns this Streamline presenter. Keep the Frayxel producer on its
// observed evaluation device/queue and never create a second swapchain.
namespace native_game_frayxel {
using Microsoft::WRL::ComPtr;
namespace producer = temporal_backend::frayxel;
namespace sl_output = temporal_backend::standalone_xefg::streamline;

struct Phase {
  std::shared_ptr<submission::RecordingStatus> recording;
};
struct Group {
  output_framerate::OutputIdentity output;
  uint64_t epoch = 0, sequence = 0, frame_id = 0;
  const void* source = nullptr;
  uint32_t count = 0, expected = 1;
  bool producing = false, generated = false, failed = false;
  std::array<Phase, 5> phases;

  static bool Retired(void* context) noexcept {
    auto& group = *static_cast<Group*>(context);
    for (uint32_t i = 0; i < group.count; ++i) {
      if (group.phases[i].recording && !submission::ResourceReleasable(&group.phases[i])) return false;
    }
    return true;
  }
};
struct Session {
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12CommandQueue> queue;
  ComPtr<ID3D12Fence> join;
  uint64_t join_value = 0;
  ComPtr<ID3D12Resource> disable;
  std::unique_ptr<producer::Stream> stream;
  std::shared_ptr<Group> current, pending;
  std::vector<std::shared_ptr<Group>> observed;
  output_framerate::OutputIdentity confirmed_output;
  uint64_t confirmed_epoch = 0, confirmed_sequence = 0;
  uint32_t confirmed_multiplier = 0;
  int64_t confirmed_ns = 0;
};

inline std::unordered_map<const NVSDK_NGX_Handle*, std::unique_ptr<Session>> sessions;
inline auto& retiring = *new std::vector<std::unique_ptr<Session>>;

inline ComPtr<ID3D12CommandQueue> QueueForReceipt(ID3D12Fence* fence, ID3D12Device* device) {
  std::shared_lock lock(queue_completion_mutex);
  for (const auto& [queue, tracker] : queue_completions) {
    if (tracker.fence != fence) continue;
    ComPtr<ID3D12Device> owner;
    if (SUCCEEDED(queue->GetDevice(IID_PPV_ARGS(&owner))) && renodx::utils::directx::SameNativeObject(owner.Get(), device)) {
      return ComPtr<ID3D12CommandQueue>(queue);
    }
  }
  return {};
}

inline bool Finish(Session& s, const std::shared_ptr<Group>& group, bool accepted) {
  if (!group || !group->count || group->expected < 2) return false;
  const auto received = group->expected - 1;
  if (received != group->count && !group->failed) return false;
  accepted &= received == group->count;
  std::array<submission::SubmissionFact, 5> proofs;
  for (uint32_t i = 0; i < received; ++i) {
    const auto& phase = group->phases[i];
    if (!phase.recording) return false;
    proofs[i] = submission::NativeRecordingReceipt(*phase.recording, &phase);
    if ((proofs[i].state != submission::SubmissionProofState::kComplete
        && proofs[i].state != submission::SubmissionProofState::kInFlight)) return false;
  }
  auto* first = proofs.front().fence.fence;
  if (!s.queue) {
    s.queue = QueueForReceipt(first, s.device.Get());
    if (!s.queue) return false;
  }
  // For the ordinary case all phases share one real evaluator completion
  // fence. For split recordings, join their already-forwarded Signals.
  ID3D12Fence* fence = first;
  uint64_t value = 0;
  bool mixed = false;
  for (uint32_t i = 0; i < received; ++i) {
    mixed |= proofs[i].fence.fence != fence;
    value = std::max(value, proofs[i].value);
  }
  if (group->producing && s.stream) {
    if (mixed) {
      if (!s.join && FAILED(s.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&s.join)))) return false;
      for (uint32_t i = 0; i < received; ++i) {
        if (FAILED(s.queue->Wait(proofs[i].fence.fence, proofs[i].value))) return false;
      }
      if (FAILED(s.queue->Signal(s.join.Get(), ++s.join_value))) return false;
      fence = s.join.Get();
      value = s.join_value;
    }
    if (!s.stream->End(fence, value, accepted && !group->failed, group, &Group::Retired)) return false;
    if (accepted && group->generated && !group->failed) {
      s.confirmed_output = group->output;
      s.confirmed_epoch = group->epoch;
      s.confirmed_sequence = group->sequence;
      s.confirmed_multiplier = group->count + 1;
      s.confirmed_ns = SteadyNowNs();
    }
  }
  return true;
}

inline void Collect(Session& s) {
  if (s.pending && Finish(s, s.pending, true)) {
    s.observed.push_back(std::move(s.pending));
  }
  std::erase_if(s.observed, [&](const std::shared_ptr<Group>& group) {
    if (!s.queue && !group->producing) Finish(s, group, false);
    return Group::Retired(group.get());
  });
}

inline void CollectRetiring() {
  std::erase_if(retiring, [](const std::unique_ptr<Session>& s) {
    Collect(*s);
    return !s->pending && s->observed.empty() && (!s->current || Group::Retired(s->current.get()));
  });
}

inline void Release(const NVSDK_NGX_Handle* handle) {
  auto item = sessions.extract(handle);
  if (!item.empty()) {
    if (item.mapped()->pending && item.mapped()->pending->expected != item.mapped()->pending->count + 1) {
      item.mapped()->pending->failed = true;
    }
    retiring.push_back(std::move(item.mapped()));
  }
  CollectRetiring();
}
inline void Shutdown() {
  while (!sessions.empty()) Release(sessions.begin()->first);
  CollectRetiring();
}

inline std::optional<uint32_t> AdmittedCapacity(const PresentStream& present) {
  const auto found = sessions.find(present.game_xefg_feature);
  if (found == sessions.end() || !found->second->stream || !found->second->current
      || found->second->current->output != present.application_output) return {};
  return found->second->stream->Capacity();
}
inline std::optional<uint32_t> RecordedMultiplier(const PresentStream& present,
    uint64_t epoch, uint32_t sdk_group, int64_t now) {
  const auto found = sessions.find(present.game_xefg_feature);
  if (found == sessions.end() || !epoch) return {};
  auto& s = *found->second;
  Collect(s);
  if (!s.confirmed_multiplier || s.confirmed_output != present.application_output
      || s.confirmed_epoch != epoch || now < s.confirmed_ns || now - s.confirmed_ns >= 750'000'000
      || (sdk_group && sdk_group != s.confirmed_multiplier)) return {};
  return s.confirmed_multiplier;
}

// Called by the game's existing NGX evaluator. The initial unmodified
// evaluation supplies its true recording queue; only subsequent positively
// associated requests enter the external producer.
inline std::optional<NVSDK_NGX_Result> Evaluate(ID3D12GraphicsCommandList* list, const NVSDK_NGX_Handle* handle,
    const NVSDK_NGX_Parameter* parameters, const void* source_identity, output_framerate::OutputIdentity output,
    uint64_t epoch) {
  if (!list || !handle || !parameters || !output || !epoch || !source_identity) return {};
  uint32_t count = 1, phase = 1;
  GetUIntIfPresent(parameters, NVSDK_NGX_DLSSG_Parameter_MultiFrameCount, &count);
  GetUIntIfPresent(parameters, NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, &phase);
  if (!count || count > 5 || !phase || phase > count) return {};
  const auto present = present_streams.find(reinterpret_cast<const void*>(output.swapchain));
  if (present == present_streams.end() || present->second.application_output != output
      || !present->second.application_sequence) return {};
  const auto& source = present->second;
  unsigned long long frame_id = 0;
  parameters->Get(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, &frame_id);
  const auto failure = std::optional<NVSDK_NGX_Result>(NVSDK_NGX_Result_FAIL_InvalidParameter);

  if (!InstallCommandListStateHooks(list)) return {};
  ComPtr<ID3D12Device> device;
  if (FAILED(list->GetDevice(IID_PPV_ARGS(&device)))
      || reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(device.Get())) != output.device) return {};
  auto& entry = sessions[handle];
  if (!entry) { entry = std::make_unique<Session>(); entry->device = device; }
  auto& s = *entry;
  if (!renodx::utils::directx::SameNativeObject(s.device.Get(), device.Get())) return {};

  if (phase == 1) {
    CollectRetiring();
    if (s.current && s.current->expected != s.current->count + 1) { s.current->failed = true; }
    Collect(s);
    if (s.current && !s.current->producing) {
      if (!s.queue) Finish(s, s.current, false);
      s.observed.push_back(std::move(s.current));
    }
    s.current = std::make_shared<Group>();
    auto& group = *s.current;
    group.output = output;
    group.epoch = epoch;
    group.sequence = source.application_sequence;
    // A valid SDK frame ID remains the exact phase-group identity, not a
    // substitute for the application's real-frame sequence.
    group.frame_id = frame_id;
    group.source = source_identity;
    group.count = count;
    s.confirmed_multiplier = 0;
    if (s.queue && !s.pending && !s.stream) {
      std::filesystem::path assets;
      {
        std::shared_lock lock(temporal_backend::client::modules.mutex);
        if (const auto& companion = temporal_backend::client::modules.current) assets = companion->assets;
      }
      if (!assets.empty() && fg::PinRuntimeCallback()) {
        auto renderer = std::make_unique<producer::Stream>();
        const auto dll = assets / L"frayxel" / L"frayxel_d3d12.dll";
        if (renderer->Initialize(s.queue.Get(), dll, static_cast<int>(frayxel_startup_quality.load(std::memory_order_relaxed)),
              +[](IUnknown* object) noexcept {
                renodx::utils::directx::NativeFromReShadeProxy(&object);
                return object;
              })) s.stream = std::move(renderer);
      }
    }
  }
  if (!s.current) return {};
  auto& group = *s.current;
  if (phase != group.expected || group.count != count || group.output != output
      || group.epoch != epoch || group.source != source_identity
      || (group.frame_id && frame_id && group.frame_id != frame_id)) {
    group.failed = true;
    return group.producing ? failure : std::nullopt;
  }
  auto* base = PreFgResource(parameters, NVSDK_NGX_DLSSG_Parameter_Backbuffer);
  auto* interpolated = PreFgResource(parameters, NVSDK_NGX_DLSSG_Parameter_OutputInterpolated);
  auto* real = PreFgResource(parameters, NVSDK_NGX_DLSSG_Parameter_OutputReal);
  auto* flags = PreFgResource(parameters, NVSDK_NGX_DLSSG_Parameter_OutputDisableInterpolation);
  const auto full = [&](ID3D12Resource* image, const auto& region_keys) {
    if (!image || !base) return false;
    const auto desc = image->GetDesc();
    const auto src = base->GetDesc();
    const auto region = native_game_xefg::ReadRegion(parameters, desc, region_keys, native_game_xefg::FullRegion(desc));
    return native_game_xefg::SimpleTexture(desc) && desc.Width == src.Width && desc.Height == src.Height
        && temporal_backend::fg_ui_composition::FormatFamily(desc.Format)
            == temporal_backend::fg_ui_composition::FormatFamily(src.Format)
        && region && *region == native_game_xefg::FullRegion(desc);
  };
  constexpr std::array base_region{NVSDK_NGX_DLSSG_Parameter_InputBackbufferSubrectBaseX,
      NVSDK_NGX_DLSSG_Parameter_InputBackbufferSubrectBaseY, NVSDK_NGX_DLSSG_Parameter_InputBackbufferSubrectWidth,
      NVSDK_NGX_DLSSG_Parameter_InputBackbufferSubrectHeight};
  constexpr std::array legacy_region{NVSDK_NGX_DLSSG_Parameter_BackbufferSubrectBaseX,
      NVSDK_NGX_DLSSG_Parameter_BackbufferSubrectBaseY, NVSDK_NGX_DLSSG_Parameter_BackbufferSubrectWidth,
      NVSDK_NGX_DLSSG_Parameter_BackbufferSubrectHeight};
  constexpr std::array interp_region{NVSDK_NGX_DLSSG_Parameter_OutputInterpolatedSubrectBaseX,
      NVSDK_NGX_DLSSG_Parameter_OutputInterpolatedSubrectBaseY, NVSDK_NGX_DLSSG_Parameter_OutputInterpolatedSubrectWidth,
      NVSDK_NGX_DLSSG_Parameter_OutputInterpolatedSubrectHeight};
  constexpr std::array real_region{NVSDK_NGX_DLSSG_Parameter_OutputRealSubrectBaseX,
      NVSDK_NGX_DLSSG_Parameter_OutputRealSubrectBaseY, NVSDK_NGX_DLSSG_Parameter_OutputRealSubrectWidth,
      NVSDK_NGX_DLSSG_Parameter_OutputRealSubrectHeight};
  const bool geometry = base && interpolated && flags
      && !renodx::utils::directx::SameNativeObject(base, interpolated)
      && (!real || !renodx::utils::directx::SameNativeObject(real, interpolated))
      && flags->GetDesc().Dimension == D3D12_RESOURCE_DIMENSION_BUFFER && flags->GetDesc().Width >= sizeof(uint32_t)
      && full(base, base_region) && full(base, legacy_region) && full(interpolated, interp_region)
      && (!real || full(real, real_region));

  auto& marker = group.phases[phase - 1];
  marker.recording = submission::ObserveRecording(list, nullptr, true);
  if (!marker.recording) return group.producing ? failure : std::nullopt;
  submission::TrackUse(list, &marker, submission::UseKind::kProvider);
  ++group.expected;
  if (phase == 1 && geometry && s.stream && !s.pending && count <= s.stream->Capacity()) {
    if (!s.disable) {
      constexpr D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_UPLOAD};
      constexpr D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = 8,
          .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
      if (SUCCEEDED(s.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_GENERIC_READ,
              nullptr, IID_PPV_ARGS(&s.disable)))) {
        void* data = nullptr;
        constexpr D3D12_RANGE no_read{};
        if (SUCCEEDED(s.disable->Map(0, &no_read, &data))) {
          constexpr uint32_t values[]{0, 1};
          std::memcpy(data, values, sizeof(values));
          s.disable->Unmap(0, nullptr);
        } else s.disable.Reset();
      }
    }
    if (s.disable) {
      const auto color = source.temporal_application_color_space;
      if (color == reshade::api::color_space::srgb || color == reshade::api::color_space::hdr10_pq
          || color == reshade::api::color_space::scrgb) {
        const auto space = (color == reshade::api::color_space::hdr10_pq ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
                         : color == reshade::api::color_space::scrgb ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
                         : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
        const bool reset = source.temporal_game_reset;
        group.producing = s.stream->Begin(epoch, group.sequence, source.application_time_ns, space, reset, true);
        group.generated = group.producing;
        if (group.producing) { s.pending = s.current; }
      }
    }
  }
  if (!group.producing) return {};
  if (!geometry || (phase > 1 && !submission::DependOnRecorderWrite(list,
        *group.phases[0].recording, &group.phases[0]))) {
    group.failed = true;
    return failure;
  }
  // The provider's complete color includes the player's NR edit and game UI.
  // FXFG's native HUD protection owns those pixels; do not compose them twice.
  auto image = s.stream->Acquire({.list = list, .base = base, .output = interpolated,
      .count = count, .index = phase, .reset = source.temporal_game_reset});
  constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  constexpr auto write = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
  auto* selected = image.image ? image.image : base;
  submission::TrackUse(list, selected);
  submission::TrackUse(list, interpolated);
  if (selected != interpolated) {
    if (image.footprint) {
      const D3D12_TEXTURE_COPY_LOCATION from{.pResource = image.image, .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
          .PlacedFootprint = *image.footprint};
      const D3D12_TEXTURE_COPY_LOCATION to{.pResource = interpolated, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
      Transition(list, image.image, image.state, D3D12_RESOURCE_STATE_COPY_SOURCE);
      Transition(list, interpolated, write, D3D12_RESOURCE_STATE_COPY_DEST);
      list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
      Transition(list, interpolated, D3D12_RESOURCE_STATE_COPY_DEST, write);
      Transition(list, image.image, D3D12_RESOURCE_STATE_COPY_SOURCE, image.state);
    } else {
      fg_service::CopyColor(list, interpolated, write, selected,
          image.image ? image.state : read);
    }
  }
  if (real && !renodx::utils::directx::SameNativeObject(real, base)) { fg_service::CopyColor(list, real, write, base, read); }
  submission::TrackUse(list, flags);
  submission::TrackUse(list, s.disable.Get());
  list->CopyBufferRegion(flags, 0, s.disable.Get(), image.image ? 0 : 4, sizeof(uint32_t));
  group.generated &= image.image != nullptr;
  return NVSDK_NGX_Result_Success;
}
}  // namespace native_game_frayxel
